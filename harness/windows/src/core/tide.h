// bada-tide (docs/bada-tide-v2.md) without a device: a translator file, its report templates, the
// deny list, and one keyboard's link as a state machine: major 1's open lease, major 2's sessions
// (challenge and response, authenticated states, encrypted replies and keys), and pairing. The
// helper (src/tide/) moves reports in and out of the keyboard, runs the clock, keeps the keys and
// gives the randomness; everything it decides is here. No Windows headers, so the tests run
// anywhere. A port of the macOS harness's TideTranslator.swift and the lease logic of its
// TideHelper.swift.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "json.h"
#include "keys.h"
#include "keytable.h"
#include "tide_crypto.h"

namespace bada::tide {

// The tide majors this harness speaks, 1 and 2, each with minor 0.
inline constexpr int kMinor = 0;
inline constexpr char kFormat[] = "bada-tide-translator/1";
// Major 2's one security scheme (bada-tide §8).
inline constexpr char kScheme[] = "paired-hmac-sha256-chacha20";

// The seven keys tide knows (the standard, §4), in this order everywhere a set of them is packed
// into bits (the text service's messages to the helper).
const std::vector<std::string>& Keys();
std::uint32_t KeyBits(const std::set<std::string>& keys);
std::set<std::string> KeysOf(std::uint32_t bits);

using Bytes = std::vector<std::uint8_t>;

// One template: a report's bytes, space-separated: a hex byte or a field (`{mode}`,
// `{lease_ms:le16}`, `{nk:16}`: a byte count, the bytes as they are).
class Template {
public:
    struct Token {
        bool field = false;
        std::uint8_t byte = 0;
        std::string name;
        int width = 1;
        bool big_endian = false;
        bool raw = false;  // a byte count: `width` bytes, as they are
    };
    static std::optional<Template> Parse(std::string_view text);

    // The template's bytes before any field, as upper-case hex ("AA AA F1"): for the deny list.
    std::string LiteralPrefix() const;
    // The width of a field in bytes; 0 if the template has none of that name.
    int Width(const std::string& name) const;
    // A report of `size` bytes with the fields filled in; nullopt if a field is missing (or a byte
    // field has another length) or the report is too long.
    std::optional<Bytes> Encode(const std::map<std::string, int>& fields, size_t size) const {
        return Encode(fields, {}, size);
    }
    std::optional<Bytes> Encode(const std::map<std::string, int>& fields, const std::map<std::string, Bytes>& bytes,
                                size_t size) const;
    // The number fields of a report that matches the template (every literal byte equal), and its
    // byte fields in `bytes`; nullopt if it doesn't match.
    std::optional<std::map<std::string, int>> Decode(const Bytes& report, std::map<std::string, Bytes>* bytes = nullptr) const;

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

// A key a harness keeps for a major-2 keyboard (§3): the slot it is in, and K.
struct Pairing {
    int slot = 0;
    std::array<std::uint8_t, 32> key{};
};

// What a report from the keyboard is, before any cryptography.
struct Incoming {
    enum class Kind { kOther, kHello, kAuth, kState, kPair, kUnpairAll, kUnpair, kKey, kSealedKey } kind = Kind::kOther;
    std::string status;               // every reply; major 1's no-lease reads as no-session
    int major = -1, minor = -1;       // kHello: the keyboard's tide version, if the reply has it
    std::set<std::string> features;   // kHello
    int lease_ms = 3000;              // kHello: lease_ms; kAuth: remaining_ms
    Bytes nk, echo;                   // kHello, major 2
    Bytes enc;                        // kState and kSealedKey, major 2
    int slot = -1;                    // kPair
    std::string code;                 // kKey
    bool down = false;                // kKey
    Mods mods;                        // kKey
    std::uint32_t seq = 0;            // kKey, kSealedKey
    bool dropped = false;             // kKey
};

// A `bada-tide-translator/1` file (bada-tide §8), as the harness uses it: tide major 1 or 2.
struct Translator {
    struct Match {
        int vendor_id = 0, product_id = 0, usage_page = 0, usage = 0, report_size = 0;
        std::optional<int> version_min, version_max;
        bool Accepts(int version) const;
    };
    struct Conflict {
        std::string id, name, reason;
        std::vector<std::string> processes;  // windows.process, in lower case
    };

    // Reads a translator. nullopt, and `problem` says why; `denied` is set when it was refused by
    // bada-tide §10 rather than being malformed (`problem` then names the message).
    static std::optional<Translator> Parse(std::string_view text, std::string* problem, bool* denied);

    std::string id, name;
    Match match;
    int major = 1, minor = 0;  // the keyboard's tide version
    // Major 2: what the user does to confirm a pairing, and how many keys the keyboard keeps.
    std::string pairing;
    int slots = 4;
    Template hello_send, hello_reply, state_send, state_reply, key_recv;
    Template auth_send, auth_reply, pair_send, pair_reply, unpair_all_send, unpair_all_reply;  // major 2
    std::optional<Template> unpair_send, unpair_reply;  // major 2, optional: erases one key (§3)
    std::map<std::string, int> status, mode, features, usage, take, edge;
    int profile_none = 255;
    int dropped = 0;
    int retry_ms = 10000;
    std::vector<Conflict> conflicts;

    // Every send template, by message name (the deny list covers them all).
    std::vector<std::pair<std::string, const Template*>> Sends() const;

    // `nh`: major 2's challenge, 16 bytes.
    Bytes Hello(const Bytes& nh = {}) const;
    // The state's four bytes: mode, profile, caps, take. `take`: the keys taken (§6), already
    // narrowed to what this keyboard can take.
    Bytes StateBody(const Host& host, const std::set<std::string>& take) const;
    // Major 1's state report.
    Bytes State(const Host& host, const std::set<std::string>& take) const;
    // Major 2's state report, with its counter and tag (§4).
    Bytes State(const Bytes& body, std::uint32_t ctr, const crypto::Digest& kmac) const;
    Bytes Auth(int slot, const Bytes& tag) const;
    Bytes Pair(const Bytes& key) const;
    Bytes UnpairAll() const;
    // Empty when the translator has no `unpair`.
    Bytes Unpair(int slot, const Bytes& tag) const;
    Incoming Read(const Bytes& report) const;
    // A key event's fields, read into `in` (kind kKey); false if the usage or the edge isn't one
    // the translator knows.
    bool KeyOf(int usage, int edge, int hid_mods, int flags, Incoming* in) const;
    // The conflict whose program is running (`running`: file names in lower case), or nullptr.
    const Conflict* Running(const std::set<std::string>& running) const;

private:
    std::string StatusName(std::optional<int> value) const;
};

// The send template bada-tide never lets through (§10): the name of the message whose template
// begins like a known dangerous request, or "".
std::string Refused(const std::vector<std::pair<std::string, const Template*>>& sends, int report_size);

// The randomness a link uses (Nh, K): fills `size` bytes. The helper's is BCryptGenRandom.
using Random = std::function<void(std::uint8_t* out, size_t size)>;

// One matched keyboard's link, with no device (bada-tide §3 to §5). Several translators that match
// the same interface make one link, which tries them the highest major first (a major-2 one only
// with its key). The helper calls Tick four times a second and after every report, sends what it
// returns, and hands Received every report.
class Link {
public:
    enum class Phase { kConnecting, kHeld, kConflict, kBlocked, kUnsupported, kSilent, kUnpaired, kPairing, kError };
    static const char* PhaseName(Phase phase);

    explicit Link(Translator translator, Random random = {});
    Link(std::vector<Translator> translators, Random random);

    // The key kept for a major-2 translator of this link, or none: the link starts again with it.
    void SetPairing(const std::string& translator, std::optional<Pairing> pairing);
    bool Paired(const std::string& translator) const { return keys_.count(translator) != 0; }

    // `now`: a steady clock, in ms. `conflict`: the program of the translators' conflicts that runs
    // now (Conflicting), or nullptr. Returns the report to send now, if any.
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

    // §3, on the user's action only: pair with a major-2 translator of this link, or erase every
    // pairing on the keyboard. False if `translator` isn't one, the link has no randomness, or
    // (pairing, not erasing) a forget is pending: pairing waits for it.
    bool Pair(const std::string& translator, std::uint64_t now);
    bool UnpairAll(const std::string& translator, std::uint64_t now);
    void Cancel();
    // A pairing or an erase runs.
    bool Busy() const { return op_.has_value(); }

    // Forget this keyboard (§3): frees the key's slot on the keyboard with `unpair` (hello, then
    // unpair instead of auth), then drops the key. Until then the forget is pending: the key stays,
    // and no session uses it. It waits through conflicts, `blocked`, silence, another major and
    // error answers (Waiting says why), never on a clock. The key is dropped without freeing only
    // where that is impossible: no `unpair` in the translator or the keyboard's features. A pairing
    // or an erase that runs goes first. The end comes back from TakeForgotten (and the helper
    // deletes the key's file then).
    void Forget(const std::string& translator, std::uint64_t now);
    // The user cancelled the pending forget: the key is used again as before.
    void CancelForget();
    bool Forgetting() const { return forget_.has_value(); }
    const std::string& ForgettingTranslator() const { return forget_->translator; }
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

    // How a pairing or an erase ended.
    struct Outcome {
        enum class Kind { kPaired, kErased, kTimeout, kFull, kBlocked, kConflict, kCancelled, kOther } kind;
        std::string translator;
        bool erase = false;  // it was Erase all pairings
        int slot = -1;       // kPaired
        std::string detail;  // kOther: the status; kConflict: the program's name
    };
    std::optional<Outcome> TakeOutcome();
    // A key to keep (pairing ok, or another slot found holding it) or to drop (none: erased).
    struct KeyChange {
        std::string translator;
        std::optional<Pairing> pairing;
    };
    std::vector<KeyChange> TakeKeyChanges();

    // The translator in use, or being tried.
    const Translator& translator() const { return translators_[current_]; }
    const std::vector<Translator>& translators() const { return translators_; }
    const Translator::Conflict* Conflicting(const std::set<std::string>& running) const;
    Phase phase() const { return phase_; }
    const std::set<std::string>& take() const { return take_; }
    const std::set<std::string>& features() const { return features_; }
    // What `harness.tide` publishes for this keyboard (bada-tide §9).
    json::Value Published() const;
    // A line for the log when something worth one happened since the last call; "" otherwise.
    std::string TakeNote();

private:
    enum class Step { kHello, kAuth, kSession };
    struct Pending {
        bool open = false;
        std::uint64_t at = 0;
        bool Fresh(std::uint64_t now) const { return open && now - at <= 1000; }
    };
    struct SentState {
        std::uint64_t at;
        std::uint32_t ctr;
        Bytes body;
    };
    struct Op {
        bool erase = false;
        size_t index = 0;
        Bytes key;
        std::uint64_t started = 0;
        std::optional<std::uint64_t> last_at;
    };
    struct ForgetRun {
        std::string translator;
    };

    bool Usable(size_t i) const;
    bool LeftOut() const;  // a major-2 translator has no usable key
    void Begin(std::uint64_t now);
    void Select(size_t i);
    void Advance(Phase reason, std::uint64_t now);
    void EndSession();
    void Blocked(std::uint64_t now);
    void Failed(const std::string& status, std::uint64_t now);
    void Finish(Outcome::Kind kind, int slot = -1, std::string detail = {});
    void EndForget(Forgotten::How how, const std::string& why);
    std::optional<Bytes> TickOp(std::uint64_t now);
    std::optional<Key> Run(const Incoming& in);
    std::set<std::string> WantedTake(const Host& host) const;
    void Note(std::string line);

    std::vector<Translator> translators_;
    Random random_;
    size_t current_ = 0;
    bool begin_ = true;  // the next tick starts from the highest major
    std::map<std::string, Pairing> keys_;
    std::set<std::string> rejected_;  // translators whose key no slot of the keyboard holds
    Phase phase_ = Phase::kConnecting;
    Step step_ = Step::kHello;
    std::set<std::string> features_;
    std::string version_;  // the keyboard's, from its hello reply
    int lease_ms_ = 3000;
    std::string conflict_, conflict_name_;
    std::string error_status_;                 // the status that put the link in kError
    Phase forget_left_ = Phase::kUnsupported;  // why a pending forget's translator was left for another
    std::uint64_t retry_at_ = 0;
    bool unpaired_retry_ = false;  // unpaired, but a major-1 translator is tried at retry_at_
    std::optional<std::uint64_t> last_sent_at_;
    std::optional<Bytes> last_body_;
    Pending hello_, auth_, op_reply_, unpair_;
    std::deque<SentState> states_;
    // Major 2's session.
    Bytes nh_, nk_;
    bool foreign_hello_ = false;  // a hello reply to someone else's challenge came since ours
    std::vector<int> slot_order_;
    size_t slot_try_ = 0;
    crypto::Digest kmac_{}, kenc_{};
    std::uint32_t ctr_ = 0;
    std::optional<std::uint32_t> last_seq_;
    std::optional<Op> op_;
    std::optional<ForgetRun> forget_;  // Forget this keyboard, while it is pending
    std::optional<Forgotten> forgotten_;
    std::optional<Outcome> outcome_;
    std::vector<KeyChange> changes_;
    std::set<std::string> take_;
    // Taken keys whose press ran: their release runs too, whatever take is by then.
    std::set<std::string> down_;
    std::uint64_t last_heard_ = 0;
    int unanswered_ = 0;  // hellos sent with no answer, since the last answer
    std::string note_;
};

}  // namespace bada::tide
