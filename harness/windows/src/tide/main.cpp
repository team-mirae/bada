// bada-tide.exe: bada-tide's device side on Windows (docs/bada-tide-v2.md). One per logon session.
// It reads the settings folder's `tide/*.json`, finds the keyboards they match by their USB
// descriptors, holds each link (major 1: `hello`, then `state` every third of the lease and at once
// on every change; major 2: a session first, `hello` and `auth`, with the pairing key), and hands
// each key bada takes to the text service of the thread that has the keyboard focus. It pairs a
// keyboard, and erases its pairings, when the user asks in the input menu, and shows the prompt
// and the outcome in a window of its own. Everything it decides is src/core/tide.h; this is the
// devices, the clock, the keys kept, the randomness, the window and the messages
// (src/core/tide_ipc.h).
//
// A separate process, as on macOS: the text service lives in every app, and one keyboard has one
// link. The text service starts it (TextService::EnsureTideHelper) while the folder has a
// translator. It ends when the folder has none; its leases then run out by themselves.
//
// The keyboard is opened non-exclusively (FILE_SHARE_READ | FILE_SHARE_WRITE), so other programs
// (PFU's tool, a status script) still reach it. A send waits at most 250 ms.
//
// A pairing key (bada-tide §3) is kept in %LOCALAPPDATA%\bada\tide-keys\<translator id>.bin: the
// slot byte and the 32 bytes of K, encrypted with DPAPI for the user (CryptProtectData). Forget
// deletes the file once the keyboard freed the key's slot (or can't free one); until then the
// forget is pending, in this process only, and the window says why it waits. Randomness is
// BCryptGenRandom's.
//
//   bada-tide.exe             runs until the folder has no translator
//   bada-tide.exe --verbose   the same, and says what happens on stderr
#include <windows.h>

#include <bcrypt.h>
#include <dbt.h>
#include <dpapi.h>
#include <hidsdi.h>
#include <setupapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <shellapi.h>
#include <shlobj.h>

#include "json.h"
#include "state_block.h"
#include "tide.h"
#include "tide_crypto.h"
#include "tide_ipc.h"

namespace fs = std::filesystem;
using namespace bada;
using namespace bada::tide;

namespace {

constexpr UINT_PTR kTimer = 1;
constexpr UINT kTickMs = 250;
constexpr UINT WM_TIDE_REPORT = WM_APP + 1;  // lParam: Report*, from a reader thread
constexpr UINT WM_TIDE_GONE = WM_APP + 2;    // wParam: the device's serial
constexpr UINT WM_TIDE_COMMAND = WM_APP + 3; // the commands in g_commands
constexpr wchar_t kPairingClass[] = L"com.teammirae.bada.tide.pairing";
constexpr wchar_t kStateMapping[] = L"Local\\com.teammirae.bada.state.v2.{5B6D78A1-D25C-40FC-B4FF-4AA02120BD84}";
constexpr wchar_t kStateMessage[] = L"com.teammirae.bada.state";
// What marks a key the text service injected itself (src/tip/guids.h): the helper's own
// fallback is not marked, so a text service reads it like the key it is.

bool g_verbose = false;
fs::path g_log_file;
HWND g_window = nullptr;
UINT g_host_message = 0, g_key_message = 0, g_ask_message = 0, g_status_message = 0, g_state_message = 0;

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string Utf8(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Lower(std::wstring s) {
    for (wchar_t& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

void Note(const char* format, ...) {
    if (!g_verbose && g_log_file.empty()) return;
    char line[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char stamp[32];
    std::snprintf(stamp, sizeof(stamp), "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    if (g_verbose) std::fprintf(stderr, "%s%s\n", stamp, line);
    if (!g_log_file.empty()) {
        std::ofstream out(g_log_file, std::ios::app | std::ios::binary);
        out << stamp << GetCurrentProcessId() << " bada-tide.exe " << line << "\n";
    }
}

// The settings folder (the standard, §10.1), as the text service finds it.
fs::path SettingsDir() {
    wchar_t buffer[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"BADA_CONFIG_DIR", buffer, MAX_PATH);
    if (n && n < MAX_PATH) return fs::path(std::wstring(buffer, n));
    PWSTR roaming = nullptr;
    fs::path dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_DONT_VERIFY, nullptr, &roaming)) && roaming) {
        dir = fs::path(roaming) / L"bada";
    }
    CoTaskMemFree(roaming);
    return dir;
}

std::string ReadFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

// The diagnostic log, as the text service has it: on with the harness setting "log", in
// %LOCALAPPDATA%\bada\bada.log; %BADA_LOG_FILE% names another file and turns it on by itself.
void FindLog(const fs::path& settings) {
    g_log_file.clear();
    wchar_t buffer[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"BADA_LOG_FILE", buffer, MAX_PATH);
    if (n && n < MAX_PATH) {
        g_log_file = fs::path(std::wstring(buffer, n));
        return;
    }
    const auto parsed = json::Parse(ReadFile(settings / L"settings.json"));
    const json::Value* harness = parsed ? parsed->Get("harness") : nullptr;
    const json::Value* ours = harness ? harness->Get("com.teammirae.bada.windows") : nullptr;
    if (!ours || !ours->GetBool("log")) return;
    PWSTR local = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &local)) && local) {
        g_log_file = fs::path(local) / L"bada" / L"bada.log";
    }
    CoTaskMemFree(local);
}

// --- randomness and the keys kept

// The platform's secure random source (bada-tide §3). If it fails, nothing goes on: the helper
// stops, and a text service starts it again later.
void SecureRandom(std::uint8_t* out, size_t size) {
    if (BCryptGenRandom(nullptr, out, static_cast<ULONG>(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        Note("no random numbers: stopping");
        ExitProcess(1);
    }
}

fs::path KeyDir() {
    PWSTR local = nullptr;
    fs::path dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DONT_VERIFY, nullptr, &local)) && local) {
        dir = fs::path(local) / L"bada" / L"tide-keys";
    }
    CoTaskMemFree(local);
    return dir;
}

// The file of a translator's key. The id is a slug (Translator::Parse checks), so it is a file name.
fs::path KeyFile(const std::string& id) {
    const fs::path dir = KeyDir();
    return dir.empty() ? dir : dir / (Wide(id) + L".bin");
}

std::optional<Pairing> LoadKey(const std::string& id) {
    const fs::path file = KeyFile(id);
    if (file.empty()) return std::nullopt;
    std::string sealed = ReadFile(file);
    if (sealed.empty()) return std::nullopt;
    DATA_BLOB in = {static_cast<DWORD>(sealed.size()), reinterpret_cast<BYTE*>(sealed.data())};
    DATA_BLOB out = {};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        Note("%s: the kept key can't be read (%lu)", id.c_str(), GetLastError());
        return std::nullopt;
    }
    std::optional<Pairing> p;
    if (out.cbData == 33) {
        p.emplace();
        p->slot = out.pbData[0];
        std::copy_n(out.pbData + 1, 32, p->key.begin());
    }
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return p;
}

bool SaveKey(const std::string& id, const Pairing& p) {
    const fs::path file = KeyFile(id);
    if (file.empty()) return false;
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    BYTE plain[33];
    plain[0] = static_cast<BYTE>(p.slot);
    std::copy(p.key.begin(), p.key.end(), plain + 1);
    DATA_BLOB in = {sizeof(plain), plain};
    DATA_BLOB out = {};
    const BOOL sealed =
        CryptProtectData(&in, L"bada-tide key", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out);
    SecureZeroMemory(plain, sizeof(plain));
    if (!sealed) {
        Note("%s: the key can't be sealed (%lu)", id.c_str(), GetLastError());
        return false;
    }
    // A temporary file, then a rename: a file is never half written.
    fs::path temp = file;
    temp += L".tmp";
    bool ok = false;
    {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(out.pbData), static_cast<std::streamsize>(out.cbData));
        ok = f.good();
    }
    LocalFree(out.pbData);
    ok = ok && MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
    if (!ok) {
        fs::remove(temp, ec);
        Note("%s: the key can't be written", id.c_str());
    }
    return ok;
}

void ForgetKey(const std::string& id) {
    const fs::path file = KeyFile(id);
    std::error_code ec;
    if (!file.empty()) fs::remove(file, ec);
}

// --- translators

struct Problem {
    std::string file, path, code, message;
};

std::vector<Translator> g_translators;
std::vector<Problem> g_problems;
std::map<std::string, Pairing> g_keys;  // the keys kept, of the major-2 translators in the folder
// Pending forgets (bada-tide §3), by translator: what the user was last told about each.
std::map<std::string, std::string> g_forgetting;

bool HasTranslators(const fs::path& dir) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.path().extension() == L".json") return true;
    }
    return false;
}

// Reads tide/*.json again. True when the set of translators changed.
bool LoadTranslators(const fs::path& dir) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.path().extension() == L".json") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    std::vector<Translator> found;
    std::vector<Problem> problems;
    for (const fs::path& path : files) {
        const std::string file = "tide/" + Utf8(path.filename().wstring());
        std::string why;
        bool denied = false;
        std::optional<Translator> t = Translator::Parse(ReadFile(path), &why, &denied);
        if (!t) {
            if (denied) {
                problems.push_back({file, why + ".send", "denied",
                                    "the " + why + " template begins like a request bada-tide never sends (§10)"});
            } else {
                problems.push_back({file, "", "bad-value", why});
            }
            Note("%s: not used (%s)", file.c_str(), why.c_str());
            continue;
        }
        if (std::any_of(found.begin(), found.end(), [&](const Translator& o) { return o.id == t->id; })) {
            problems.push_back({file, "id", "duplicate-translator", "another translator has the id " + t->id});
            continue;
        }
        found.push_back(std::move(*t));
    }
    // The same files read the same way: nothing to restart. (A translator's content is compared by
    // what it was read from.)
    static std::string last;
    std::string key;
    for (const fs::path& p : files) key += ReadFile(p) + "\n\x1f";
    const bool changed = key != last;
    last = key;
    g_translators = std::move(found);
    g_problems = std::move(problems);
    // The keys of the major-2 translators: a translator removed keeps its file until Forget (§11).
    if (changed) {
        g_keys.clear();
        for (const Translator& t : g_translators) {
            if (t.major != 2) continue;
            if (std::optional<Pairing> p = LoadKey(t.id)) g_keys[t.id] = *p;
        }
        // A translator turned off takes its pending forget with it: the key stays (§3, §11).
        for (auto it = g_forgetting.begin(); it != g_forgetting.end();) {
            it = g_keys.count(it->first) ? std::next(it) : g_forgetting.erase(it);
        }
    }
    return changed;
}

// --- devices

struct Report {
    std::uint64_t serial;
    std::vector<std::uint8_t> bytes;
};

struct Device {
    std::uint64_t serial = 0;
    std::wstring path;
    HANDLE handle = INVALID_HANDLE_VALUE;
    HANDLE stop = nullptr;
    size_t in_length = 0, out_length = 0;  // with the report id byte
    std::string product;                    // the keyboard's USB product name, UTF-8; may be empty
    std::unique_ptr<Link> link;
    std::thread reader;
    // A taken key whose press went to this window: its release goes there too.
    std::map<std::string, HWND> pressed_to;
};

std::vector<std::unique_ptr<Device>> g_devices;
std::uint64_t g_next_serial = 1;

void ReadLoop(Device* d) {
    std::vector<std::uint8_t> buffer(d->in_length);
    OVERLAPPED ov = {};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const std::uint64_t serial = d->serial;
    const HANDLE handles[2] = {ov.hEvent, d->stop};
    for (;;) {
        ResetEvent(ov.hEvent);
        DWORD got = 0;
        if (!::ReadFile(d->handle, buffer.data(), static_cast<DWORD>(buffer.size()), &got, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) break;
            const DWORD w = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            if (w != WAIT_OBJECT_0) {
                CancelIoEx(d->handle, &ov);
                GetOverlappedResult(d->handle, &ov, &got, TRUE);
                CloseHandle(ov.hEvent);
                return;  // stopped
            }
            if (!GetOverlappedResult(d->handle, &ov, &got, FALSE)) break;
        }
        if (got > 1) {
            // The first byte is the report id (0: the device has none).
            auto* r = new Report{serial, std::vector<std::uint8_t>(buffer.begin() + 1, buffer.begin() + got)};
            if (!PostMessageW(g_window, WM_TIDE_REPORT, 0, reinterpret_cast<LPARAM>(r))) delete r;
        }
    }
    CloseHandle(ov.hEvent);
    PostMessageW(g_window, WM_TIDE_GONE, static_cast<WPARAM>(serial), 0);
}

void Close(Device& d) {
    if (d.stop) SetEvent(d.stop);
    if (d.reader.joinable()) d.reader.join();
    if (d.handle != INVALID_HANDLE_VALUE) CloseHandle(d.handle);
    if (d.stop) CloseHandle(d.stop);
    d.handle = INVALID_HANDLE_VALUE;
    d.stop = nullptr;
}

void CloseAll() {
    for (auto& d : g_devices) Close(*d);
    g_devices.clear();
}

// Sends one report: never longer than 250 ms (bada-tide §8: a send that can't go now goes at the
// next renewal).
bool Send(Device& d, const std::vector<std::uint8_t>& report) {
    std::vector<std::uint8_t> out(d.out_length, 0);
    std::copy_n(report.begin(), std::min(report.size(), out.size() - 1), out.begin() + 1);
    OVERLAPPED ov = {};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD wrote = 0;
    bool ok = WriteFile(d.handle, out.data(), static_cast<DWORD>(out.size()), &wrote, &ov) != FALSE;
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(ov.hEvent, 250) == WAIT_OBJECT_0) {
            ok = GetOverlappedResult(d.handle, &ov, &wrote, FALSE) != FALSE;
        } else {
            CancelIoEx(d.handle, &ov);
            GetOverlappedResult(d.handle, &ov, &wrote, TRUE);
            ok = false;
        }
    }
    CloseHandle(ov.hEvent);
    if (!ok) Note("%s: send failed", d.link->translator().id.c_str());
    return ok;
}

// What a HID interface is, read without opening it for reading or writing.
struct Info {
    int vendor = 0, product = 0, version = 0, usage_page = 0, usage = 0;
    size_t in_length = 0, out_length = 0;
    std::wstring product_name;  // the keyboard's USB product name ("HHKB-Hybrid"), if it has one
};

std::optional<Info> Describe(const std::wstring& path) {
    const HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;
    Info info;
    HIDD_ATTRIBUTES attributes = {sizeof(attributes)};
    PHIDP_PREPARSED_DATA preparsed = nullptr;
    HIDP_CAPS caps = {};
    const bool ok = HidD_GetAttributes(h, &attributes) && HidD_GetPreparsedData(h, &preparsed) &&
                    HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS;
    if (preparsed) HidD_FreePreparsedData(preparsed);
    wchar_t product[127] = {};  // USB string descriptors hold at most 126 characters
    if (ok && HidD_GetProductString(h, product, sizeof(product) - sizeof(wchar_t))) info.product_name = product;
    CloseHandle(h);
    if (!ok) return std::nullopt;
    info.vendor = attributes.VendorID;
    info.product = attributes.ProductID;
    info.version = attributes.VersionNumber;
    info.usage_page = caps.UsagePage;
    info.usage = caps.Usage;
    info.in_length = caps.InputReportByteLength;
    info.out_length = caps.OutputReportByteLength;
    return info;
}

std::vector<std::wstring> HidPaths() {
    std::vector<std::wstring> paths;
    GUID hid;
    HidD_GetHidGuid(&hid);
    const HDEVINFO set = SetupDiGetClassDevsW(&hid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return paths;
    SP_DEVICE_INTERFACE_DATA item = {sizeof(item)};
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &hid, i, &item); ++i) {
        DWORD size = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &item, nullptr, 0, &size, nullptr);
        if (!size) continue;
        std::vector<std::uint8_t> buffer(size);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(set, &item, detail, size, nullptr, nullptr)) {
            paths.push_back(Lower(detail->DevicePath));
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return paths;
}

void PublishStatus();

// Finds the keyboards that match a translator and opens the new ones; forgets the ones gone.
void Scan() {
    const std::vector<std::wstring> paths = HidPaths();
    bool changed = false;
    // Gone: a keyboard that comes back is a new one (bada-tide §5).
    for (auto it = g_devices.begin(); it != g_devices.end();) {
        if (std::find(paths.begin(), paths.end(), (*it)->path) == paths.end()) {
            Note("%s: keyboard gone", (*it)->link->translator().id.c_str());
            Close(**it);
            it = g_devices.erase(it);
            changed = true;
        } else {
            ++it;
        }
    }
    for (const std::wstring& path : paths) {
        if (std::any_of(g_devices.begin(), g_devices.end(), [&](const auto& d) { return d->path == path; })) continue;
        const std::optional<Info> info = Describe(path);
        if (!info) continue;
        // Every translator that matches the interface: one link tries them in turn (bada-tide §5).
        std::vector<Translator> group;
        for (const Translator& t : g_translators) {
            const Translator::Match& m = t.match;
            if (info->vendor != m.vendor_id || info->product != m.product_id || info->usage_page != m.usage_page ||
                info->usage != m.usage || !m.Accepts(info->version)) {
                continue;
            }
            // The report size, without the report id byte.
            if (info->in_length != static_cast<size_t>(m.report_size) + 1 ||
                info->out_length != static_cast<size_t>(m.report_size) + 1) {
                continue;
            }
            group.push_back(t);
        }
        if (group.empty()) continue;
        const std::string id = group.front().id;
        const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            Note("%s: couldn't open the keyboard (%lu)", id.c_str(), GetLastError());
            continue;
        }
        auto d = std::make_unique<Device>();
        d->serial = g_next_serial++;
        d->path = path;
        d->handle = h;
        d->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        d->in_length = info->in_length;
        d->out_length = info->out_length;
        d->product = Utf8(info->product_name);
        d->link = std::make_unique<Link>(std::move(group), SecureRandom);
        for (const Translator& t : d->link->translators()) {
            if (const auto k = g_keys.find(t.id); k != g_keys.end()) d->link->SetPairing(t.id, k->second);
            // A forget that waited for the keyboard goes on with it (§3).
            if (g_forgetting.count(t.id)) d->link->Forget(t.id, GetTickCount64());
        }
        d->reader = std::thread(ReadLoop, d.get());
        Note("%s: keyboard connected (%04x:%04x rev %04x, %zu translator(s))", id.c_str(), info->vendor, info->product,
             info->version, d->link->translators().size());
        g_devices.push_back(std::move(d));
        changed = true;
    }
    if (changed) PublishStatus();
}

// --- the text services

std::map<DWORD, Host> g_hosts;  // by thread: what each text service last said
DWORD g_focus_thread = 0;      // the thread whose text service has the keyboard focus; 0 none
Host g_last_host;              // the last host known, for when no text service has focus

// The thread whose text service has the keyboard's focus, from the published state: the field
// with focus is the one that shows (src/tip/state_shared.h), and its program is in the foreground.
DWORD FocusThread(Host* from_state) {
    const HANDLE mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, kStateMapping);
    if (!mapping) return 0;
    DWORD thread = 0;
    if (const void* view = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0)) {
        if (const std::optional<state::Snapshot> s = state::Read(view, state::kBlockSize)) {
            from_state->mode = (s->flags & state::kFlagHenkan) ? Mode::kHenkan : Mode::kMuhenkan;
            from_state->caps = (s->flags & state::kFlagCapsLock) != 0;
            DWORD foreground = 0;
            if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &foreground);
            if ((s->flags & state::kFlagActive) && s->process_id == foreground) thread = s->thread_id;
        }
        UnmapViewOfFile(view);
    }
    CloseHandle(mapping);
    return thread;
}

HWND ThreadWindow(DWORD thread) {
    return thread ? FindWindowExW(HWND_MESSAGE, nullptr, ipc::kThreadClass, std::to_wstring(thread).c_str()) : nullptr;
}

// The state every link sends now (bada-tide §2): the focused text service's. With no text service
// of bada in focus, bada takes nothing, so the keys are Windows' (as macOS takes them only while
// one of bada's modes is the input source).
Host CurrentHost() {
    Host from_state = g_last_host;
    const DWORD focus = FocusThread(&from_state);
    if (focus != g_focus_thread) {
        g_focus_thread = focus;
        if (focus && !g_hosts.count(focus)) {
            if (HWND w = ThreadWindow(focus)) PostMessageW(w, g_ask_message, 0, 0);
        }
    }
    if (focus) {
        const auto it = g_hosts.find(focus);
        if (it != g_hosts.end()) {
            g_last_host = it->second;
            return it->second;
        }
    }
    Host host = from_state;
    host.take.clear();
    return host;
}

// Hands a taken key to the text service in focus; a release goes where its press went. If there
// is none (focus moved to a program without bada in between), the key goes to Windows as a key.
void Deliver(Device& d, const Link::Key& key) {
    HWND target = nullptr;
    if (key.down) {
        target = ThreadWindow(g_focus_thread);
        d.pressed_to[key.code] = target;
    } else {
        const auto it = d.pressed_to.find(key.code);
        if (it != d.pressed_to.end()) {
            target = it->second;
            d.pressed_to.erase(it);
        }
    }
    WPARAM wparam = 0;
    LPARAM lparam = 0;
    ipc::PackKey({key.code, key.down, key.mods}, reinterpret_cast<std::uintptr_t*>(&wparam),
                 reinterpret_cast<std::intptr_t*>(&lparam));
    if (target && PostMessageW(target, g_key_message, wparam, lparam)) {
        Note("%s: %s %s -> thread window %p", d.link->translator().id.c_str(), key.code.c_str(),
             key.down ? "down" : "up", static_cast<void*>(target));
        return;
    }
    // By scan code, as the keyboard would have sent it (src/core/keys.cpp).
    static const std::map<std::string, WORD> scans = {{"Backquote", 0x29}, {"NonConvert", 0x7B}, {"Convert", 0x79},
                                                      {"KanaMode", 0x70},  {"Lang2", 0x71},      {"Lang1", 0x72},
                                                      {"CapsLock", 0x3A}};
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wScan = scans.at(key.code);
    in.ki.dwFlags = KEYEVENTF_SCANCODE | (key.down ? 0 : KEYEVENTF_KEYUP);
    SendInput(1, &in, sizeof(INPUT));
    Note("%s: %s %s -> Windows (no text service of bada in focus)", d.link->translator().id.c_str(), key.code.c_str(),
         key.down ? "down" : "up");
}

// --- status

HANDLE g_status_mapping = nullptr;
void* g_status_view = nullptr;
std::string g_last_status;

void PublishStatus() {
    json::Value links = json::Array();
    for (const auto& d : g_devices) links.Push(d->link->Published());
    json::Value problems = json::Array();
    for (const Problem& p : g_problems) {
        json::Value item = json::Object();
        item.Set("file", json::Str(p.file)).Set("path", json::Str(p.path)).Set("code", json::Str(p.code));
        item.Set("message", json::Str(p.message)).Set("level", json::Str("error"));
        problems.Push(std::move(item));
    }
    // What the input menu offers (bada-tide §3): each major-2 translator in the folder.
    json::Value pairing = json::Array();
    for (const Translator& t : g_translators) {
        if (t.major != 2) continue;
        bool connected = false, busy = false;
        // The menu names the keyboard by its USB product name: the translator's name is too long
        // for a menu item. Without a connected keyboard that has one, the translator's id.
        std::string name;
        for (const auto& d : g_devices) {
            for (const Translator& o : d->link->translators()) {
                if (o.id != t.id) continue;
                connected = true;
                if (name.empty()) name = d->product;
                busy = busy || d->link->Busy();
            }
        }
        json::Value item = json::Object();
        item.Set("id", json::Str(t.id)).Set("name", json::Str(name.empty() ? t.id : name)).Set("connected", json::Bool(connected));
        item.Set("paired", json::Bool(g_keys.count(t.id) != 0)).Set("busy", json::Bool(busy));
        item.Set("forgetting", json::Bool(g_forgetting.count(t.id) != 0));
        pairing.Push(std::move(item));
    }
    json::Value status = json::Object();
    status.Set("links", std::move(links)).Set("problems", std::move(problems)).Set("pairing", std::move(pairing));
    const std::string text = json::Write(status);
    if (text == g_last_status) return;
    g_last_status = text;
    if (!g_status_view) {
        g_status_mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                              static_cast<DWORD>(ipc::kStatusSize), ipc::kStatusMapping);
        if (g_status_mapping) g_status_view = MapViewOfFile(g_status_mapping, FILE_MAP_WRITE, 0, 0, 0);
    }
    ipc::WriteStatus(g_status_view, text);
    std::string summary;
    for (const auto& d : g_devices) {
        summary += (summary.empty() ? "" : ", ") + d->link->translator().id + "=" + Link::PhaseName(d->link->phase());
    }
    Note("status: %s", summary.empty() ? "no keyboard" : summary.c_str());
    if (HWND w = ThreadWindow(g_focus_thread)) PostMessageW(w, g_status_message, 0, 0);
}

// --- pairing (bada-tide §3)

// The window that says what to do and how it ended: one at a time.
struct PairingUi {
    HWND window = nullptr, text = nullptr, button = nullptr;
    HFONT font = nullptr;
    std::uint64_t serial = 0;  // the keyboard's device
    std::string translator, name;
    bool erase = false;
    bool forget = false;  // it says how a forget goes: closing it cancels nothing
    bool done = false;
};
PairingUi g_ui;

Device* FindDevice(std::uint64_t serial) {
    for (auto& d : g_devices) {
        if (d->serial == serial) return d.get();
    }
    return nullptr;
}

void SetUiText(const std::wstring& text, bool done) {
    if (!g_ui.window) return;
    SetWindowTextW(g_ui.text, text.c_str());
    if (done) {
        g_ui.done = true;
        SetWindowTextW(g_ui.button, L"Close");
    }
}

void EndUi(const std::wstring& text) { SetUiText(text, true); }

LRESULT CALLBACK PairingProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_COMMAND:
            if (LOWORD(wparam) == IDCANCEL || LOWORD(wparam) == IDOK) DestroyWindow(window);
            return 0;
        case WM_CLOSE:
            DestroyWindow(window);
            return 0;
        case WM_DESTROY:
            // Cancel: the request stops going out; what the keyboard stored by then stays (§3). A
            // forget's window only closes: the menu cancels the forget.
            if (!g_ui.done && !g_ui.forget) {
                if (Device* d = FindDevice(g_ui.serial)) {
                    d->link->Cancel();
                    d->link->TakeOutcome();
                    Note("%s: %s cancelled", g_ui.translator.c_str(), g_ui.erase ? "erasing" : "pairing");
                }
            }
            if (g_ui.font) DeleteObject(g_ui.font);
            g_ui = PairingUi{};
            PublishStatus();
            return 0;
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wparam), TRANSPARENT);
            return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

// A plain window, in the middle of the screen, above the others: the prompt, and Cancel (or
// Close). `activate` false: shown without taking the focus (news nobody asked for just now).
bool OpenUi(const std::wstring& title, const std::wstring& text, bool activate = true, const wchar_t* button = L"Cancel") {
    static const bool registered = [] {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = PairingProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
        wc.lpszClassName = kPairingClass;
        return RegisterClassW(&wc) != 0;
    }();
    if (!registered) return false;
    const int width = 480, height = 240;
    RECT work = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT frame = {0, 0, width, height};
    AdjustWindowRectEx(&frame, style, FALSE, WS_EX_DLGMODALFRAME);
    const int w = frame.right - frame.left, h = frame.bottom - frame.top;
    g_ui.window = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, kPairingClass, title.c_str(), style,
                                  work.left + (work.right - work.left - w) / 2, work.top + (work.bottom - work.top - h) / 2,
                                  w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_ui.window) return false;
    NONCLIENTMETRICSW metrics = {sizeof(metrics)};
    if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0)) {
        g_ui.font = CreateFontIndirectW(&metrics.lfMessageFont);
    }
    g_ui.text = CreateWindowExW(0, L"STATIC", text.c_str(), WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX, 20, 20,
                                width - 40, height - 80, g_ui.window, nullptr, GetModuleHandleW(nullptr), nullptr);
    g_ui.button = CreateWindowExW(0, L"BUTTON", button, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                                  width - 120, height - 48, 100, 28, g_ui.window,
                                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDCANCEL)), GetModuleHandleW(nullptr), nullptr);
    if (g_ui.font) {
        SendMessageW(g_ui.text, WM_SETFONT, reinterpret_cast<WPARAM>(g_ui.font), FALSE);
        SendMessageW(g_ui.button, WM_SETFONT, reinterpret_cast<WPARAM>(g_ui.font), FALSE);
    }
    if (!activate) {
        ShowWindow(g_ui.window, SW_SHOWNOACTIVATE);
        return true;
    }
    ShowWindow(g_ui.window, SW_SHOWNORMAL);
    SetForegroundWindow(g_ui.window);
    SetFocus(g_ui.button);
    return true;
}

// --- Forget this keyboard (bada-tide §3)

// What the window calls a keyboard: a connected one's USB product name, or the translator's id.
std::string KeyboardName(const std::string& id) {
    for (const auto& d : g_devices) {
        for (const Translator& t : d->link->translators()) {
            if (t.id == id && !d->product.empty()) return d->product;
        }
    }
    return id;
}

// A forget's news, in the window: a pairing that runs keeps the window, and the news goes to the
// log only. `activate`: the user just asked.
void SayForget(const std::string& id, const std::string& message, bool done, bool activate) {
    Note("%s: forget: %s", id.c_str(), message.c_str());
    if (g_ui.window && !g_ui.forget && !g_ui.done) return;
    if (g_ui.window && g_ui.forget) {
        g_ui.translator = id;
        SetUiText(Wide(message), done);
        if (activate) SetForegroundWindow(g_ui.window);
        else ShowWindow(g_ui.window, SW_SHOWNOACTIVATE);
        return;
    }
    if (g_ui.window) DestroyWindow(g_ui.window);
    g_ui.forget = true;
    g_ui.translator = id;
    if (!OpenUi(L"bada: Forget Keyboard", Wide(message), activate, L"Close")) {
        g_ui = PairingUi{};
        return;
    }
    g_ui.forget = true;  // OpenUi kept the rest of g_ui
    g_ui.translator = id;
    g_ui.done = done;
}

// Why each pending forget waits: told once for each reason (§3).
void TellForgets() {
    using Kind = Link::ForgetWait::Kind;
    for (auto& [id, told] : g_forgetting) {
        const std::string name = KeyboardName(id);
        bool linked = false;
        std::optional<Link::ForgetWait> wait;
        for (const auto& d : g_devices) {
            if (!d->link->Forgetting() || d->link->ForgettingTranslator() != id) continue;
            linked = true;
            if (!wait) wait = d->link->Waiting();
        }
        std::string why;
        if (!linked) {
            why = name + " isn't connected. Connect it to free its slot.";
        } else if (wait) {
            switch (wait->kind) {
                case Kind::kConflict: why = wait->detail + " is running. Quit it to free the keyboard's slot."; break;
                case Kind::kBlocked:
                    why = "the keyboard refuses bada-tide for now (another program used its channel, or tide is off in its "
                          "current mode). bada tries again by itself.";
                    break;
                case Kind::kSilent: why = "the keyboard doesn't answer. bada tries again by itself."; break;
                case Kind::kPairing: why = "a pairing or an erase runs on the keyboard."; break;
                case Kind::kOtherMajor: why = "the keyboard doesn't speak bada-tide 2 now. bada tries again by itself."; break;
                case Kind::kAnswered: why = "the keyboard answered " + wait->detail + ". bada tries again in a minute."; break;
            }
        }
        if (why.empty() || why == told) continue;
        told = why;
        SayForget(id,
                  "Forget is waiting: " + why +
                      "\r\n\r\nUntil then bada keeps the key and doesn't use it. Cancel Forgetting in the input menu "
                      "keeps the pairing. If bada stops first, the keyboard stays paired.",
                  false, false);
    }
}

// What the user does, before anything is sent (§3, step 2).
std::wstring Prompt(const Translator& t, bool erase) {
    std::wstring text = erase ? L"Erasing every pairing on " + Wide(t.name) +
                                    L". Every computer paired with it, this one too, has to pair again."
                              : L"Pairing with " + Wide(t.name) + L".";
    text += L"\r\n\r\nHold A S D F (and nothing else) on the keyboard for 2 seconds.";
    if (!t.pairing.empty()) text += L"\r\n\r\nThe keyboard's confirmation: " + Wide(t.pairing) + L".";
    return text;
}

std::wstring OutcomeText(const Link::Outcome& o) {
    using Kind = Link::Outcome::Kind;
    switch (o.kind) {
        case Kind::kPaired:
            return L"Paired: the keyboard keeps bada's key in slot " + std::to_wstring(o.slot) +
                   L". bada links to it by itself from now on.";
        case Kind::kErased:
            return L"Every pairing on the keyboard is erased. Pair it again to use it with bada.";
        case Kind::kTimeout:
            return o.erase ? L"Not confirmed within 60 seconds. Nothing was erased."
                           : L"Not confirmed within 60 seconds. Nothing was stored.";
        case Kind::kFull:
            return L"Every slot on the keyboard is used: Erase All Pairings frees them.";
        case Kind::kBlocked:
            return L"Blocked: the keyboard refuses tide now (another program used its channel, or the keyboard is in "
                   L"a mode where tide is off). Try again in a moment.";
        case Kind::kConflict:
            return Wide(o.detail) + L" is running and uses the same channel. Quit it, then try again.";
        case Kind::kCancelled:
            return L"Cancelled.";
        case Kind::kOther:
            break;
    }
    return L"The keyboard refused it (" + Wide(o.detail) + L").";
}

// The keys a link found or dropped, kept or deleted, and the other keyboards of the same
// translator told (a key is for a model, not one keyboard: §3).
void AfterLink(Device& d) {
    for (const Link::KeyChange& change : d.link->TakeKeyChanges()) {
        if (change.pairing) {
            SaveKey(change.translator, *change.pairing);
            g_keys[change.translator] = *change.pairing;
        } else {
            ForgetKey(change.translator);
            g_keys.erase(change.translator);
        }
        for (auto& other : g_devices) {
            if (other.get() != &d) other->link->SetPairing(change.translator, change.pairing);
        }
    }
    if (std::optional<Link::Outcome> o = d.link->TakeOutcome()) {
        Note("%s: %s", o->translator.c_str(), Utf8(OutcomeText(*o)).c_str());
        if (g_ui.window && !g_ui.forget && g_ui.serial == d.serial && o->kind != Link::Outcome::Kind::kCancelled) {
            EndUi(OutcomeText(*o));
        }
    }
    // A forget ended (§3): the key's file goes, and the other keyboards of the model drop it.
    if (std::optional<Link::Forgotten> f = d.link->TakeForgotten()) {
        using How = Link::Forgotten::How;
        ForgetKey(f->translator);
        g_keys.erase(f->translator);
        for (auto& other : g_devices) {
            if (other.get() != &d) other->link->SetPairing(f->translator, std::nullopt);
        }
        std::string message = "bada forgot its key for " + KeyboardName(f->translator);
        switch (f->how) {
            case How::kFreed: message += ", and the keyboard freed its slot."; break;
            case How::kNotHeld: message += ". The keyboard no longer had it: there was no slot to free."; break;
            case How::kImpossible: message += ". The keyboard can't free one slot: it keeps it until Erase All Pairings."; break;
        }
        if (g_forgetting.erase(f->translator)) SayForget(f->translator, message, true, false);
        else Note("%s: %s", f->translator.c_str(), message.c_str());
    }
}

std::deque<std::pair<ipc::Command, std::string>> g_commands;  // from WM_COPYDATA, to run

void Tick();

// A command of the user's from the input menu (src/core/tide_ipc.h), for a major-2 translator in
// the folder (no other id names a file).
void RunCommand(ipc::Command command, const std::string& id) {
    if (std::none_of(g_translators.begin(), g_translators.end(),
                     [&](const Translator& t) { return t.id == id && t.major == 2; })) {
        Note("a command for %s, which is no major-2 translator in the folder", id.c_str());
        return;
    }
    if (command == ipc::Command::kForget) {
        // §3: the keyboard frees bada's slot first (unpair), then the key goes. Until the keyboard
        // can be asked, the forget is pending; the key goes without freeing only where the
        // translator or the keyboard has no unpair.
        if (!g_keys.count(id) || g_forgetting.count(id)) return;
        const Translator& t = *std::find_if(g_translators.begin(), g_translators.end(),
                                            [&](const Translator& x) { return x.id == id && x.major == 2; });
        if (!t.unpair_send) {
            ForgetKey(id);
            g_keys.erase(id);
            for (auto& d : g_devices) d->link->SetPairing(id, std::nullopt);
            SayForget(id, "bada forgot its key for " + KeyboardName(id) + ". The keyboard keeps its slot until Erase All Pairings.",
                      true, true);
            PublishStatus();
            return;
        }
        g_forgetting[id] = "";
        SayForget(id, "Freeing bada's slot on " + KeyboardName(id) + "\xE2\x80\xA6", false, true);
        const std::uint64_t now = GetTickCount64();
        for (auto& d : g_devices) d->link->Forget(id, now);
        Tick();
        return;
    }
    if (command == ipc::Command::kCancelForget) {
        if (!g_forgetting.erase(id)) return;
        for (auto& d : g_devices) {
            if (d->link->Forgetting() && d->link->ForgettingTranslator() == id) d->link->CancelForget();
        }
        SayForget(id, "Forgetting " + KeyboardName(id) + " is cancelled: bada keeps its key, and the keyboard stays paired.",
                  true, true);
        Tick();
        return;
    }
    if (command == ipc::Command::kPair && g_forgetting.count(id)) {
        SayForget(id, KeyboardName(id) + " is being forgotten: Cancel Forgetting in the input menu first, then pair.", false,
                  true);
        return;
    }
    // One at a time: one that runs comes to the front; one that ended makes way, and so does a
    // forget's window (closing it cancels nothing).
    if (g_ui.window && !g_ui.done && !g_ui.forget) {
        SetForegroundWindow(g_ui.window);
        return;
    }
    if (g_ui.window) DestroyWindow(g_ui.window);
    const bool erase = command == ipc::Command::kUnpairAll;
    for (auto& d : g_devices) {
        for (const Translator& t : d->link->translators()) {
            if (t.id != id || t.major != 2) continue;
            const std::uint64_t now = GetTickCount64();
            if (!(erase ? d->link->UnpairAll(id, now) : d->link->Pair(id, now))) return;
            g_ui.serial = d->serial;
            g_ui.translator = id;
            g_ui.name = t.name;
            g_ui.erase = erase;
            if (!OpenUi(erase ? L"bada: Erase All Pairings" : L"bada: Pair Keyboard", Prompt(t, erase))) {
                d->link->Cancel();
                d->link->TakeOutcome();
                g_ui = PairingUi{};
                return;
            }
            Note("%s: %s", id.c_str(), erase ? "erasing every pairing" : "pairing");
            return;
        }
    }
    Note("%s: no keyboard connected for the command", id.c_str());
}

// --- the clock

std::set<std::string> RunningPrograms() {
    std::set<std::string> names;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return names;
    PROCESSENTRY32W entry = {sizeof(entry)};
    for (BOOL ok = Process32FirstW(snap, &entry); ok; ok = Process32NextW(snap, &entry)) {
        names.insert(Utf8(Lower(entry.szExeFile)));
    }
    CloseHandle(snap);
    return names;
}

fs::path g_tide_dir;

// Four times a second, after every report and every change: conflicts, hellos, renewals. The
// running programs are read every tick, so before every hello too (bada-tide §7).
void Tick() {
    // The keyboard of the open pairing window is gone.
    if (g_ui.window && !g_ui.done && !FindDevice(g_ui.serial)) EndUi(L"The keyboard was disconnected.");
    if (g_devices.empty()) return;
    const Host host = CurrentHost();
    const std::set<std::string> running = RunningPrograms();
    const std::uint64_t now = GetTickCount64();
    for (auto& d : g_devices) {
        Link& link = *d->link;
        // The conflicts of every translator of the link: they are the same keyboard's.
        if (std::optional<std::vector<std::uint8_t>> r = link.Tick(now, link.Conflicting(running), host)) {
            if (!Send(*d, *r)) link.SendFailed();
        }
        const std::string note = link.TakeNote();
        if (!note.empty()) Note("%s: %s", link.translator().id.c_str(), note.c_str());
        AfterLink(*d);
    }
    TellForgets();
    PublishStatus();
}

void Received(const Report& r) {
    for (auto& d : g_devices) {
        if (d->serial != r.serial) continue;
        const std::optional<Link::Key> key = d->link->Received(GetTickCount64(), r.bytes);
        const std::string note = d->link->TakeNote();
        if (!note.empty()) Note("%s: %s", d->link->translator().id.c_str(), note.c_str());
        if (key) Deliver(*d, *key);
        Tick();  // a hello answered: the state goes now
        return;
    }
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == g_host_message && message) {
        const DWORD thread = static_cast<DWORD>(wparam);
        const Host host = ipc::UnpackHost(static_cast<std::uint32_t>(lparam));
        const auto it = g_hosts.find(thread);
        if (it == g_hosts.end() || !(it->second == host)) {
            g_hosts[thread] = host;
            Tick();  // renew at once with the new state (bada-tide §5)
        }
        return 0;
    }
    if (message == g_state_message && message) {
        Tick();  // focus, mode or the lock changed somewhere
        return 0;
    }
    switch (message) {
        case WM_COPYDATA: {
            // A command from a text service's input menu. It runs after this returns, so the
            // sender doesn't wait for the window.
            const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
            const std::optional<ipc::Command> command = data ? ipc::UnpackCommand(data->dwData) : std::nullopt;
            if (!command || !data->lpData || data->cbData == 0 || data->cbData > 128) return FALSE;
            g_commands.push_back({*command, std::string(static_cast<const char*>(data->lpData), data->cbData)});
            PostMessageW(window, WM_TIDE_COMMAND, 0, 0);
            return TRUE;
        }
        case WM_TIDE_COMMAND:
            while (!g_commands.empty()) {
                const auto [command, id] = g_commands.front();
                g_commands.pop_front();
                RunCommand(command, id);
            }
            Tick();  // the first request goes now
            return 0;
        case WM_TIMER: {
            Tick();
            static ULONGLONG checked = 0;
            const ULONGLONG now = GetTickCount64();
            if (now - checked >= 2000) {
                checked = now;
                // The folder decides: no translator, no helper. A changed one starts over.
                if (!HasTranslators(g_tide_dir)) {
                    Note("no translator in %s: stopping", Utf8(g_tide_dir.wstring()).c_str());
                    DestroyWindow(window);
                } else if (LoadTranslators(g_tide_dir)) {
                    Note("the translators changed: opening the keyboards again");
                    CloseAll();
                    Scan();
                }
                // Threads that are gone no longer hold a host.
                for (auto it = g_hosts.begin(); it != g_hosts.end();) {
                    it = ThreadWindow(it->first) ? std::next(it) : g_hosts.erase(it);
                }
            }
            return 0;
        }
        case WM_TIDE_REPORT: {
            std::unique_ptr<Report> r(reinterpret_cast<Report*>(lparam));
            Received(*r);
            return 0;
        }
        case WM_TIDE_GONE:
            Scan();
            return 0;
        case WM_DEVICECHANGE:
            if (wparam == DBT_DEVICEARRIVAL || wparam == DBT_DEVICEREMOVECOMPLETE) Scan();
            return TRUE;
        case WM_ENDSESSION:
            if (wparam) CloseAll();
            return 0;
        case WM_DESTROY:
            CloseAll();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"--verbose") g_verbose = true;
    }
    LocalFree(argv);
    if (g_verbose && AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* f = nullptr;
        freopen_s(&f, "CONOUT$", "w", stderr);
    }

    // One helper per logon session.
    const HANDLE single = CreateMutexW(nullptr, TRUE, ipc::kMutex);
    if (!single || GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    const fs::path settings = SettingsDir();
    g_tide_dir = settings / L"tide";
    FindLog(settings);
    if (!HasTranslators(g_tide_dir)) {
        Note("no translator in %s", Utf8(g_tide_dir.wstring()).c_str());
        return 0;
    }
    LoadTranslators(g_tide_dir);

    g_host_message = RegisterWindowMessageW(ipc::kHostMessage);
    g_key_message = RegisterWindowMessageW(ipc::kKeyMessage);
    g_ask_message = RegisterWindowMessageW(ipc::kAskMessage);
    g_status_message = RegisterWindowMessageW(ipc::kStatusMessage);
    g_state_message = RegisterWindowMessageW(kStateMessage);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.lpszClassName = ipc::kHelperClass;
    if (!RegisterClassW(&wc)) return 1;
    // A top-level window that is never shown: the state message is posted to every top-level window.
    g_window = CreateWindowExW(WS_EX_TOOLWINDOW, ipc::kHelperClass, L"bada-tide", WS_POPUP, 0, 0, 0, 0, nullptr,
                               nullptr, instance, nullptr);
    if (!g_window) return 1;
    // Text services in elevated programs may tell it their state.
    ChangeWindowMessageFilterEx(g_window, g_host_message, MSGFLT_ALLOW, nullptr);

    DEV_BROADCAST_DEVICEINTERFACE_W filter = {};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    HidD_GetHidGuid(&filter.dbcc_classguid);
    const HDEVNOTIFY notify = RegisterDeviceNotificationW(g_window, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);

    Note("started; translators: %zu, settings in %s", g_translators.size(), Utf8(settings.wstring()).c_str());
    Scan();
    PublishStatus();
    SetTimer(g_window, kTimer, kTickMs, nullptr);
    // Every text service says what it wants: the ones running from before this helper started too.
    for (HWND w = nullptr; (w = FindWindowExW(HWND_MESSAGE, w, ipc::kThreadClass, nullptr)) != nullptr;) {
        PostMessageW(w, g_ask_message, 0, 0);
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        // The pairing window takes Tab, Enter and Esc as a dialog does.
        if (g_ui.window && IsDialogMessageW(g_ui.window, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (notify) UnregisterDeviceNotification(notify);
    // An empty status: no keyboard is linked now.
    if (g_status_view) ipc::WriteStatus(g_status_view, "");
    Note("stopped");
    return 0;
}
