#include "shared_session.h"

#include <aclapi.h>
#include <objbase.h>
#include <sddl.h>
#include <shlobj.h>

#include <cwctype>
#include <filesystem>
#include <vector>

#include "dll.h"
#include "log.h"
#include "state_shared.h"
#include "tide_ipc.h"

namespace bada::tip {
namespace {

std::mutex g_guard;
Process* g_process = nullptr;

// Programs nothing composes in: the local agents of Korean certificate programs, whose password
// boxes don't mark themselves (jis-moonshot's list, through bada-windows).
constexpr const wchar_t* kOff[] = {
    L"unicrslocalserver.exe", L"unicrsnoticenter.exe", L"ccdaemon.exe", L"magicline4nx.exe", L"skcertservice.exe",
};

#ifndef KF_FLAG_NO_PACKAGE_REDIRECTION
#define KF_FLAG_NO_PACKAGE_REDIRECTION 0x00010000
#endif

// The settings folder (the standard, §10.1): %APPDATA%\bada. %BADA_CONFIG_DIR% names another, for
// tests. A packaged program would be given a folder of its own: asked for without that
// redirection, it is the user's.
std::filesystem::path SettingsDir() {
    wchar_t buffer[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"BADA_CONFIG_DIR", buffer, MAX_PATH);
    if (n && n < MAX_PATH) return std::filesystem::path(std::wstring(buffer, n));
    PWSTR roaming = nullptr;
    std::filesystem::path dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DONT_VERIFY | KF_FLAG_NO_PACKAGE_REDIRECTION,
                                       nullptr, &roaming)) &&
        roaming) {
        dir = std::filesystem::path(roaming) / L"bada";
    }
    CoTaskMemFree(roaming);
    return dir;
}

bool InAppContainer() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    DWORD container = 0;
    DWORD size = 0;
    const bool in = GetTokenInformation(token, TokenIsAppContainer, &container, sizeof(container), &size) && container;
    CloseHandle(token);
    return in;
}

constexpr DWORD kSandboxRead = FILE_GENERIC_READ | FILE_GENERIC_EXECUTE;
constexpr BYTE kInherit = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;

// Sandboxed programs read the folder too (the standard, §10.1): Windows keeps an app container out
// of %APPDATA%, so a program that isn't one gives ALL APPLICATION PACKAGES read access to the
// folder, inherited by what is in it and what is written there later. Making the folder first lets
// a sandbox read what a new install writes. Done once per process; nothing changes if it is there.
void LetSandboxesRead(const std::filesystem::path& dir) {
    if (dir.empty() || InAppContainer()) return;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    PSID packages = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-15-2-1", &packages)) return;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetNamedSecurityInfoW(dir.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr,
                              &descriptor) == ERROR_SUCCESS) {
        bool granted = false;
        ACL_SIZE_INFORMATION info = {};
        if (dacl && GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation)) {
            for (DWORD i = 0; i < info.AceCount && !granted; ++i) {
                void* ace = nullptr;
                if (!GetAce(dacl, i, &ace)) continue;
                const auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
                granted = allowed->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
                          (allowed->Header.AceFlags & kInherit) == kInherit &&
                          (allowed->Mask & kSandboxRead) == kSandboxRead &&
                          EqualSid(const_cast<DWORD*>(&allowed->SidStart), packages);
            }
        }
        if (!granted) {
            EXPLICIT_ACCESSW access = {};
            access.grfAccessPermissions = kSandboxRead;
            access.grfAccessMode = GRANT_ACCESS;
            access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
            access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
            access.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
            access.Trustee.ptstrName = static_cast<LPWSTR>(packages);
            // Only the folder's own entries go back: Windows adds the inherited ones itself, and
            // passed along they would be written again as the folder's own.
            std::vector<BYTE> own_buffer(dacl ? info.AclBytesInUse : sizeof(ACL));
            auto* own = reinterpret_cast<PACL>(own_buffer.data());
            InitializeAcl(own, static_cast<DWORD>(own_buffer.size()), ACL_REVISION);
            for (DWORD i = 0; dacl && i < info.AceCount; ++i) {
                void* ace = nullptr;
                if (!GetAce(dacl, i, &ace)) continue;
                const auto* header = static_cast<ACE_HEADER*>(ace);
                if (!(header->AceFlags & INHERITED_ACE)) AddAce(own, ACL_REVISION, MAXDWORD, ace, header->AceSize);
            }
            PACL updated = nullptr;
            if (SetEntriesInAclW(1, &access, own, &updated) == ERROR_SUCCESS) {
                const DWORD result = SetNamedSecurityInfoW(const_cast<wchar_t*>(dir.c_str()), SE_FILE_OBJECT,
                                                           DACL_SECURITY_INFORMATION, nullptr, nullptr, updated, nullptr);
                if (result == ERROR_SUCCESS) {
                    log::Write(L"settings folder: sandboxed programs may read it");
                } else {
                    log::Write(L"settings folder: sandboxed programs can't be let in (%lu)", result);
                }
                LocalFree(updated);
            }
        }
        LocalFree(descriptor);
    }
    LocalFree(packages);
}

// The engine's data (the standard, §11): the folder `data` beside the DLL's own folder, which is
// where the installer puts it ({app}\data, with the DLLs in {app}\x64 and {app}\x86) and the
// build (build\data, with them in build\x64 and build\x86). %BADA_DATA_DIR% names another.
std::filesystem::path DataDir() {
    wchar_t buffer[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"BADA_DATA_DIR", buffer, MAX_PATH);
    if (n && n < MAX_PATH) return std::filesystem::path(std::wstring(buffer, n));
    n = GetModuleFileNameW(DllInstance(), buffer, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    return std::filesystem::path(std::wstring(buffer, n)).parent_path().parent_path() / L"data";
}

}  // namespace

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string Utf8(const wchar_t* text, size_t length) {
    if (!text || !length) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), out.data(), n, nullptr, nullptr);
    return out;
}

std::string Utf8(const std::wstring& s) { return Utf8(s.data(), s.size()); }

const std::wstring& ExeName() {
    static const std::wstring name = [] {
        wchar_t path[MAX_PATH];
        const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring s(path, n);
        const size_t slash = s.find_last_of(L'\\');
        if (slash != std::wstring::npos) s.erase(0, slash + 1);
        for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
        return s;
    }();
    return name;
}

Preset DetectKeyboard() {
    // 7: a Japanese keyboard (106 or 109 keys). Windows can't tell an Apple JIS keyboard from a
    // PC's: that one is the harness setting "keyboard": "jis-mac".
    return GetKeyboardType(0) == 7 ? Preset::kJisPc : Preset::kNoLanguageKeys;
}

Process& GetProcess() {
    std::lock_guard<std::mutex> guard(g_guard);
    if (g_process) return *g_process;
    auto* process = new Process();
    for (const wchar_t* name : kOff) process->off |= ExeName() == name;
    Session::Options options;
    options.config_dir = SettingsDir();
    LetSandboxesRead(options.config_dir);
    options.data_dir = DataDir();
    options.version = BADA_VERSION;
    options.detected = DetectKeyboard();
    options.sink = &StateSinkOfProcess();
    options.log = [](const std::string& line) { log::Write(L"%s", Wide(line).c_str()); };
    // bada-tide: what the helper (src/tide/) published, read when the state is.
    options.tide = []() -> std::string {
        const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, tide::ipc::kStatusMapping);
        if (!mapping) return {};
        std::string text;
        if (const void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)) {
            text = tide::ipc::ReadStatus(view).value_or(std::string());
            UnmapViewOfFile(view);
        }
        CloseHandle(mapping);
        return text;
    };
    const ULONGLONG start = GetTickCount64();
    process->session = Session::Create(std::move(options), &process->error);
    if (process->session) {
        log::Enable(process->session->harness().log);
        log::Write(L"session started in %llu ms, settings in %s", GetTickCount64() - start,
                   process->session->folder().dir().c_str());
    } else {
        // Nothing to read the log setting from: this line is written only when the log is on by
        // its environment variable.
        log::Write(L"the engine can't be used: %s", Wide(process->error).c_str());
    }
    g_process = process;
    return *g_process;
}

Process* PeekProcess() {
    std::lock_guard<std::mutex> guard(g_guard);
    return g_process;
}

void ReleaseProcess() {
    std::lock_guard<std::mutex> guard(g_guard);
    delete g_process;
    g_process = nullptr;
}

}  // namespace bada::tip
