#include "tide_keys.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>

#include "tide_crypto.h"

namespace fs = std::filesystem;

namespace bada::tide {
namespace {

constexpr size_t kFileSize = 33;  // the slot, then K

fs::path FileOf(const fs::path& dir, const std::string& translator) { return dir / (translator + ".key"); }

// Makes `dir` and the folders above it that are missing, each the user's only.
bool MakeDir(const fs::path& dir, std::string* error) {
    fs::path at;
    for (const fs::path& part : dir) {
        at /= part;
        if (mkdir(at.c_str(), 0700) != 0 && errno != EEXIST) {
            if (error) *error = at.string() + ": " + std::strerror(errno);
            return false;
        }
    }
    // A folder that was there with looser permissions is made the user's only.
    if (chmod(dir.c_str(), 0700) != 0) {
        if (error) *error = dir.string() + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

}  // namespace

fs::path KeysDir() {
    const char* state = std::getenv("XDG_STATE_HOME");
    if (state && *state == '/') return fs::path(state) / "bada" / "tide-keys";
    const char* home = std::getenv("HOME");
    return fs::path(home && *home ? home : "/") / ".local" / "state" / "bada" / "tide-keys";
}

std::optional<PairKey> LoadKey(const fs::path& dir, const std::string& translator) {
    const int fd = open(FileOf(dir, translator).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return std::nullopt;
    std::uint8_t buffer[kFileSize + 1];
    size_t got = 0;
    for (;;) {
        const ssize_t n = read(fd, buffer + got, sizeof(buffer) - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<size_t>(n);
        if (got == sizeof(buffer)) break;
    }
    close(fd);
    std::optional<PairKey> out;
    if (got == kFileSize) {
        PairKey key;
        key.slot = buffer[0];
        key.key.assign(buffer + 1, buffer + kFileSize);
        out = std::move(key);
    }
    crypto::Wipe(buffer, sizeof(buffer));
    return out;
}

bool SaveKey(const fs::path& dir, const std::string& translator, const PairKey& key, std::string* error) {
    if (key.key.size() != 32 || key.slot < 0 || key.slot > 255) {
        if (error) *error = "not a pairing key";
        return false;
    }
    if (!MakeDir(dir, error)) return false;
    const fs::path file = FileOf(dir, translator);
    const fs::path temp = dir / ("." + translator + ".key." + std::to_string(getpid()));
    unlink(temp.c_str());
    const int fd = open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        if (error) *error = temp.string() + ": " + std::strerror(errno);
        return false;
    }
    std::uint8_t buffer[kFileSize];
    buffer[0] = static_cast<std::uint8_t>(key.slot);
    std::memcpy(buffer + 1, key.key.data(), 32);
    bool ok = fchmod(fd, 0600) == 0;
    size_t put = 0;
    while (ok && put < kFileSize) {
        const ssize_t n = write(fd, buffer + put, kFileSize - put);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) ok = false;
        else put += static_cast<size_t>(n);
    }
    crypto::Wipe(buffer, sizeof(buffer));
    ok = ok && fsync(fd) == 0;
    const int saved = errno;
    ok = close(fd) == 0 && ok;
    if (ok && rename(temp.c_str(), file.c_str()) == 0) return true;
    if (error) *error = file.string() + ": " + std::strerror(ok ? errno : saved);
    unlink(temp.c_str());
    return false;
}

bool ForgetKey(const fs::path& dir, const std::string& translator, std::string* error) {
    if (unlink(FileOf(dir, translator).c_str()) == 0 || errno == ENOENT) return true;
    if (error) *error = FileOf(dir, translator).string() + ": " + std::strerror(errno);
    return false;
}

}  // namespace bada::tide
