// bada-tide's device side on Linux (docs/bada-tide-v2.md): the keyboards the settings folder's
// `tide/*.json` match, found through /sys/class/hidraw and opened as /dev/hidrawN, each with one
// link for every translator that matches it (src/core/tide.h decides everything; this is the
// devices, the clock, the programs, the pairing keys (src/common/tide_keys.h) and the randomness,
// from getrandom(2)).
//
// It runs in the frontend's own process (Fcitx5, or ibus-engine-bada): on Linux one process holds
// every text field, so the link needs no helper. The frontend adds fd() to its event loop, calls
// Dispatch() when it is readable, and tells the hub the harness's state with SetHost(). The hub
// hands it each key bada takes.
//
// hidraw is opened non-exclusively: other programs still reach the keyboard. Reads never block; a
// send goes on the device's own thread, so a keyboard that doesn't take it holds up nothing (§8: a
// renewal that can't go now goes at the next one).
//
// Pairing (§3) runs only on the user's action: from the frontend's menu (Pair, UnpairAll, Forget,
// CancelForget), or from the command line's `bada tide pair`, `erase`, `forget` and `cancel`,
// requests on a Unix socket (Options::requests). What the user must do, why a forget waits, and how
// it ended, comes back as `pairing` messages in plain words, and to the command line that asked.
// A forget keeps the key's file until the keyboard freed the slot (or can't): it is pending until
// then, in this process only.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "tide.h"

namespace bada {

class TideHub {
public:
    struct Options {
        std::filesystem::path settings_dir;  // the settings folder; translators are in its `tide/`
        // /sys/class/hidraw and /dev, for the tests. Empty: the system's.
        std::filesystem::path sys_dir, dev_dir;
        // /proc, for the tests. Empty: the system's.
        std::filesystem::path proc_dir;
        // One line for the log.
        std::function<void(const std::string&)> log;
        // A key bada takes: its press, or the release of a press that ran.
        std::function<void(const tide::Link::Key&)> key;
        // The status (Status()) changed, or what Keyboards() lists.
        std::function<void()> changed;
        // A pairing's or a forget's message for the user: what to do now, or why a forget waits
        // (`done` false), or how it ended.
        std::function<void(const std::string& message, bool done)> pairing;
        // Where the pairing keys are kept. Empty: tide::KeysDir().
        std::filesystem::path keys_dir;
        // Secure randomness. Unset: getrandom(2).
        tide::Random random;
        // The socket the command line's requests come on (§3): RequestsPath(). Empty: none.
        std::filesystem::path requests;
    };
    // $XDG_RUNTIME_DIR/bada/tide.sock, else /tmp/bada-<uid>/tide.sock: beside the state's file.
    static std::filesystem::path RequestsPath();
    explicit TideHub(Options options);
    ~TideHub();
    TideHub(const TideHub&) = delete;
    TideHub& operator=(const TideHub&) = delete;

    // Readable when the hub has something to do: a report, a tick.
    int fd() const { return epoll_; }
    void Dispatch();
    // The harness's state (bada-tide §2). A change is sent at once (§5).
    void SetHost(const tide::Host& host);
    // The settings folder changed: the translators are read again.
    void Reload();
    // bada-tide's status for the published state (§9): {"links": [...], "problems": [...]}.
    std::string Status() const { return status_; }

    // A keyboard model that can be paired (a major-2 translator in the settings folder), for the
    // frontend's menu.
    struct Keyboard {
        std::string translator, name;
        bool connected = false;  // a keyboard of it is linked: Pair and UnpairAll can go
        bool paired = false;     // bada has its key: Forget can go
        bool busy = false;       // a pairing runs on it
        bool forgetting = false; // a forget of its key is pending: CancelForget can go, Pair can't
        bool operator==(const Keyboard& o) const {
            return translator == o.translator && name == o.name && connected == o.connected && paired == o.paired &&
                   busy == o.busy && forgetting == o.forgetting;
        }
    };
    std::vector<Keyboard> Keyboards() const;
    // §3, on the user's action only. Each says how it went through `pairing`.
    void Pair(const std::string& translator);
    void UnpairAll(const std::string& translator);
    void Forget(const std::string& translator);
    void CancelForget(const std::string& translator);

private:
    struct Device;
    struct Client;
    struct Problem {
        std::string file, path, code, message;
    };
    void Log(const std::string& line) const;
    std::string KeyboardName(const std::string& translator) const;
    bool LoadTranslators();
    void Scan();
    void Close(Device& d);
    void CloseAll();
    void Tick();
    void ReadFrom(Device& d);
    void Send(Device& d, std::vector<std::uint8_t> report);
    void ArmTimer();
    void PublishStatus();
    void StartPair(const std::string& translator, bool erase);
    void Finished(Device& d, const tide::Link::PairResult& result);
    void Forgotten(const tide::Link::Forgotten& forgotten);
    void TellForgets();
    void LoadKeys(tide::Link& link);
    void Say(const std::string& translator, const std::string& message, bool done, bool ok = false);
    void Listen();
    void Accept();
    void ReadFrom(Client& c);
    void Request(Client& c, const std::string& line);
    void Tell(Client& c, const std::string& message, bool done, bool ok);
    // A forget's end, told to its command lines: `forget_ok` to those that asked to forget,
    // `cancel_ok` to those that asked to cancel.
    void SayForgetEnd(const std::string& translator, const std::string& message, bool forget_ok, bool cancel_ok);
    void DropClients(bool all);
    const tide::Translator* Pairable(const std::string& translator) const;
    std::set<std::string> RunningPrograms() const;
    std::uint64_t Now() const;

    Options options_;
    int epoll_ = -1, timer_ = -1;
    std::vector<tide::Translator> translators_;
    std::vector<Problem> problems_;
    std::string loaded_key_;
    std::vector<std::unique_ptr<Device>> devices_;
    tide::Host host_;
    std::uint64_t last_scan_ = 0;
    bool fast_ = false;  // the timer runs four times a second
    std::string status_ = R"({"links":[],"problems":[]})";
    // Problems with a device that isn't linked (no permission), by its node, logged once.
    std::set<std::string> unopened_;
    std::vector<Keyboard> keyboards_;  // as last told the frontend
    std::set<std::string> stored_;      // the translators bada has a key for
    // Pending forgets (§3), by translator: what the user was last told about each.
    std::map<std::string, std::string> forgetting_;
    std::filesystem::path keys_dir_;
    // The command line's requests: the socket (ours to remove only when we made it), and who is
    // connected.
    int listen_ = -1;
    std::vector<std::unique_ptr<Client>> clients_;
};

}  // namespace bada
