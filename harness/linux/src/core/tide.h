// bada-tide (docs/bada-tide-v2.md) without a device: a translator file, its report templates, the
// deny list, one keyboard's link as a state machine (the open lease of major 1, the paired sessions
// of major 2, pairing), and the HID report descriptor as hidraw gives it. src/common/tide_hub.h
// moves reports in and out of the keyboard, runs the clock, keeps the keys and gives the
// randomness; everything it decides is here. No framework or device headers, so the tests run
// anywhere. The same as the Windows harness's src/core/tide.h, but for the conflicts' platform
// (`linux.process`) and the descriptor.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "json.h"
#include "keys.h"
#include "keytable.h"

namespace bada::tide {

inline constexpr char kFormat[] = "bada-tide-translator/1";
// The tide majors this harness speaks (§2).
inline constexpr int kMinMajor = 1, kMaxMajor = 2;

using Bytes = std::vector<std::uint8_t>;

// The seven keys tide knows (the standard, §4), in this order everywhere a set of them is packed
// into bits.
const std::vector<std::string>& Keys();
std::uint32_t KeyBits(const std::set<std::string>& keys);
std::set<std::string> KeysOf(std::uint32_t bits);

// A message's fields: numbers, and fields of a byte count, which are bytes as they are.
struct Fields {
    std::map<std::string, std::uint32_t> n;
    std::map<std::string, Bytes> raw;
    std::uint32_t at(const std::string& name) const { return n.at(name); }
};

// One template: a report's bytes, space-separated: a hex byte or a field (`{mode}`,
// `{lease_ms:le16}`, `{nk:16}`).
class Template {
public:
    struct Token {
        bool field = false;
        std::uint8_t byte = 0;
        std::string name;
        int width = 1;  // in bytes
        bool big_endian = false;
        bool raw = false;  // a byte count: `width` bytes, as they are
    };
    static std::optional<Template> Parse(std::string_view text);

    // The template's bytes before any field, as upper-case hex ("AA AA F1"): for the deny list.
    std::string LiteralPrefix() const;
    // A report of `size` bytes with the fields filled in; nullopt if a field is missing, a byte
    // field has another length, or the report is too long.
    std::optional<Bytes> Encode(const Fields& fields, size_t size) const;
    std::optional<Bytes> Encode(const std::map<std::string, int>& fields, size_t size) const;
    // The fields of a report that matches the template (every literal byte equal); nullopt if it
    // doesn't. Every field is read, the ones the harness doesn't know too.
    std::optional<Fields> Decode(const Bytes& report) const;

    const Token* Find(const std::string& name) const;
    const std::vector<Token>& tokens() const { return tokens_; }

private:
    std::vector<Token> tokens_;
};

// The harness's state, as `state` carries it (bada-tide §2).
struct Host {
    Mode mode = Mode::kMuhenkan;
    int profile = -1;  // the index in the key table's cycle; -1 none
    bool caps = false;
    std::set<std::string> take;  // the keys the harness asks to take (§6)
    bool operator==(const Host& o) const {
        return mode == o.mode && profile == o.profile && caps == o.caps && take == o.take;
    }
};

// What a report from the keyboard is. On major 2 the encrypted parts are left as they came
// (`enc`): only the link has the key.
struct Incoming {
    enum class Kind { kOther, kHello, kAuth, kState, kKey, kPair, kUnpairAll, kUnpair } kind = Kind::kOther;
    std::string status;               // every reply
    std::set<std::string> features;   // kHello
    int lease_ms = 3000;              // kHello
    int major = 0, minor = 0;         // kHello
    Bytes nk, nh_echo;                // kHello, major 2
    int remaining_ms = 0;             // kAuth
    Bytes enc;                        // kState and kKey, major 2
    int slot = -1;                    // kPair
    std::string code;                 // kKey (major 2: after KeyOf)
    bool down = false;                // kKey
    Mods mods;                        // kKey
    std::uint32_t seq = 0;            // kKey
    bool dropped = false;             // kKey
};

// A `bada-tide-translator/1` file (bada-tide §8), as the harness uses it.
struct Translator {
    struct Match {
        int vendor_id = 0, product_id = 0, usage_page = 0, usage = 0, report_size = 0;
        std::optional<int> version_min, version_max;
        bool Accepts(int version) const;
    };
    struct Conflict {
        std::string id, name, reason;
        std::vector<std::string> processes;  // linux.process: executable names, as they are
    };
    struct Security {
        std::string pairing;  // what the user does to confirm (§3)
        int slots = 4;
    };

    // Reads a translator. nullopt, and `problem` says why; `denied` is set when it was refused by
    // bada-tide §10 rather than being malformed (then `problem` names the message).
    static std::optional<Translator> Parse(std::string_view text, std::string* problem, bool* denied);

    std::string id, name;
    Match match;
    int major = 1, minor = 0;
    Security security;  // major 2
    Template hello_send, hello_reply, state_send, state_reply, key_recv;
    std::optional<Template> auth_send, auth_reply, pair_send, pair_reply, unpair_all_send, unpair_all_reply;  // major 2
    std::optional<Template> unpair_send, unpair_reply;  // major 2, optional: erases one key (§3)
    std::map<std::string, int> status, mode, features, usage, take, edge;
    int profile_none = 255;
    int dropped = 0;
    int retry_ms = 10000;
    std::vector<Conflict> conflicts;

    // The name for a menu: `name` up to its first " (", where the details begin.
    std::string ShortName() const;

    // `nh`: the challenge, on major 2.
    Bytes Hello(const Bytes& nh = {}) const;
    // The four bytes `state` carries: mode, profile, caps, take. `take`: the keys taken (§6),
    // already narrowed to what this keyboard can take.
    Bytes Plain(const Host& host, const std::set<std::string>& take) const;
    // Major 1.
    Bytes State(const Host& host, const std::set<std::string>& take) const;
    // Major 2: `plain` from Plain, the counter and the tag (§4).
    Bytes State(const Bytes& plain, std::uint32_t ctr, const Bytes& tag) const;
    Bytes Auth(int slot, const Bytes& tag) const;
    Bytes Pair(const Bytes& key) const;
    Bytes UnpairAll() const;
    // Empty when the translator has no `unpair`.
    Bytes Unpair(int slot, const Bytes& tag) const;
    // A report from the keyboard.
    Incoming Read(const Bytes& report) const;
    // Major 2: a key event's decrypted bytes (usage edge mods time_ms:le32 flags) into `in`. False:
    // not a key of tide's.
    bool KeyOf(const Bytes& plain, Incoming* in) const;
    // The conflict whose program is running (`running`: executable names), or nullptr.
    const Conflict* Running(const std::set<std::string>& running) const;

private:
    std::string StatusName(const Fields& f) const;
    bool KeyFrom(int usage, int edge, int mods, int flags, Incoming* in) const;
};

// The message whose send template begins like a request bada-tide never lets through (§10), or "".
// `sends`: each message's name and send template.
std::string Refused(const std::vector<std::pair<std::string, const Template*>>& sends, int report_size);

// Fills `size` bytes with secure randomness; false if it couldn't.
using Random = std::function<bool(std::uint8_t* out, size_t size)>;

// A pairing key: the slot the keyboard keeps it in, and K (32 bytes).
struct PairKey {
    int slot = 0;
    Bytes key;
    bool operator==(const PairKey& o) const { return slot == o.slot && key == o.key; }
};

// One matched keyboard's link: its translators, highest major first, and the lease, with no device
// (bada-tide §4, §5). The hub calls Tick four times a second and after every report, sends what it
// returns, and hands Received every report. Keys come from the hub (SetKey); a pairing's result
// goes back to it (TakePairResult).
class Link {
public:
    enum class Phase { kConnecting, kHeld, kConflict, kBlocked, kUnsupported, kSilent, kUnpaired, kPairing, kError };
    static const char* PhaseName(Phase phase);

    explicit Link(Translator translator, Random random = nullptr);
    // Several translators that match the same interface (§5, "One keyboard, two majors").
    Link(std::vector<Translator> group, Random random);

    // `now`: a steady clock, in ms. `conflict`: the program of the translator's conflicts that runs
    // now, or nullptr. Returns the report to send now, if any.
    std::optional<Bytes> Tick(std::uint64_t now, const Translator::Conflict* conflict, const Host& host);
    // A send didn't go out: the next tick tries again.
    void SendFailed() { last_sent_at_.reset(); }

    // A key event to run: a taken key's press, or the release of one whose press ran.
    struct Key {
        std::string code;
        bool down = false;
        Mods mods;
    };
    // A report from the keyboard. Returns the key event it carries, if bada runs it.
    std::optional<Key> Received(std::uint64_t now, const Bytes& report);

    // The key the hub has for a major-2 translator of the group (nullopt: none).
    void SetKey(const std::string& translator, std::optional<PairKey> key);
    bool HasKey(const std::string& translator) const { return keys_.count(translator) > 0; }

    // Pairing (§3), on the user's action: `erase` false pairs (a new K), true erases every pairing
    // (`unpair_all`). False if the group has no major-2 translator, a conflict runs, a pairing runs
    // already, or (pairing, not erasing) a forget is pending.
    bool StartPair(std::uint64_t now, bool erase);
    bool pairing() const { return pair_.has_value(); }
    struct PairResult {
        enum class Outcome { kOk, kTimeout, kFull, kBlocked, kConflict, kOther } outcome = Outcome::kOther;
        bool erase = false;
        std::string translator;  // the major-2 translator's id
        std::string status;      // kOther: the keyboard's answer
        std::string conflict;    // kConflict: the program's name
        PairKey key;             // kOk, pairing: what to store
    };
    // A pairing that ended since the last call.
    std::optional<PairResult> TakePairResult();

    // Forget this keyboard (§3): frees the key's slot on the keyboard with `unpair` (hello, then
    // unpair instead of auth), then drops the key. Until then the forget is pending: the key stays,
    // and no session uses it. It waits through conflicts, `blocked`, silence, another major and
    // error answers (ForgetWait says why), never on a clock. The key is dropped without freeing
    // only where that is impossible: no `unpair` in the translator or the keyboard's features. A
    // pairing that runs goes first. The end comes back from TakeForgotten (and the hub deletes the
    // key's file then).
    void Forget(std::uint64_t now, const std::string& translator);
    // The user cancelled the pending forget: the key is used again as before.
    void CancelForget();
    bool forgetting() const { return forget_.has_value(); }
    const std::string& forgetting_translator() const { return forget_->translator; }
    struct Forgotten {
        enum class How {
            kFreed,       // unpair ok (or every pairing erased)
            kNotHeld,     // no slot holds the key: nothing to free
            kImpossible,  // the keyboard can't unpair one key: it keeps the slot until Erase all
        } how = How::kFreed;
        std::string translator;
    };
    std::optional<Forgotten> TakeForgotten();
    // Why the pending forget waits now; nullopt while it goes on (or there is none).
    struct ForgetWait {
        enum class Kind { kConflict, kBlocked, kSilent, kPairing, kOtherMajor, kAnswered } kind;
        std::string detail;  // kConflict: the program's name; kAnswered: the keyboard's status
    };
    std::optional<ForgetWait> Waiting() const;

    // The translator in use, or being tried.
    const Translator& translator() const { return group_[current_]; }
    const std::vector<Translator>& group() const { return group_; }
    // The group's major-2 translator, the one pairing uses, or nullptr.
    const Translator* Pairable() const;
    Phase phase() const { return phase_; }
    const std::set<std::string>& take() const { return take_; }
    const std::set<std::string>& features() const { return features_; }
    // What `harness.tide` publishes for this keyboard (bada-tide §9).
    json::Value Published() const;
    // A line for the log when something worth one happened since the last call; "" otherwise.
    std::string TakeNote();

private:
    // A request of major 2 that waits for its answer (§4, "Which replies are the harness's own").
    struct Request {
        Incoming::Kind kind = Incoming::Kind::kOther;
        std::uint64_t at = 0;
        std::uint32_t ctr = 0;  // kState
        Bytes plain;            // kState: what the reply must decrypt to
    };
    enum class Step { kHello, kAuth, kSession };
    struct PairRun {
        bool erase = false;
        std::uint64_t started = 0;
        std::optional<std::uint64_t> last_sent;
        Bytes key;
    };
    struct ForgetRun {
        std::string translator;
    };

    bool V2() const { return translator().major == 2; }
    std::vector<size_t> Candidates() const;
    void Begin();
    void LoseLease();
    void HelloNow();
    void Fail(std::uint64_t now, Phase phase, const std::string& why);
    void Blocked(std::uint64_t now, const std::string& what);
    void Heard(std::uint64_t now);
    bool Consume(Incoming::Kind kind, std::uint64_t now);
    void Expire(std::uint64_t now);
    std::optional<Bytes> Connect(std::uint64_t now, const Host& host);
    std::optional<Bytes> Renew(std::uint64_t now, const Host& host);
    std::optional<Bytes> PairTick(std::uint64_t now);
    void FinishPair(PairResult::Outcome outcome, const std::string& status = {});
    void EndForget(Forgotten::How how, const std::string& why);
    std::optional<Key> ReceivedV1(std::uint64_t now, const Incoming& in);
    std::optional<Key> ReceivedV2(std::uint64_t now, Incoming in);
    std::optional<Key> RunKey(const Incoming& in);
    int Slot() const;
    std::set<std::string> WantedTake(const Host& host) const;
    void Note(std::string line);

    std::vector<Translator> group_;
    size_t current_ = 0;
    Random random_;
    std::map<std::string, PairKey> keys_;
    std::set<std::string> rejected_;  // major-2 translators whose key no slot knows
    Phase phase_ = Phase::kConnecting;
    std::set<std::string> features_;
    std::string version_;  // the keyboard's, from its hello reply
    int lease_ms_ = 3000;
    std::string conflict_, conflict_name_;
    std::string error_status_;  // the status that put the link in kError
    Phase forget_left_ = Phase::kUnsupported;  // why a pending forget's translator was left for another
    std::uint64_t retry_at_ = 0;
    std::optional<Bytes> last_plain_;  // the state last sent
    std::optional<std::uint64_t> last_sent_at_;
    std::set<std::string> take_;
    // Taken keys whose press ran: their release runs too, whatever take is by then.
    std::set<std::string> down_;
    std::uint64_t last_heard_ = 0;
    int unanswered_ = 0;  // hellos sent with no answer, since the last answer

    // Major 2.
    Step step_ = Step::kHello;
    bool auth_sent_ = false;
    Bytes nh_, nk_, kmac_, kenc_;
    std::uint32_t ctr_ = 0;
    std::int64_t last_seq_ = -1;  // the last key event used
    bool foreign_hello_ = false;  // a hello reply to someone else's challenge was seen since our hello
    size_t slot_try_ = 0;         // into the slots to try, the stored one first
    std::vector<Request> outstanding_;
    std::optional<PairRun> pair_;
    std::optional<PairResult> pair_result_;
    std::optional<ForgetRun> forget_;
    std::optional<Forgotten> forgotten_;

    std::string note_;
};

// The key a tide keyboard reported, as Linux would have read it from the same keyboard on the
// Japanese layout: its evdev code and keysym (src/core/keys.cpp reads both). False: not a tide key.
bool EvdevOf(const std::string& code, unsigned* evdev, unsigned* sym);

// What a hidraw node's report descriptor says (HIDIOCGRPDESC, or sysfs `report_descriptor`): the
// first top-level collection's usage page and usage, the longest input and output report in bytes
// (without the report id), and whether the reports are numbered.
struct HidInfo {
    int usage_page = 0, usage = 0;
    size_t in_size = 0, out_size = 0;
    bool numbered = false;
};
std::optional<HidInfo> ParseDescriptor(const std::vector<std::uint8_t>& descriptor);

// A keyboard as Linux names it: its ids, and its release number (bcdDevice) when it is known.
struct HidDevice {
    int vendor_id = 0, product_id = 0;
    std::optional<int> version;
    HidInfo info;
};
// Whether `device` is what the translator's `match` names (bada-tide §8). Numbered reports never
// match: a translator's reports carry no report id. A translator with version limits doesn't match a
// keyboard whose release number isn't known.
bool Matches(const Translator::Match& match, const HidDevice& device);

}  // namespace bada::tide
