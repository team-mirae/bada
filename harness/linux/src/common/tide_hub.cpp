#include "tide_hub.h"

#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <thread>

#include "json.h"
#include "tide_keys.h"

namespace fs = std::filesystem;

namespace bada {
namespace {

constexpr int kTickMs = 250;      // with a keyboard linked
constexpr int kIdleMs = 2000;     // without: the translators and the devices are looked at
constexpr int kScanMs = 2000;     // devices that came or went
constexpr std::uint64_t kTimerTag = 0;
// The epoll tags of the request socket and its clients; a device's is its serial, from 1.
constexpr std::uint64_t kListenTag = 1ull << 63;
constexpr std::uint64_t kClientTag = 1ull << 62;
constexpr size_t kMaxClients = 8;
constexpr size_t kMaxRequest = 4096;           // one JSON line
constexpr std::uint64_t kRequestWaitMs = 5000;  // a client that says nothing is let go

std::string ReadFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::vector<std::uint8_t> ReadBytes(const fs::path& path) {
    const std::string s = ReadFile(path);
    return std::vector<std::uint8_t>(s.begin(), s.end());
}

// HID_ID=0003:000004FE:00000022 in the HID device's uevent: bus, vendor, product.
bool ReadIds(const fs::path& uevent, int* vendor, int* product) {
    std::istringstream in(ReadFile(uevent));
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("HID_ID=", 0) != 0) continue;
        unsigned bus = 0, v = 0, p = 0;
        if (std::sscanf(line.c_str() + 7, "%x:%x:%x", &bus, &v, &p) != 3) return false;
        *vendor = static_cast<int>(v);
        *product = static_cast<int>(p);
        return true;
    }
    return false;
}

// The release number of the USB device the HID device belongs to (its bcdDevice), if it is one.
std::optional<int> ReadVersion(const fs::path& hid_device) {
    std::error_code ec;
    fs::path p = fs::canonical(hid_device, ec);
    if (ec) return std::nullopt;
    for (int up = 0; up < 4 && !p.empty() && p != p.root_path(); ++up, p = p.parent_path()) {
        const fs::path file = p / "bcdDevice";
        if (fs::exists(file, ec)) {
            const std::string text = ReadFile(file);
            try {
                return std::stoi(text, nullptr, 16);
            } catch (...) {
                return std::nullopt;
            }
        }
    }
    return std::nullopt;
}

// The USB device's product name ("HHKB-Hybrid"), from the `product` file of the USB device the HID
// device belongs to; empty if there is none.
std::string ReadProduct(const fs::path& hid_device) {
    std::error_code ec;
    fs::path p = fs::canonical(hid_device, ec);
    if (ec) return "";
    for (int up = 0; up < 4 && !p.empty() && p != p.root_path(); ++up, p = p.parent_path()) {
        const fs::path file = p / "product";
        if (!fs::exists(file, ec)) continue;
        std::string text = ReadFile(file);
        while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.pop_back();
        return text;
    }
    return "";
}

// The platform's secure source (§3): getrandom(2), which blocks only until the kernel's pool is
// ready at boot.
bool SystemRandom(std::uint8_t* out, size_t size) {
    size_t got = 0;
    while (got < size) {
        const ssize_t n = getrandom(out + got, size - got, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

std::string Trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\0' || s.back() == ' ')) s.pop_back();
    return s;
}

}  // namespace

struct TideHub::Device {
    std::uint64_t serial = 0;
    std::string node;  // hidraw2
    std::string product;  // the USB product name, for the menu; may be empty
    fs::path path;     // /dev/hidraw2
    int fd = -1;
    size_t report_size = 0;
    std::unique_ptr<tide::Link> link;

    // The sender: one report waits at most; a newer one takes its place.
    std::thread sender;
    std::mutex mutex;
    std::condition_variable wake;
    std::optional<std::vector<std::uint8_t>> pending;
    bool stop = false;
    std::atomic<bool> failed{false};
    bool gone = false;
};

// One connection of the command line (§3): one request, then the pairing's messages until `done`.
struct TideHub::Client {
    std::uint64_t serial = 0;
    int fd = -1;
    std::string buffer;
    std::string translator;  // the keyboard whose messages it hears, once it asked
    std::string what;        // what it asked: pair, erase, forget or cancel
    bool asked = false;
    bool closed = false;
    std::uint64_t since = 0;
};

fs::path TideHub::RequestsPath() {
    if (const char* run = std::getenv("XDG_RUNTIME_DIR"); run && *run == '/') {
        return fs::path(run) / "bada" / "tide.sock";
    }
    return fs::path("/tmp") / ("bada-" + std::to_string(::getuid())) / "tide.sock";
}

TideHub::TideHub(Options options) : options_(std::move(options)) {
    if (options_.sys_dir.empty()) options_.sys_dir = "/sys/class/hidraw";
    if (options_.dev_dir.empty()) options_.dev_dir = "/dev";
    if (options_.proc_dir.empty()) options_.proc_dir = "/proc";
    keys_dir_ = options_.keys_dir.empty() ? tide::KeysDir() : options_.keys_dir;
    if (!options_.random) options_.random = SystemRandom;
    epoll_ = epoll_create1(EPOLL_CLOEXEC);
    timer_ = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (epoll_ >= 0 && timer_ >= 0) {
        epoll_event e = {};
        e.events = EPOLLIN;
        e.data.u64 = kTimerTag;
        epoll_ctl(epoll_, EPOLL_CTL_ADD, timer_, &e);
    }
    LoadTranslators();
    Scan();
    ArmTimer();
    PublishStatus();
    if (!options_.requests.empty()) Listen();
}

TideHub::~TideHub() {
    DropClients(true);
    if (listen_ >= 0) {
        close(listen_);
        unlink(options_.requests.c_str());
    }
    CloseAll();
    if (timer_ >= 0) close(timer_);
    if (epoll_ >= 0) close(epoll_);
}

void TideHub::Log(const std::string& line) const {
    if (options_.log) options_.log("tide: " + line);
}

std::uint64_t TideHub::Now() const {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// Reads tide/*.json again. True when the files changed.
bool TideHub::LoadTranslators() {
    const fs::path dir = options_.settings_dir / "tide";
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.path().extension() == ".json") files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());
    std::string key;
    for (const fs::path& p : files) key += p.filename().string() + "\n" + ReadFile(p) + "\n\x1f";
    if (key == loaded_key_) return false;
    loaded_key_ = key;
    std::vector<tide::Translator> found;
    std::vector<Problem> problems;
    for (const fs::path& path : files) {
        const std::string file = "tide/" + path.filename().string();
        std::string why;
        bool denied = false;
        std::optional<tide::Translator> t = tide::Translator::Parse(ReadFile(path), &why, &denied);
        if (!t) {
            if (denied) {
                problems.push_back({file, why + ".send", "denied",
                                    "the " + why + " template begins like a request bada-tide never sends (§10)"});
            } else {
                problems.push_back({file, "", "bad-value", why});
            }
            Log(file + ": not used (" + why + ")");
            continue;
        }
        if (std::any_of(found.begin(), found.end(), [&](const tide::Translator& o) { return o.id == t->id; })) {
            problems.push_back({file, "id", "duplicate-translator", "another translator has the id " + t->id});
            continue;
        }
        Log(file + ": " + t->name);
        found.push_back(std::move(*t));
    }
    translators_ = std::move(found);
    problems_ = std::move(problems);
    // A translator turned off takes its pending forget with it: the key stays (§3, §11).
    for (auto it = forgetting_.begin(); it != forgetting_.end();) {
        it = Pairable(it->first) ? std::next(it) : forgetting_.erase(it);
    }
    return true;
}

void TideHub::Reload() {
    if (!LoadTranslators()) return;
    Log("the translators changed: opening the keyboards again");
    CloseAll();
    unopened_.clear();
    Scan();
    ArmTimer();
    PublishStatus();
}

// Finds the keyboards that match a translator and opens the new ones; forgets the ones gone.
void TideHub::Scan() {
    last_scan_ = Now();
    // The keys, read again: a key forgotten or stored by another program counts at once.
    stored_.clear();
    for (const tide::Translator& t : translators_) {
        if (t.major == 2 && tide::LoadKey(keys_dir_, t.id)) stored_.insert(t.id);
    }
    for (auto& d : devices_) LoadKeys(*d->link);
    // A pending forget whose key another program removed has nothing left to do.
    for (auto it = forgetting_.begin(); it != forgetting_.end();) {
        if (stored_.count(it->first)) {
            ++it;
            continue;
        }
        const std::string id = it->first;
        it = forgetting_.erase(it);
        SayForgetEnd(id, "bada no longer has a key for " + KeyboardName(id) + " (it was removed): nothing to forget.", true,
                     false);
    }
    std::set<std::string> present;
    std::error_code ec;
    if (!translators_.empty()) {
        for (const auto& entry : fs::directory_iterator(options_.sys_dir, ec)) {
            const std::string node = entry.path().filename().string();
            if (node.rfind("hidraw", 0) == 0) present.insert(node);
        }
    }
    // Gone: a keyboard that comes back is a new one (bada-tide §5).
    for (auto it = devices_.begin(); it != devices_.end();) {
        Device& d = **it;
        if (d.gone || !present.count(d.node)) {
            Log(d.link->translator().id + ": keyboard gone (" + d.node + ")");
            Close(d);
            it = devices_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = unopened_.begin(); it != unopened_.end();) {
        it = present.count(*it) ? std::next(it) : unopened_.erase(it);
    }
    static std::uint64_t serial = 0;
    for (const std::string& node : present) {
        if (std::any_of(devices_.begin(), devices_.end(), [&](const auto& d) { return d->node == node; })) continue;
        const fs::path hid = options_.sys_dir / node / "device";
        tide::HidDevice device;
        if (!ReadIds(hid / "uevent", &device.vendor_id, &device.product_id)) continue;
        const std::optional<tide::HidInfo> info = tide::ParseDescriptor(ReadBytes(hid / "report_descriptor"));
        if (!info) continue;
        device.info = *info;
        device.version = ReadVersion(hid);
        // Every translator that matches the interface: one link tries them in turn (§5).
        std::vector<tide::Translator> group;
        for (const tide::Translator& t : translators_) {
            if (tide::Matches(t.match, device)) group.push_back(t);
        }
        if (!group.empty()) {
            const tide::Translator& t = group.front();
            const fs::path path = options_.dev_dir / node;
            // Non-exclusively, as hidraw always is: other programs reach the keyboard too.
            const int fd = open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
            if (fd < 0) {
                const int error = errno;
                if (unopened_.insert(node).second) {
                    Log(t.id + ": " + path.string() + " can't be opened: " + std::strerror(error));
                }
                continue;
            }
            auto d = std::make_unique<Device>();
            d->serial = ++serial;
            d->node = node;
            d->product = ReadProduct(hid);
            d->path = path;
            d->fd = fd;
            d->report_size = static_cast<size_t>(t.match.report_size);
            d->link = std::make_unique<tide::Link>(std::move(group), options_.random);
            LoadKeys(*d->link);
            // A forget that waited for the keyboard goes on with it (§3).
            for (const tide::Translator& g : d->link->group()) {
                if (forgetting_.count(g.id)) d->link->Forget(Now(), g.id);
            }
            Device* raw = d.get();
            d->sender = std::thread([raw] {
                std::vector<std::uint8_t> out;
                for (;;) {
                    {
                        std::unique_lock<std::mutex> lock(raw->mutex);
                        raw->wake.wait(lock, [raw] { return raw->stop || raw->pending; });
                        if (raw->stop) return;
                        out = std::move(*raw->pending);
                        raw->pending.reset();
                    }
                    // The report id first: 0, the device has none (Matches).
                    std::vector<std::uint8_t> buffer(raw->report_size + 1, 0);
                    std::copy_n(out.begin(), std::min(out.size(), raw->report_size), buffer.begin() + 1);
                    if (write(raw->fd, buffer.data(), buffer.size()) != static_cast<ssize_t>(buffer.size())) {
                        raw->failed = true;
                    }
                }
            });
            epoll_event e = {};
            e.events = EPOLLIN;
            e.data.u64 = d->serial;
            epoll_ctl(epoll_, EPOLL_CTL_ADD, fd, &e);
            unopened_.erase(node);
            std::string ids;
            for (const tide::Translator& g : d->link->group()) ids += (ids.empty() ? "" : ", ") + g.id;
            Log(ids + ": keyboard found (" + path.string() + ")");
            devices_.push_back(std::move(d));
        }
    }
}

// Gives a link the keys bada has for its major-2 translators.
void TideHub::LoadKeys(tide::Link& link) {
    for (const tide::Translator& t : link.group()) {
        if (t.major == 2) link.SetKey(t.id, tide::LoadKey(keys_dir_, t.id));
    }
}

void TideHub::Close(Device& d) {
    {
        std::lock_guard<std::mutex> lock(d.mutex);
        d.stop = true;
    }
    d.wake.notify_all();
    if (d.sender.joinable()) d.sender.join();
    if (d.fd >= 0) {
        epoll_ctl(epoll_, EPOLL_CTL_DEL, d.fd, nullptr);
        close(d.fd);
    }
    d.fd = -1;
}

void TideHub::CloseAll() {
    for (auto& d : devices_) Close(*d);
    devices_.clear();
}

void TideHub::Send(Device& d, std::vector<std::uint8_t> report) {
    {
        std::lock_guard<std::mutex> lock(d.mutex);
        d.pending = std::move(report);
    }
    d.wake.notify_one();
}

void TideHub::ArmTimer() {
    if (timer_ < 0) return;
    const bool fast = !devices_.empty();
    const int ms = fast ? kTickMs : kIdleMs;
    itimerspec spec = {};
    spec.it_interval.tv_sec = ms / 1000;
    spec.it_interval.tv_nsec = static_cast<long>(ms % 1000) * 1000000L;
    spec.it_value = spec.it_interval;
    timerfd_settime(timer_, 0, &spec, nullptr);
    fast_ = fast;
}

std::set<std::string> TideHub::RunningPrograms() const {
    std::set<std::string> names;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(options_.proc_dir, ec)) {
        const std::string pid = entry.path().filename().string();
        if (pid.empty() || !std::all_of(pid.begin(), pid.end(), [](char c) { return c >= '0' && c <= '9'; })) continue;
        // The kernel's name (15 bytes at most), the first argument's file name, and the
        // executable's, so that a conflict names the program as its users know it.
        const std::string comm = Trim(ReadFile(entry.path() / "comm"));
        if (!comm.empty()) names.insert(comm);
        const std::string cmdline = ReadFile(entry.path() / "cmdline");
        const std::string argv0 = cmdline.substr(0, cmdline.find('\0'));
        if (!argv0.empty()) names.insert(fs::path(argv0).filename().string());
        const fs::path exe = fs::read_symlink(entry.path() / "exe", ec);
        if (!ec && !exe.empty()) names.insert(exe.filename().string());
    }
    return names;
}

// Four times a second while a keyboard is linked, after every report and every change: conflicts,
// hellos, renewals. The running programs are read every tick, so before every hello too (§7).
void TideHub::Tick() {
    const std::uint64_t now = Now();
    // Closed here, dropped by Dispatch: Tick also runs inside a client's request (Forget,
    // CancelForget), which must not free that client.
    for (auto& c : clients_) {
        if (!c->asked && now - c->since >= kRequestWaitMs) c->closed = true;
    }
    if (now - last_scan_ >= kScanMs) {
        const size_t before = devices_.size();
        Scan();
        if ((devices_.size() > 0) != fast_ || devices_.size() != before) ArmTimer();
    }
    if (devices_.empty()) {
        PublishStatus();
        return;
    }
    const bool conflicts = std::any_of(translators_.begin(), translators_.end(), [](const tide::Translator& t) {
        return std::any_of(t.conflicts.begin(), t.conflicts.end(), [](const auto& c) { return !c.processes.empty(); });
    });
    const std::set<std::string> running = conflicts ? RunningPrograms() : std::set<std::string>{};
    for (auto& d : devices_) {
        tide::Link& link = *d->link;
        if (d->failed.exchange(false)) {
            Log(link.translator().id + ": send failed");
            link.SendFailed();
        }
        // The conflicts of every translator of the keyboard, not only the one in use.
        const tide::Translator::Conflict* conflict = nullptr;
        for (const tide::Translator& t : link.group()) {
            if (!conflict) conflict = t.Running(running);
        }
        if (std::optional<std::vector<std::uint8_t>> r = link.Tick(now, conflict, host_)) Send(*d, std::move(*r));
        const std::string note = link.TakeNote();
        if (!note.empty()) Log(link.translator().id + ": " + note);
        if (const auto result = link.TakePairResult()) Finished(*d, *result);
        if (const auto forgotten = link.TakeForgotten()) Forgotten(*forgotten);
    }
    TellForgets();
    PublishStatus();
}

void TideHub::ReadFrom(Device& d) {
    std::vector<std::uint8_t> buffer(std::max<size_t>(d.report_size, 64) + 1);
    for (;;) {
        const ssize_t n = read(d.fd, buffer.data(), buffer.size());
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR) return;
            d.gone = true;  // unplugged: ENODEV or EIO
            return;
        }
        if (n == 0) return;
        const std::vector<std::uint8_t> report(buffer.begin(), buffer.begin() + n);
        const std::optional<tide::Link::Key> key = d.link->Received(Now(), report);
        const std::string note = d.link->TakeNote();
        if (!note.empty()) Log(d.link->translator().id + ": " + note);
        if (const auto result = d.link->TakePairResult()) Finished(d, *result);
        if (const auto forgotten = d.link->TakeForgotten()) Forgotten(*forgotten);
        if (key && options_.key) options_.key(*key);
    }
}

void TideHub::Dispatch() {
    epoll_event events[8];
    const int n = epoll_wait(epoll_, events, 8, 0);
    for (int i = 0; i < n; ++i) {
        if (events[i].data.u64 == kTimerTag) {
            std::uint64_t expirations = 0;
            if (read(timer_, &expirations, sizeof(expirations)) < 0) {
                // nothing: the timer fires again
            }
            continue;
        }
        if (events[i].data.u64 == kListenTag) {
            Accept();
            continue;
        }
        if (events[i].data.u64 & kClientTag) {
            for (auto& c : clients_) {
                if (c->serial == events[i].data.u64 && !c->closed) ReadFrom(*c);
            }
            continue;
        }
        for (auto& d : devices_) {
            if (d->serial != events[i].data.u64) continue;
            if (events[i].events & (EPOLLERR | EPOLLHUP)) d->gone = true;
            else ReadFrom(*d);
        }
    }
    if (std::any_of(devices_.begin(), devices_.end(), [](const auto& d) { return d->gone; })) {
        Scan();
        ArmTimer();
    }
    DropClients(false);
    Tick();  // a hello answered: the state goes now
}

void TideHub::SetHost(const tide::Host& host) {
    if (host == host_) return;
    host_ = host;
    if (!devices_.empty()) Tick();  // renew at once with the new state (§5)
}

void TideHub::PublishStatus() {
    json::Value links = json::Array();
    for (const auto& d : devices_) links.Push(d->link->Published());
    json::Value problems = json::Array();
    for (const Problem& p : problems_) {
        json::Value item = json::Object();
        item.Set("file", json::Str(p.file)).Set("path", json::Str(p.path)).Set("code", json::Str(p.code));
        item.Set("message", json::Str(p.message)).Set("level", json::Str("error"));
        problems.Push(std::move(item));
    }
    // A keyboard that matched and couldn't be opened: hidraw needs the udev rule (the README).
    for (const std::string& node : unopened_) {
        json::Value item = json::Object();
        item.Set("file", json::Str("")).Set("path", json::Str("")).Set("code", json::Str("tide-no-access"));
        item.Set("message", json::Str((options_.dev_dir / node).string() +
                                      " matches a translator and can't be opened: install bada's udev rule"));
        item.Set("level", json::Str("warning"));
        problems.Push(std::move(item));
    }
    json::Value status = json::Object();
    status.Set("links", std::move(links)).Set("problems", std::move(problems));
    std::string text = json::Write(status);
    std::vector<Keyboard> keyboards = Keyboards();
    if (text == status_ && keyboards == keyboards_) return;
    status_ = std::move(text);
    keyboards_ = std::move(keyboards);
    if (options_.changed) options_.changed();
}

// --- pairing (§3)

void TideHub::Say(const std::string& translator, const std::string& message, bool done, bool ok) {
    Log(message);
    if (options_.pairing) options_.pairing(message, done);
    for (auto& c : clients_) {
        if (c->asked && !c->closed && c->translator == translator) Tell(*c, message, done, ok);
    }
}

const tide::Translator* TideHub::Pairable(const std::string& translator) const {
    for (const tide::Translator& t : translators_) {
        if (t.id == translator && t.major == 2) return &t;
    }
    return nullptr;
}

// What the menu and the messages call a keyboard: its USB product name, short enough for a menu
// item (the translator's name says much more), or else the translator's id.
std::string TideHub::KeyboardName(const std::string& translator) const {
    for (const auto& d : devices_) {
        const tide::Translator* p = d->link->Pairable();
        if (p && p->id == translator && !d->product.empty()) return d->product;
    }
    return translator;
}

std::vector<TideHub::Keyboard> TideHub::Keyboards() const {
    std::vector<Keyboard> out;
    for (const tide::Translator& t : translators_) {
        if (t.major != 2) continue;
        Keyboard k;
        k.translator = t.id;
        k.name = KeyboardName(t.id);
        k.paired = stored_.count(t.id) > 0;
        for (const auto& d : devices_) {
            const tide::Translator* p = d->link->Pairable();
            if (!p || p->id != t.id) continue;
            k.connected = true;
            k.busy = k.busy || d->link->pairing();
        }
        k.forgetting = forgetting_.count(t.id) > 0;
        out.push_back(std::move(k));
    }
    return out;
}

void TideHub::Pair(const std::string& translator) { StartPair(translator, false); }
void TideHub::UnpairAll(const std::string& translator) { StartPair(translator, true); }

void TideHub::StartPair(const std::string& translator, bool erase) {
    const tide::Translator* t = Pairable(translator);
    if (!t) {
        Say(translator, "No keyboard " + translator + ": its translator isn't in the settings folder.", true);
        return;
    }
    const std::string name = KeyboardName(translator);
    Device* device = nullptr;
    for (auto& d : devices_) {
        const tide::Translator* p = d->link->Pairable();
        if (p && p->id == translator) device = d.get();
    }
    if (!device) {
        Say(translator, name + " isn't connected.", true);
        return;
    }
    if (!erase && forgetting_.count(translator)) {
        // Told to the menu's user only: the command lines that follow the forget hear its end.
        const std::string message = name + " is being forgotten: cancel the forget first, then pair.";
        Log(message);
        if (options_.pairing) options_.pairing(message, true);
        return;
    }
    if (device->link->pairing()) {
        Say(translator, name + ": a pairing runs already. " + std::string(erase ? "Erase" : "Pair") + " again once it ended.", true);
        return;
    }
    if (device->link->phase() == tide::Link::Phase::kConflict) {
        Say(translator, name + " can't be paired now: a program that uses the same channel is running.", true);
        return;
    }
    // What to do first, before anything is sent (§3.2).
    std::string prompt = "Hold A S D F (and nothing else) on the keyboard for 2 seconds.";
    if (!t->security.pairing.empty()) prompt += " (" + name + ": " + t->security.pairing + ".)";
    prompt = (erase ? "Erasing every pairing on " : "Pairing with ") + name + ". " + prompt;
    if (!device->link->StartPair(Now(), erase)) {
        Say(translator, name + " can't be paired now (no secure randomness).", true);
        return;
    }
    Say(translator, prompt, false);
    Tick();
}

void TideHub::Finished(Device& d, const tide::Link::PairResult& r) {
    using Outcome = tide::Link::PairResult::Outcome;
    const std::string name = KeyboardName(r.translator);
    std::string error;
    if (r.outcome == Outcome::kOk && !r.erase) {
        if (tide::SaveKey(keys_dir_, r.translator, r.key, &error)) {
            stored_.insert(r.translator);
            Say(r.translator, "Paired with " + name + ", in slot " + std::to_string(r.key.slot) + ".", true, true);
        } else {
            Say(r.translator, "Paired with " + name + " in slot " + std::to_string(r.key.slot) +
                    ", but bada couldn't keep the key (" + error + "): pair it again.",
                true);
        }
    } else if (r.outcome == Outcome::kOk) {
        // Every key on the keyboard is gone: bada's too (§3).
        tide::ForgetKey(keys_dir_, r.translator, &error);
        stored_.erase(r.translator);
        Say(r.translator, "Every pairing on " + name + " is erased. Pair it again to use it.", true, true);
    } else {
        const std::string what = r.erase ? "Nothing on " + name + " was erased" : name + " wasn't paired";
        switch (r.outcome) {
            case Outcome::kTimeout: Say(r.translator, what + ": it wasn't confirmed on the keyboard within 60 s.", true); break;
            case Outcome::kFull:
                Say(r.translator, what + ": every slot on the keyboard is used. Erase All Pairings frees them.", true);
                break;
            case Outcome::kBlocked:
                Say(r.translator, what + ": the keyboard refuses tide now (another program used its channel, or tide is off "
                           "in its current mode).",
                    true);
                break;
            case Outcome::kConflict: Say(r.translator, what + ": " + r.conflict + " started, which uses the same channel.", true); break;
            default: Say(r.translator, what + ": the keyboard answered " + r.status + ".", true); break;
        }
    }
    // Another keyboard of the same model shares the key (§3).
    for (auto& other : devices_) {
        if (other.get() != &d) LoadKeys(*other->link);
    }
    PublishStatus();
}

// §3: the key stays until the keyboard freed its slot (or can't free one); until then the forget is
// pending, and the user is told why it waits.
void TideHub::Forget(const std::string& translator) {
    const std::string name = KeyboardName(translator);
    const tide::Translator* t = Pairable(translator);
    if (!t || !stored_.count(translator)) {
        Say(translator, "bada has no key for " + name + ": nothing to forget.", true, true);
        return;
    }
    if (forgetting_.count(translator)) return;  // pending already: it goes on
    if (!t->unpair_send) {
        // Freeing one slot is impossible with this translator: the key goes now.
        std::string error;
        if (!tide::ForgetKey(keys_dir_, translator, &error)) {
            Say(translator, "bada couldn't forget its key for " + name + ": " + error, true);
            return;
        }
        stored_.erase(translator);
        for (auto& d : devices_) d->link->SetKey(translator, std::nullopt);
        Say(translator, "bada forgot its key for " + name + ". The keyboard keeps its slot until Erase All Pairings.", true,
            true);
        PublishStatus();
        return;
    }
    forgetting_[translator] = "";
    Say(translator, "Freeing bada's slot on " + name + "\xE2\x80\xA6", false);
    const std::uint64_t now = Now();
    for (auto& d : devices_) d->link->Forget(now, translator);
    Tick();
}

void TideHub::CancelForget(const std::string& translator) {
    if (!forgetting_.erase(translator)) return;
    for (auto& d : devices_) {
        if (d->link->forgetting() && d->link->forgetting_translator() == translator) d->link->CancelForget();
    }
    SayForgetEnd(translator,
                 "Forgetting " + KeyboardName(translator) + " is cancelled: bada keeps its key, and the keyboard stays paired.",
                 false, true);
    Tick();
}

// A link ended a forget: the key's file goes, and every other link drops the key.
void TideHub::Forgotten(const tide::Link::Forgotten& f) {
    using How = tide::Link::Forgotten::How;
    const std::string name = KeyboardName(f.translator);
    std::string error;
    tide::ForgetKey(keys_dir_, f.translator, &error);
    stored_.erase(f.translator);
    for (auto& d : devices_) d->link->SetKey(f.translator, std::nullopt);
    const bool pending = forgetting_.erase(f.translator) > 0;
    std::string message = "bada forgot its key for " + name;
    switch (f.how) {
        case How::kFreed: message += ", and the keyboard freed its slot."; break;
        case How::kNotHeld: message += ". The keyboard no longer had it: there was no slot to free."; break;
        case How::kImpossible: message += ". The keyboard can't free one slot: it keeps it until Erase All Pairings."; break;
    }
    if (!error.empty()) message += " (Its file couldn't be deleted: " + error + ".)";
    if (pending) SayForgetEnd(f.translator, message, true, false);
    else Log(message);
    PublishStatus();
}

// Why each pending forget waits: told once for each reason (§3).
void TideHub::TellForgets() {
    using Kind = tide::Link::ForgetWait::Kind;
    for (auto& [id, told] : forgetting_) {
        const std::string name = KeyboardName(id);
        bool linked = false;
        std::optional<tide::Link::ForgetWait> wait;
        for (const auto& d : devices_) {
            if (!d->link->forgetting() || d->link->forgetting_translator() != id) continue;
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
        Say(id,
            "Forget is waiting: " + why +
                " Until then bada keeps the key and doesn't use it. If bada stops first, the keyboard stays paired.",
            false);
    }
}

void TideHub::SayForgetEnd(const std::string& translator, const std::string& message, bool forget_ok, bool cancel_ok) {
    Log(message);
    if (options_.pairing) options_.pairing(message, true);
    for (auto& c : clients_) {
        if (!c->asked || c->closed || c->translator != translator) continue;
        Tell(*c, message, true, c->what == "cancel" ? cancel_ok : c->what == "forget" ? forget_ok : true);
    }
}


// --- the command line's requests (§3)

// The socket, in a folder only the user can open. Another harness that listens already keeps it:
// one answers, not two.
void TideHub::Listen() {
    const fs::path& path = options_.requests;
    sockaddr_un address = {};
    address.sun_family = AF_UNIX;
    if (path.native().size() >= sizeof(address.sun_path)) {
        Log(path.string() + ": too long for a socket; no requests");
        return;
    }
    std::copy(path.native().begin(), path.native().end(), address.sun_path);
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    ::chmod(path.parent_path().c_str(), 0700);
    const int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (probe >= 0) {
        const bool taken = connect(probe, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
        close(probe);
        if (taken) {
            Log(path.string() + ": another harness takes the requests");
            return;
        }
    }
    unlink(path.c_str());  // left by a harness that ended
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    if (bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
        ::chmod(path.c_str(), 0600) != 0 || listen(fd, 4) != 0) {
        Log(path.string() + ": no requests (" + std::strerror(errno) + ")");
        close(fd);
        return;
    }
    epoll_event e = {};
    e.events = EPOLLIN;
    e.data.u64 = kListenTag;
    epoll_ctl(epoll_, EPOLL_CTL_ADD, fd, &e);
    listen_ = fd;
}

void TideHub::Accept() {
    static std::uint64_t serial = 0;
    for (;;) {
        const int fd = accept4(listen_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) return;
        // Only the user's own programs (the folder says so too, except under /tmp).
        ucred peer = {};
        socklen_t size = sizeof(peer);
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || peer.uid != ::getuid() ||
            clients_.size() >= kMaxClients) {
            close(fd);
            continue;
        }
        auto c = std::make_unique<Client>();
        c->serial = kClientTag | ++serial;
        c->fd = fd;
        c->since = Now();
        epoll_event e = {};
        e.events = EPOLLIN;
        e.data.u64 = c->serial;
        epoll_ctl(epoll_, EPOLL_CTL_ADD, fd, &e);
        clients_.push_back(std::move(c));
    }
}

void TideHub::ReadFrom(Client& c) {
    char buffer[512];
    for (;;) {
        const ssize_t n = read(c.fd, buffer, sizeof(buffer));
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
        if (n <= 0) {
            // Gone. A pairing it started goes on: the keyboard may already be asking.
            c.closed = true;
            return;
        }
        if (c.asked) continue;  // one request per connection
        c.buffer.append(buffer, static_cast<size_t>(n));
        const size_t newline = c.buffer.find('\n');
        if (newline != std::string::npos) {
            Request(c, c.buffer.substr(0, newline));
        } else if (c.buffer.size() > kMaxRequest) {
            Tell(c, "The request is too long.", true, false);
        }
        if (c.closed) return;
    }
}

void TideHub::Request(Client& c, const std::string& line) {
    c.asked = true;
    const std::optional<json::Value> request = json::Parse(line);
    const std::string what = request && request->IsObject() ? request->GetString("do") : "";
    if (what != "pair" && what != "erase" && what != "forget" && what != "cancel") {
        Tell(c,
             "bada can't read the request: it takes {\"do\": \"pair\" | \"erase\" | \"forget\" | \"cancel\", "
             "\"translator\": \"<id>\"}.",
             true, false);
        return;
    }
    const bool forget = what == "forget", cancel = what == "cancel";
    std::string translator = request->GetString("translator");
    if (translator.empty()) {
        // pair and erase: the one connected keyboard that can be paired; forget: the one bada has a
        // key for; cancel: the one whose forget is pending.
        std::vector<std::string> found;
        for (const Keyboard& k : Keyboards()) {
            if (cancel ? k.forgetting : forget ? k.paired : k.connected) found.push_back(k.translator);
        }
        if (found.empty()) {
            Tell(c,
                 cancel   ? "No forget is waiting."
                 : forget ? "bada has no key for any keyboard."
                          : "No keyboard that can be paired is connected.",
                 true, false);
            return;
        }
        if (found.size() > 1) {
            std::string ids;
            for (const std::string& id : found) ids += (ids.empty() ? "" : ", ") + id;
            Tell(c, "Several keyboards: name one of " + ids + ".", true, false);
            return;
        }
        translator = found.front();
    }
    if (forget && !stored_.count(translator)) {
        Tell(c, "bada has no key for " + KeyboardName(translator) + ": nothing to forget.", true, true);
        return;
    }
    if (what == "pair" && forgetting_.count(translator)) {
        Tell(c, KeyboardName(translator) + " is being forgotten: cancel the forget first, then pair.", true, false);
        return;
    }
    if (cancel && !forgetting_.count(translator)) {
        Tell(c, "No forget of " + KeyboardName(translator) + " is waiting: nothing to cancel.", true, false);
        return;
    }
    c.translator = translator;
    c.what = what;
    Log("the command line asks to " + what + " " + translator);
    if (forget && forgetting_.count(translator)) {
        // Pending already: this request follows it to its end, from what the user was last told.
        const std::string& told = forgetting_.at(translator);
        Tell(c, told.empty() ? "Freeing bada's slot on " + KeyboardName(translator) + "\xE2\x80\xA6" : "Forget is waiting: " + told,
             false, false);
        return;
    }
    if (what == "pair") Pair(translator);
    else if (what == "erase") UnpairAll(translator);
    else if (forget) Forget(translator);
    else CancelForget(translator);
}

// One JSON line; the last one closes the connection.
void TideHub::Tell(Client& c, const std::string& message, bool done, bool ok) {
    json::Value line = json::Object();
    line.Set("message", json::Str(message)).Set("done", json::Bool(done));
    if (done) line.Set("ok", json::Bool(ok));
    const std::string text = json::Write(line) + "\n";
    if (send(c.fd, text.data(), text.size(), MSG_NOSIGNAL | MSG_DONTWAIT) != static_cast<ssize_t>(text.size())) {
        c.closed = true;
    }
    if (done) c.closed = true;
}

void TideHub::DropClients(bool all) {
    for (auto it = clients_.begin(); it != clients_.end();) {
        Client& c = **it;
        if (all || c.closed) {
            epoll_ctl(epoll_, EPOLL_CTL_DEL, c.fd, nullptr);
            close(c.fd);
            it = clients_.erase(it);
        } else {
            ++it;
        }
    }
}

}  // namespace bada
