// bada-tide's core (src/core/tide.h): the cryptography (src/core/tide_crypto.h) on the standard
// vectors, the translators in the repository, templates, the deny list (§10), major 1's lease on a
// clock of the test's own with reports made by hand, and major 2 against a keyboard simulated here
// (a port of ikarosu's keyboard side, recovery/keyboard/modules/pfu/ikarosu_tide.c): pairing,
// sessions, the replies that are someone else's, replays, and the retries.
#include <algorithm>
#include <array>
#include <deque>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "check.h"
#include "tide.h"
#include "tide_crypto.h"
#include "tide_ipc.h"

using namespace bada;
using namespace bada::tide;
using test::Check;
using test::CheckEq;

namespace {

std::string ReadFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::vector<std::uint8_t> Bytes(std::initializer_list<int> list, size_t size = 64) {
    std::vector<std::uint8_t> out;
    for (int b : list) out.push_back(static_cast<std::uint8_t>(b));
    out.resize(size, 0);
    return out;
}

// The ikarosu translator as its repository publishes it, with the Windows conflict.
const char* kIkarosu = R"({"format": "bada-tide-translator/1", "id": "ikarosu", "name": "ikarosu",
 "match": {"vendor_id": 1278, "product_id": 34, "usage_page": 65280, "usage": 1, "report_size": 64},
 "version": {"major": 1, "minor": 0},
 "hello": {"send": "AA AA F1 01 02 {major} {minor}",
           "reply": "55 55 F1 {status} 01 06 {major} {minor} {features} {lease_ms:le16}"},
 "state": {"send": "AA AA F1 02 04 {mode} {profile} {caps} {take}", "reply": "55 55 F1 {status} 02 06"},
 "key": {"recv": "55 55 F1 00 10 09 {usage} {edge} {mods} {seq} {time_ms:le32} {flags}"},
 "values": {"status": {"ok": 0, "unsupported": 1, "no-lease": 2, "bad-value": 3, "blocked": 4},
            "mode": {"muhenkan": 0, "henkan": 1}, "profile_none": 255, "features": {"keys": 1, "take": 16},
            "usage": {"Backquote": 53, "NonConvert": 139, "Convert": 138, "KanaMode": 136, "Lang2": 145, "Lang1": 144, "CapsLock": 57},
            "take": {"Backquote": 1, "NonConvert": 2, "Convert": 4, "KanaMode": 8, "Lang2": 16, "Lang1": 32, "CapsLock": 64},
            "edge": {"up": 0, "down": 1}, "mods": "hid", "flags": {"dropped": 1}},
 "retry_ms": 10000,
 "conflicts": [{"id": "pfu-hhkb-keymap-tool", "name": "HHKB Keymap Tool", "reason": "uses the same vendor channel",
                "match": {"macos": {"bundle_id": ["jp.co.pfu.hhkb-keymap-tool"]}, "windows": {"process": ["HHKBKeymapTool.exe"]}}}]})";

void Templates() {
    const auto t = Template::Parse("AA AA F1 {status} {lease_ms:le16} {x:be16}");
    Check(t.has_value(), "a template parses");
    CheckEq(t->LiteralPrefix(), "AA AA F1", "its literal prefix");
    const auto r = t->Encode({{"status", 4}, {"lease_ms", 3000}, {"x", 0x1234}}, 10);
    Check(r && *r == std::vector<std::uint8_t>({0xAA, 0xAA, 0xF1, 4, 0xB8, 0x0B, 0x12, 0x34, 0, 0}), "encode, padded");
    const auto f = t->Decode(*r);
    Check(f && f->at("lease_ms") == 3000 && f->at("x") == 0x1234 && f->at("status") == 4, "decode");
    Check(!t->Decode(Bytes({0xAA, 0xAB})).has_value(), "a literal byte that differs: no match");
    Check(!t->Encode({{"status", 1}}, 10).has_value(), "a missing field: nothing");
    Check(!t->Encode({{"status", 1}, {"lease_ms", 1}, {"x", 1}}, 4).has_value(), "too long: nothing");
    Check(!Template::Parse("AA {x:le24}").has_value(), "an unknown width is refused");
    Check(!Template::Parse("AAA").has_value(), "a byte of three digits is refused");
    Check(!Template::Parse("").has_value(), "an empty template is refused");
}

void Translators() {
    std::string why;
    bool denied = false;
    for (const char* file : {"/tide/dmk-hhkb-hybrid.json"}) {
        const auto t = Translator::Parse(ReadFile(std::string(BADA_ROOT) + file), &why, &denied);
        Check(t.has_value(), std::string("the repository's ") + file + " reads: " + why);
    }
    const auto t = Translator::Parse(kIkarosu, &why, &denied);
    Check(t.has_value(), "ikarosu's translator reads: " + why);
    Check(t->match.vendor_id == 0x04FE && t->match.product_id == 0x22 && t->match.usage_page == 0xFF00 &&
              t->match.usage == 1 && t->match.report_size == 64,
          "its match");
    Check(t->conflicts.size() == 1 && t->conflicts[0].processes == std::vector<std::string>{"hhkbkeymaptool.exe"},
          "its Windows conflict, in lower case");
    Check(t->Running({"explorer.exe", "hhkbkeymaptool.exe"}) == &t->conflicts[0], "a running conflict is found");
    Check(t->Running({"explorer.exe"}) == nullptr, "no conflict running");
    Check(t->Hello() == Bytes({0xAA, 0xAA, 0xF1, 0x01, 0x02, 1, 0}), "hello");
    Host host;
    host.mode = Mode::kHenkan;
    host.profile = 1;
    host.caps = true;
    Check(t->State(host, {"Convert", "NonConvert"}) == Bytes({0xAA, 0xAA, 0xF1, 0x02, 0x04, 1, 1, 1, 6}), "state");
    host.profile = -1;
    Check(t->State(host, {}) == Bytes({0xAA, 0xAA, 0xF1, 0x02, 0x04, 1, 255, 1, 0}), "state with no profile");

    // §10: a send template that begins like a firmware update or a settings write is refused.
    std::string bad = kIkarosu;
    bad.replace(bad.find("AA AA F1 01 02"), 14, "AA AA E0 01 02");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && denied && why == "hello", "an E0 hello is refused");
    bad = kIkarosu;
    bad.replace(bad.find("AA AA F1 02 04"), 14, "AA AA 86 02 04");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && denied && why == "state", "an 86 state is refused");
    bad = kIkarosu;
    bad.replace(bad.find("\"report_size\": 64"), 17, "\"report_size\": 32");
    bad.replace(bad.find("AA AA F1 01 02"), 14, "05 AA F1 01 02");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && denied, "a VIA keymap write in 32 bytes is refused");
    bad = kIkarosu;
    bad.replace(bad.find("\"major\": 1"), 10, "\"major\": 2");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && !denied && why == "security is missing",
          "major 2 without its security is invalid, not denied");
    bad = kIkarosu;
    bad.replace(bad.find("\"major\": 1"), 10, "\"major\": 3");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && !denied, "another major is invalid, not denied");
    Check(!Translator::Parse("[]", &why, &denied).has_value() && why == "not a JSON object", "not an object");
}

void Lease() {
    std::string why;
    bool denied = false;
    Link link(*Translator::Parse(kIkarosu, &why, &denied));
    const Translator& t = link.translator();
    Host host;
    host.take = {"Convert", "NonConvert", "Lang1", "CapsLock"};
    std::uint64_t now = 1000;

    // hello at once, then once a second until answered.
    auto r = link.Tick(now, nullptr, host);
    Check(r && *r == t.Hello(), "hello after connect");
    Check(!link.Tick(now + 250, nullptr, host), "no second hello within a second");
    Check(link.Tick(now + 1000, nullptr, host).has_value(), "hello again after a second");

    // The reply: features keys and take, a 3 s lease.
    now += 1100;
    Check(!link.Received(now, Bytes({0x55, 0x55, 0xF1, 0, 1, 6, 1, 0, 0x11, 0xB8, 0x0B})), "the hello reply");
    Check(link.phase() == Link::Phase::kHeld, "the lease is held");
    r = link.Tick(now, nullptr, host);
    // CapsLock isn't the keyboard's to take here? It is: the translator lists it. The text service
    // never asks for it; this host does, and gets it.
    Check(r && *r == Bytes({0xAA, 0xAA, 0xF1, 0x02, 0x04, 0, 255, 0, 2 | 4 | 32 | 64}), "the state at once");
    Check(!link.Tick(now + 250, nullptr, host), "no renewal before a third of the lease");
    link.Received(now + 300, Bytes({0x55, 0x55, 0xF1, 0, 2, 6}));
    Check(link.Tick(now + 1000, nullptr, host).has_value(), "a renewal after a third of the lease");
    host.mode = Mode::kHenkan;
    host.profile = 0;
    r = link.Tick(now + 1010, nullptr, host);
    Check(r && (*r)[5] == 1 && (*r)[6] == 0, "a change goes at once");
    link.Received(now + 1020, Bytes({0x55, 0x55, 0xF1, 0, 2, 6}));

    // Keys: a taken key runs, with its modifiers (HID byte: left shift); one not taken doesn't.
    auto k = link.Received(now + 1100, Bytes({0x55, 0x55, 0xF1, 0, 0x10, 9, 138, 1, 0x02, 0, 0, 0, 0, 0, 0}));
    Check(k && k->code == "Convert" && k->down && k->mods.shift && !k->mods.ctrl, "変換 down, with Shift");
    k = link.Received(now + 1150, Bytes({0x55, 0x55, 0xF1, 0, 0x10, 9, 136, 1, 0, 1, 0, 0, 0, 0, 0}));
    Check(!k, "カタカナ isn't taken: Windows has it");
    host.take = {};
    link.Tick(now + 1160, nullptr, host);
    k = link.Received(now + 1200, Bytes({0x55, 0x55, 0xF1, 0, 0x10, 9, 138, 0, 0, 2, 0, 0, 0, 0, 0}));
    Check(k && k->code == "Convert" && !k->down, "the release of a press that ran runs, take or not");
    k = link.Received(now + 1210, Bytes({0x55, 0x55, 0xF1, 0, 0x10, 9, 138, 1, 0, 3, 0, 0, 0, 0, 0}));
    Check(!k, "a key no longer taken doesn't run");
    host.take = {"Convert"};

    // §5: two seconds without a reply: the renewals stop, and hello starts again a second later.
    now += 1300;
    Check(!link.Tick(now + 2100, nullptr, host) && link.phase() == Link::Phase::kConnecting, "a quiet keyboard");
    Check(link.take().empty(), "takes nothing");
    Check(!link.Tick(now + 2600, nullptr, host), "no hello right away");
    Check(link.Tick(now + 3200, nullptr, host) == t.Hello(), "hello again");

    // §7: a conflicting program: nothing is sent, and the link says so.
    link.Received(now + 3300, Bytes({0x55, 0x55, 0xF1, 0, 1, 6, 1, 0, 0x11, 0xB8, 0x0B}));
    const Translator::Conflict* c = &t.conflicts[0];
    Check(!link.Tick(now + 3400, c, host) && link.phase() == Link::Phase::kConflict, "a conflict pauses the link");
    Check(json::Write(link.Published()).find("\"conflict\":\"pfu-hhkb-keymap-tool\"") != std::string::npos,
          "the conflict is published");
    Check(!link.Tick(now + 5000, c, host), "nothing while it runs");
    Check(link.Tick(now + 5250, nullptr, host) == t.Hello(), "hello once it quit");

    // blocked: wait retry_ms.
    link.Received(now + 5300, Bytes({0x55, 0x55, 0xF1, 4, 1, 6, 1, 0, 0x11, 0xB8, 0x0B}));
    Check(link.phase() == Link::Phase::kBlocked, "blocked");
    Check(!link.Tick(now + 9000, nullptr, host), "no hello while blocked");
    Check(link.Tick(now + 15400, nullptr, host) == t.Hello(), "hello after retry_ms");

    // no-lease: hello again at once.
    link.Received(now + 15500, Bytes({0x55, 0x55, 0xF1, 0, 1, 6, 1, 0, 0x11, 0xB8, 0x0B}));
    link.Tick(now + 15500, nullptr, host);
    link.Received(now + 15600, Bytes({0x55, 0x55, 0xF1, 2, 2, 6}));
    Check(link.phase() == Link::Phase::kConnecting, "no-lease: connecting");
    Check(link.Tick(now + 15600, nullptr, host) == t.Hello(), "hello at once after no-lease");

    // A keyboard that never answers is left alone for a minute after five hellos.
    Link silent(*Translator::Parse(kIkarosu, &why, &denied));
    std::uint64_t s = 0;
    int hellos = 0;
    for (int i = 0; i < 40; ++i, s += 250) {
        if (silent.Tick(s, nullptr, host)) ++hellos;
    }
    Check(hellos == 5 && silent.phase() == Link::Phase::kSilent, "five hellos, then silent");
}

void Ipc() {
    Host host;
    host.mode = Mode::kHenkan;
    host.profile = 3;
    host.caps = true;
    host.take = {"Convert", "Lang1"};
    Check(ipc::UnpackHost(ipc::PackHost(host)) == host, "the host word");
    host.profile = -1;
    host.take = {};
    Check(ipc::UnpackHost(ipc::PackHost(host)) == host, "the host word, no profile");
    std::uintptr_t w = 0;
    std::intptr_t l = 0;
    ipc::KeyEvent key{"Lang2", true, {}};
    key.mods.ctrl = true;
    ipc::PackKey(key, &w, &l);
    const auto back = ipc::UnpackKey(w, l);
    Check(back && back->code == "Lang2" && back->down && back->mods.ctrl && !back->mods.shift, "the key words");
    Check(!ipc::UnpackKey(0x0FF, 0).has_value(), "an unknown key index");
    std::vector<char> block(ipc::kStatusSize, 0);
    Check(!ipc::ReadStatus(block.data()).has_value(), "an empty status block");
    Check(ipc::WriteStatus(block.data(), R"({"links":[]})"), "a status written");
    Check(ipc::ReadStatus(block.data()) == std::optional<std::string>(R"({"links":[]})"), "and read");
}

using Data = std::vector<std::uint8_t>;

// --- the cryptography, on the standard vectors

Data Hex(const std::string& hex) {
    Data out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        if (hex[i] == ' ') {
            --i;
            continue;
        }
        out.push_back(static_cast<std::uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    }
    return out;
}

Data Of(const std::string& text) { return Data(text.begin(), text.end()); }

template <size_t N>
Data Of(const std::array<std::uint8_t, N>& a) {
    return Data(a.begin(), a.end());
}

void Crypto() {
    // FIPS 180-2, appendix B.1, and the empty string.
    Check(Of(crypto::Sha256(Of("abc"))) == Hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
          "SHA-256 of abc");
    Check(Of(crypto::Sha256(Data{})) == Hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
          "SHA-256 of nothing");
    // Two blocks: the padding crosses into a second one.
    Check(Of(crypto::Sha256(Of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"))) ==
              Hex("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"),
          "SHA-256 of 448 bits");
    // RFC 4231, test cases 1 and 2.
    Check(Of(crypto::Hmac(Data(20, 0x0b), Of("Hi There"))) ==
              Hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"),
          "HMAC-SHA-256, RFC 4231 case 1");
    Check(Of(crypto::Hmac(Of("Jefe"), Of("what do ya want for nothing?"))) ==
              Hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"),
          "HMAC-SHA-256, RFC 4231 case 2");
    // RFC 8439 §2.4.2: the sunscreen text, block counter 1.
    Data key(32);
    for (int i = 0; i < 32; ++i) key[i] = static_cast<std::uint8_t>(i);
    const Data nonce = Hex("000000000000004a00000000");
    Data text = Of("Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, "
                    "sunscreen would be it.");
    const Data plain = text;
    crypto::ChaCha20(key.data(), nonce.data(), 1, text.data(), text.size());
    Check(text == Hex("6e2e359a2568f98041ba0728dd0d6981e97e7aec1d4360c20a27afccfd9fae0bf91b65c5524733ab8f593dab"
                      "cd62b3571639d624e65152ab8f530c359f0861d807ca0dbf500d6a6156a38e088a22b65e52bc514d16ccf8068"
                      "18ce91ab77937365af90bbf74a35be6b40b8eedf2785e42874d"),
          "ChaCha20, RFC 8439 §2.4.2");
    crypto::ChaCha20(key.data(), nonce.data(), 1, text.data(), text.size());
    Check(text == plain, "ChaCha20 twice gives the text back");
    const Data a = Hex("0102030405"), b = Hex("0102030406");
    Check(crypto::Equal(a.data(), a.data(), 5) && !crypto::Equal(a.data(), b.data(), 5) && crypto::Equal(a.data(), b.data(), 4),
          "the constant-time compare");
}

// --- a keyboard: ikarosu's side of tide v2 (ikarosu_tide.c), on the test's clock

class Keyboard {
public:
    static constexpr std::uint32_t kLease = 3000, kBlock = 10000;
    static constexpr int kSlots = 4;

    bool unpair_one = true;  // v2.1's unpair (features 0x71: keys, take, paired, unpair); false: v2.0 (0x31)
    int unpair_fails = -1;   // unpair one answers this status (ikarosu: 1 when it can't write the slot)
    std::array<std::optional<std::array<std::uint8_t, 32>>, kSlots> slots;
    bool presence = false;  // the user holds A S D F
    bool held = false;
    std::uint8_t take = 0;
    int auths = 0, pairs = 0, unpairs = 0;

    // The keyboard's reply to a request on the vendor channel; nothing for one that isn't tide's.
    std::optional<Data> Handle(const Data& req, std::uint32_t now) {
        if (req.size() < 5 || req[0] != 0xAA || req[1] != 0xAA || req[2] != 0xF1) return std::nullopt;
        const std::uint8_t sub = req[3], len = req[4];
        const std::uint8_t* in = req.data() + 5;
        Data reply(64, 0);
        reply[0] = 0x55;
        reply[1] = 0x55;
        reply[2] = 0xF1;
        reply[4] = sub;
        std::uint8_t* out = reply.data() + 6;
        std::uint8_t st = 1, n = 0;
        if (5u + len > req.size() || len > 59) {
            reply[3] = 3;
            return reply;
        }
        Remaining(now);
        if (sub == 0x20 && len == 32) {
            ++pairs;
            st = Pair(in, out);
            n = st == 0 ? 1 : 0;
        } else if (sub == 0x21 && len == 0) {
            st = 5;
            if (presence) {
                st = 0;
                for (auto& s : slots) s.reset();
                EndSession();
            }
        } else if (sub == 0x01 && len == 18) {
            out[0] = 2;
            out[1] = unpair_one ? 1 : 0;
            out[2] = unpair_one ? 0x71 : 0x31;
            Put16(out + 3, kLease);
            n = 5;
            if (in[0] != 2) {
                st = 1;
            } else if (Blocked(now)) {
                st = 4;
            } else {
                for (int i = 0; i < 16; ++i) nk_[i] = static_cast<std::uint8_t>(0xA0 + nonces_ * 16 + i);
                ++nonces_;
                std::copy(in + 2, in + 18, nh_.begin());
                challenge_ = true;
                std::copy(nk_.begin(), nk_.end(), out + 5);
                std::copy(nh_.begin(), nh_.begin() + 4, out + 21);
                n = 25;
                st = 0;
            }
        } else if ((sub == 0x02 || (sub == 0x22 && unpair_one)) && len == 17) {
            // auth, unpair one: the same proof, another label
            ++(sub == 0x22 ? unpairs : auths);
            if (Blocked(now)) {
                st = 4;
            } else if (!challenge_) {
                st = 2;
            } else {
                challenge_ = false;
                st = 6;
                if (in[0] < kSlots && slots[in[0]]) {
                    const auto& k = *slots[in[0]];
                    const crypto::Digest tag = Mac(k, sub == 0x22 ? "tide-unpair" : "tide-auth");
                    if (crypto::Equal(tag.data(), in + 1, 16) && sub == 0x22 && unpair_fails >= 0) {
                        st = static_cast<std::uint8_t>(unpair_fails);
                    } else if (crypto::Equal(tag.data(), in + 1, 16) && sub == 0x22) {
                        EndSession();
                        slots[in[0]].reset();
                        st = 0;
                    } else if (crypto::Equal(tag.data(), in + 1, 16)) {
                        EndSession();
                        kmac_ = Mac(k, "tide-mac");
                        kenc_ = Mac(k, "tide-enc");
                        ctr_ = 0;
                        held = true;
                        until_ = now + kLease;
                        Put16(out, kLease);
                        n = 2;
                        st = 0;
                    }
                }
            }
        } else if (sub == 0x03 && len == 20) {
            const std::uint32_t ctr = Get32(in);
            if (!Active(now)) {
                st = 2;
            } else {
                Data msg = {0x03};
                msg.insert(msg.end(), in, in + 8);
                const crypto::Digest tag = crypto::Hmac(kmac_.data(), kmac_.size(), msg.data(), msg.size());
                if (!crypto::Equal(tag.data(), in + 8, 12) || ctr <= ctr_) {
                    st = 6;
                } else if (in[4] > 1 || (in[6] & ~1u) || (in[7] & 0x80)) {
                    st = 3;
                } else {
                    ctr_ = ctr;
                    take = in[7];
                    until_ = now + kLease;
                    out[0] = in[4];
                    out[1] = in[5];
                    out[2] = in[6];
                    out[3] = in[7];
                    Put16(out + 4, kLease);
                    Crypt('R', ctr, out, 6);
                    n = 6;
                    st = 0;
                }
            }
        }
        reply[3] = st;
        reply[5] = n;
        return reply;
    }

    // A language key went down or up: queued while a lease holds.
    void Key(std::uint8_t usage, bool down, std::uint8_t mods, std::uint32_t now) {
        if (!Active(now)) return;
        queue_.push_back({usage, static_cast<std::uint8_t>(down ? 1 : 0), mods, now});
    }

    // The next key event report, if any.
    std::optional<Data> Next(std::uint32_t now) {
        if (!Active(now)) {
            queue_.clear();
            seq_ = 0;
            return std::nullopt;
        }
        if (queue_.empty()) return std::nullopt;
        const Event e = queue_.front();
        queue_.pop_front();
        Data r(64, 0);
        r[0] = 0x55;
        r[1] = 0x55;
        r[2] = 0xF1;
        r[4] = 0x10;
        r[5] = 12;
        Put32(r.data() + 6, seq_);
        std::uint8_t* p = r.data() + 10;
        p[0] = e.usage;
        p[1] = e.edge;
        p[2] = e.mods;
        Put32(p + 3, e.time);
        p[7] = 0;
        Crypt('E', seq_, p, 8);
        ++seq_;
        return r;
    }

    // Another program's vendor request: the backstop (blocked for a while).
    void OtherCommand(std::uint32_t now) {
        EndSession();
        challenge_ = false;
        block_until_ = now + kBlock;
        blocked_ = true;
    }

    bool Active(std::uint32_t now) { return Remaining(now) > 0; }

private:
    struct Event {
        std::uint8_t usage, edge, mods;
        std::uint32_t time;
    };

    static void Put16(std::uint8_t* p, std::uint32_t v) {
        p[0] = static_cast<std::uint8_t>(v);
        p[1] = static_cast<std::uint8_t>(v >> 8);
    }
    static void Put32(std::uint8_t* p, std::uint32_t v) {
        Put16(p, v);
        Put16(p + 2, v >> 16);
    }
    static std::uint32_t Get32(const std::uint8_t* p) {
        return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
               static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
    }

    crypto::Digest Mac(const std::array<std::uint8_t, 32>& k, const std::string& label) const {
        Data msg(label.begin(), label.end());
        msg.insert(msg.end(), nk_.begin(), nk_.end());
        msg.insert(msg.end(), nh_.begin(), nh_.end());
        return crypto::Hmac(k.data(), k.size(), msg.data(), msg.size());
    }

    void Crypt(char dir, std::uint32_t n, std::uint8_t* p, size_t len) {
        std::uint8_t nonce[12] = {static_cast<std::uint8_t>(dir)};
        Put32(nonce + 4, n);
        crypto::ChaCha20(kenc_.data(), nonce, 0, p, len);
    }

    void EndSession() {
        held = false;
        take = 0;
        kmac_ = {};
        kenc_ = {};
        queue_.clear();
        seq_ = 0;
    }

    std::uint32_t Remaining(std::uint32_t now) {
        if (!held) return 0;
        const std::uint32_t left = until_ - now;
        if (left - 1u < kLease) return left;
        EndSession();
        return 0;
    }

    bool Blocked(std::uint32_t now) {
        if (blocked_ && block_until_ - now - 1u < kBlock) return true;
        blocked_ = false;
        return false;
    }

    std::uint8_t Pair(const std::uint8_t* key, std::uint8_t* slot) {
        if (std::all_of(key, key + 32, [](std::uint8_t b) { return b == 0; })) return 3;
        if (!presence) return 5;
        int free_slot = -1;
        for (int i = 0; i < kSlots; ++i) {
            if (!slots[i]) {
                if (free_slot < 0) free_slot = i;
            } else if (crypto::Equal(slots[i]->data(), key, 32)) {
                *slot = static_cast<std::uint8_t>(i);
                return 0;
            }
        }
        if (free_slot < 0) return 3;
        slots[free_slot].emplace();
        std::copy(key, key + 32, slots[free_slot]->begin());
        *slot = static_cast<std::uint8_t>(free_slot);
        return 0;
    }

    std::uint32_t until_ = 0;
    crypto::Digest kmac_{}, kenc_{};
    std::uint32_t ctr_ = 0;
    bool challenge_ = false;
    std::array<std::uint8_t, 16> nk_{}, nh_{};
    int nonces_ = 0;
    std::uint32_t block_until_ = 0;
    bool blocked_ = false;
    std::deque<Event> queue_;
    std::uint32_t seq_ = 0;
};

// Randomness the test can repeat: 01 02 03 …, on from where it stopped.
Random Counting() {
    auto next = std::make_shared<std::uint8_t>(1);
    return [next](std::uint8_t* out, size_t size) {
        for (size_t i = 0; i < size; ++i) out[i] = (*next)++;
    };
}

Translator FromFile(const char* file) {
    std::string why;
    bool denied = false;
    const auto t = Translator::Parse(ReadFile(std::string(BADA_ROOT) + file), &why, &denied);
    Check(t.has_value(), std::string("the repository's ") + file + " reads: " + why);
    return t.value_or(Translator{});
}

// The helper's loop, once: tick, send to the keyboard, hand its reply back, tick again, until
// nothing more goes. Returns the requests sent, by their sub-command byte.
struct Bench {
    Link& link;
    Keyboard& kb;
    Host host;
    std::vector<std::optional<Link::Key>> keys;
    // Replies the keyboard sent, which another program sees too.
    std::vector<Data> seen;
    const Translator::Conflict* conflict = nullptr;  // a conflicting program runs
    bool mute = false;                               // the keyboard answers nothing

    std::vector<int> Run(std::uint64_t now, int max = 10) {
        std::vector<int> sent;
        for (int i = 0; i < max; ++i) {
            const std::optional<Data> r = link.Tick(now, conflict, host);
            if (r && mute) {
                sent.push_back((*r)[3]);
                break;
            }
            if (!r) break;
            sent.push_back((*r)[3]);
            if (const std::optional<Data> reply = kb.Handle(*r, static_cast<std::uint32_t>(now))) {
                seen.push_back(*reply);
                link.Received(now, *reply);
            }
        }
        while (const std::optional<Data> e = kb.Next(static_cast<std::uint32_t>(now))) {
            seen.push_back(*e);
            keys.push_back(link.Received(now, *e));
        }
        return sent;
    }
    // Every 250 ms from `from` to `to`, as the helper's timer.
    void Hold(std::uint64_t from, std::uint64_t to) {
        for (std::uint64_t t = from; t <= to; t += 250) Run(t);
    }
};

void V2Translators() {
    const Translator v2 = FromFile("/tide/ikarosu.json");
    const Translator v1 = FromFile("/tide/ikarosu-v1.json");
    Check(v2.major == 2 && v2.slots == 4 && v2.pairing == "A S D F held 2 s, nothing else", "ikarosu's v2 translator");
    Check(v1.major == 1 && v1.status.count("no-session") && !v1.status.count("no-lease"), "major 1's no-lease reads as no-session");
    Check(v2.hello_send.Width("nh") == 16 && v2.hello_reply.Width("len") == 1, "byte counts, and {len} read as a field");
    Check(v2.Hello(Data(16, 7)) == [] {
              Data b = {0xAA, 0xAA, 0xF1, 0x01, 0x12, 2, 0};
              b.resize(23, 7);
              b.resize(64, 0);
              return b;
          }(),
          "the v2 hello, with Nh");
    Check(v2.Hello().empty(), "no v2 hello without Nh");
    Check(v2.Sends().size() == 6 && v2.unpair_send, "six send templates in major 2, unpair's too");
    Check(v2.Unpair(2, Data(16, 0xEE)) == [] {
              Data b = {0xAA, 0xAA, 0xF1, 0x22, 0x11, 2};
              b.resize(22, 0xEE);
              b.resize(64, 0);
              return b;
          }(),
          "unpair: the slot and the tag");
    Check(v2.Read(Hex("5555F1002200")).kind == Incoming::Kind::kUnpair &&
              v2.Read(Hex("5555F1002100")).kind == Incoming::Kind::kUnpairAll,
          "an unpair reply isn't unpair_all's");

    const std::string text = ReadFile(std::string(BADA_ROOT) + "/tide/ikarosu.json");
    std::string why;
    bool denied = false;
    // §10 covers every send template.
    for (const auto& [from, name] : std::vector<std::pair<std::string, std::string>>{
             {"AA AA F1 20 20 {key:32}", "pair"},
             {"AA AA F1 21 00", "unpair_all"},
             {"AA AA F1 22 11 {slot} {tag:16}", "unpair"},
             {"AA AA F1 02 11 {slot} {tag:16}", "auth"}}) {
        std::string bad = text;
        bad.replace(bad.find(from), 8, "AA AA E3");
        Check(!Translator::Parse(bad, &why, &denied).has_value() && denied && why == name,
              "a " + name + " that begins like a firmware update is refused");
    }
    std::string bad = text;
    bad.replace(bad.find("{tag:12}"), 8, "{tag:16}");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && !denied && why == "state.send needs {tag} of 12 bytes",
          "a field of the wrong width: " + why);
    bad = text;
    bad.replace(bad.find("{nh:16}"), 7, "{nonce:16}");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && why == "hello.send needs {nh} of 16 bytes",
          "a field bada doesn't fill in a send: " + why);
    bad = text;
    bad.replace(bad.find("\"auth\""), 6, "\"auth_\"");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && why == "auth is missing", "major 2 needs auth");
    bad = text;
    bad.replace(bad.find("\"auth-failed\": 6"), 16, "\"other\": 6");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && why == "values.status.auth-failed is missing",
          "major 2 needs its statuses");
    bad = text;
    bad.replace(bad.find("22 11 {slot} {tag:16}"), 21, "22 11 {slot} {tag:12}");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && why == "unpair.send needs {tag} of 16 bytes",
          "unpair's fields: " + why);
    // unpair is optional on major 2, and major 2's only.
    bad = text;
    const size_t cut = bad.find("  \"unpair\": {");
    bad.erase(cut, bad.find("\"hello\"") - cut);
    const auto without = Translator::Parse(bad, &why, &denied);
    Check(without && !without->unpair_send && without->Sends().size() == 5 && without->Unpair(0, Data(16, 0)).empty(),
          "a translator without unpair: " + why);
    bad = ReadFile(std::string(BADA_ROOT) + "/tide/ikarosu-v1.json");
    bad.insert(bad.rfind('}'),
               ", \"unpair\": {\"send\": \"AA AA F1 22 11 {slot} {tag:16}\", \"reply\": \"55 55 F1 {status} 22 {len}\"}");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && why == "unpair is only for tide major 2",
          "unpair on major 1 is refused: " + why);
    bad = text;
    bad.replace(bad.find("paired-hmac"), 11, "paired-hmax");
    Check(!Translator::Parse(bad, &why, &denied).has_value(), "an unknown scheme is refused");
    bad = text;
    bad.replace(bad.find("\"ikarosu\""), 9, "\"../x\"");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && why == "id isn't a slug", "an id that isn't a slug");
    const auto t = Template::Parse("55 {nk:16} {len} {x:99}");
    Check(t && t->Width("nk") == 16 && t->Width("x") == 99, "byte counts up to 99");
    Check(!Template::Parse("{x:0}") && !Template::Parse("{x:100}") && !Template::Parse("{x:07}"), "bad byte counts");
    std::map<std::string, Data> raw;
    const auto f = Template::Parse("55 {a:2} {b:le16}")->Decode(Hex("55 0102 0304"), &raw);
    Check(f && raw["a"] == Hex("0102") && f->at("b") == 0x0403, "bytes as they are, numbers little-endian");
}

void V2Session() {
    Keyboard kb;
    Link link({FromFile("/tide/ikarosu.json")}, Counting());
    Bench bench{link, kb, {}, {}, {}};
    bench.host.take = {"Convert", "NonConvert"};
    std::uint64_t now = 1000;

    // No key: nothing is sent (§4).
    Check(bench.Run(now).empty() && link.phase() == Link::Phase::kUnpaired, "no key: unpaired, nothing sent");
    Check(json::Write(link.Published()).find("\"paired\":false") != std::string::npos, "published unpaired");

    // §3: pair; presence-needed until the user holds A S D F, the request again every 500 ms.
    Check(link.Pair("ikarosu", now), "pairing starts");
    Check(!link.Pair("ikarosu", now), "one at a time");
    Check(link.phase() == Link::Phase::kPairing, "pairing");
    Check(bench.Run(now) == std::vector<int>{0x20}, "pair sent");
    Check(bench.Run(now + 250).empty(), "not again within 500 ms");
    Check(bench.Run(now + 500) == std::vector<int>{0x20}, "again after 500 ms");
    kb.presence = true;
    // §3, §4: ok, and a session starts at once: hello, auth, state.
    const std::vector<int> paired_run = bench.Run(now + 1000);
    const auto outcome = link.TakeOutcome();
    Check(outcome && outcome->kind == Link::Outcome::Kind::kPaired && outcome->slot == 0, "paired, in slot 0");
    auto changes = link.TakeKeyChanges();
    Check(changes.size() == 1 && changes[0].pairing && changes[0].pairing->slot == 0 &&
              kb.slots[0] && *kb.slots[0] == changes[0].pairing->key,
          "the key to keep is the keyboard's slot 0");
    kb.presence = false;
    const Pairing key = *changes[0].pairing;

    // §4: hello, auth, state; held once the state's reply decrypted right.
    now = 2000;
    Check(paired_run == std::vector<int>({0x20, 0x01, 0x02, 0x03}), "pair, then hello, auth, state");
    std::vector<int> sent;
    Check(link.phase() == Link::Phase::kHeld && kb.held && kb.take == (2 | 4), "held, taking 無変換 and 変換");
    const std::string published = json::Write(link.Published());
    Check(published.find("\"state\":\"held\"") != std::string::npos && published.find("\"version\":\"2.1\"") != std::string::npos &&
              published.find("\"paired\":true") != std::string::npos &&
              published.find("\"features\":[\"keys\",\"paired\",\"take\",\"unpair\"]") != std::string::npos,
          "published held: " + published);
    Check(bench.Run(now + 250).empty(), "no renewal within a third of the lease");
    Check(bench.Run(now + 1000) == std::vector<int>{0x03}, "a renewal after a second");
    bench.host.mode = Mode::kHenkan;
    Check(bench.Run(now + 1100) == std::vector<int>{0x03}, "a change goes at once");

    // Keys: decrypted, and run if taken.
    kb.Key(0x8A, true, 0x02, static_cast<std::uint32_t>(now + 1200));
    kb.Key(0x8A, false, 0, static_cast<std::uint32_t>(now + 1210));
    kb.Key(0x88, true, 0, static_cast<std::uint32_t>(now + 1220));
    bench.keys.clear();
    bench.seen.clear();
    bench.Run(now + 1250);
    Check(bench.keys.size() == 3 && bench.keys[0] && bench.keys[0]->code == "Convert" && bench.keys[0]->down &&
              bench.keys[0]->mods.shift && bench.keys[1] && !bench.keys[1]->down && !bench.keys[2],
          "変換 down with Shift and up; カタカナ isn't taken");
    // §4: a recorded event can't be replayed.
    Check(!link.Received(now + 1260, bench.seen[0]), "a replayed event is ignored");
    // A key event made without Kenc decrypts to nothing bada knows (or to another key): ignored
    // here, where its plaintext usage isn't one of the seven.
    Data forged = bench.seen[2];
    forged[6] = 9;  // a seq above the last
    forged[10] ^= 0x55;
    Check(!link.Received(now + 1270, forged), "an event that decrypts to no key is ignored");

    // §4: a state reply that is someone else's (it doesn't decrypt to what bada sent) is ignored.
    bench.host.mode = Mode::kMuhenkan;
    const auto r = link.Tick(now + 1300, nullptr, bench.host);
    Check(r && (*r)[3] == 0x03, "a state sent");
    Data foreign = Hex("5555F100030601020304050600");
    foreign.resize(64, 0);
    link.Received(now + 1310, foreign);
    const auto reply = kb.Handle(*r, static_cast<std::uint32_t>(now + 1320));
    link.Received(now + 1320, *reply);
    Check(link.phase() == Link::Phase::kHeld, "still held: the foreign reply was ignored, ours used");
    // A reply to nothing outstanding is ignored too: replaying ours.
    link.Received(now + 1330, *reply);
    // The keyboard refuses a replayed request: its counter didn't increase.
    const auto replayed = kb.Handle(*r, static_cast<std::uint32_t>(now + 1340));
    Check(replayed && (*replayed)[3] == 6, "a replayed state: auth-failed from the keyboard");

    // §4: auth-failed to state (another harness authenticated): start again.
    const auto r2 = link.Tick(now + 2400, nullptr, bench.host);
    Check(r2 && (*r2)[3] == 0x03, "a renewal");
    Data failed = Hex("5555F106030000");
    failed.resize(64, 0);
    link.Received(now + 2410, failed);
    Check(link.phase() == Link::Phase::kConnecting, "auth-failed to state: connecting again");
    sent = bench.Run(now + 2420);
    Check(sent == std::vector<int>({0x01, 0x02, 0x03}) && link.phase() == Link::Phase::kHeld, "a new session");

    // §4: a hello reply that echoes someone else's challenge is ignored, and the auth that its
    // challenge spoils is tried again with the same slot.
    now = 6000;
    link.SetPairing("ikarosu", key);  // starts again
    auto hello = link.Tick(now, nullptr, bench.host);
    Check(hello && (*hello)[3] == 0x01, "hello");
    auto ours = kb.Handle(*hello, static_cast<std::uint32_t>(now));
    Data theirs_hello = *hello;
    for (int i = 7; i < 23; ++i) theirs_hello[i] = 0xEE;
    auto theirs = kb.Handle(theirs_hello, static_cast<std::uint32_t>(now + 5));
    link.Received(now + 6, *theirs);
    Check(link.phase() == Link::Phase::kConnecting && !link.Tick(now + 7, nullptr, bench.host),
          "a hello reply to someone else's challenge is ignored");
    link.Received(now + 8, *ours);
    auto auth = link.Tick(now + 9, nullptr, bench.host);
    Check(auth && (*auth)[3] == 0x02 && (*auth)[5] == 0, "auth, slot 0");
    link.Received(now + 10, *kb.Handle(*auth, static_cast<std::uint32_t>(now + 10)));
    sent = bench.Run(now + 11);
    Check(sent == std::vector<int>({0x01, 0x02, 0x03}) && link.phase() == Link::Phase::kHeld,
          "the challenge was replaced: hello again, the same slot, held");

    // Authenticated, but not held until a state's reply decrypted right: no key event is used.
    now = 7000;
    link.SetPairing("ikarosu", key);
    for (int sub : {0x01, 0x02}) {
        const auto req = link.Tick(now, nullptr, bench.host);
        Check(req && (*req)[3] == sub, "hello, then auth, by hand");
        link.Received(now, *kb.Handle(*req, static_cast<std::uint32_t>(now)));
    }
    kb.Key(0x8A, true, 0, static_cast<std::uint32_t>(now));
    const auto early = kb.Next(static_cast<std::uint32_t>(now));
    Check(early && !link.Received(now, *early) && link.phase() == Link::Phase::kConnecting,
          "no key event before the first verified state");
    bench.Run(now);
    Check(link.phase() == Link::Phase::kHeld, "then held");

    // §5: two seconds of silence: the renewals stop.
    now = 9000;
    Check(!link.Tick(now + 2100, nullptr, bench.host) && link.phase() == Link::Phase::kConnecting && link.take().empty(),
          "a quiet keyboard: connecting, nothing taken");
    bench.Run(now + 3200);
    Check(link.phase() == Link::Phase::kHeld, "held again");

    // §5: blocked: hello waits retry_ms.
    now = 20000;
    kb.OtherCommand(static_cast<std::uint32_t>(now));
    link.SetPairing("ikarosu", key);
    bench.Run(now);
    Check(link.phase() == Link::Phase::kBlocked, "blocked");
    Check(bench.Run(now + 9000).empty(), "no hello while blocked");
    Check(bench.Run(now + 10100) == std::vector<int>({0x01, 0x02, 0x03}) && link.phase() == Link::Phase::kHeld,
          "hello after retry_ms, held");

    // A wrong slot stored: the other slots are tried, one hello each, and the right one kept.
    now = 40000;
    Pairing moved = key;
    moved.slot = 2;
    link.SetPairing("ikarosu", moved);
    bench.Hold(now, now + 3000);
    changes = link.TakeKeyChanges();
    Check(link.phase() == Link::Phase::kHeld && changes.size() == 1 && changes[0].pairing &&
              changes[0].pairing->slot == 0,
          "slot 2 failed, slot 0 held, and kept");

    // §4: the keyboard's pairings erased: every slot fails, and the link is unpaired.
    now = 50000;
    kb.slots = {};
    link.SetPairing("ikarosu", key);
    kb.auths = 0;
    bench.Hold(now, now + 6000);
    Check(link.phase() == Link::Phase::kUnpaired && kb.auths == 4, "auth-failed in all four slots: unpaired");
    Check(bench.Run(now + 70000).empty(), "unpaired: nothing more is sent");
    Check(json::Write(link.Published()).find("\"state\":\"unpaired\",") != std::string::npos &&
              json::Write(link.Published()).find("\"paired\":false") != std::string::npos,
          "published unpaired, and not paired: the keyboard doesn't know the key");
}

void V2Pairing() {
    Keyboard kb;
    Link link({FromFile("/tide/ikarosu.json")}, Counting());
    Bench bench{link, kb, {}, {}, {}};
    // Every slot used: bad-value, and Erase all pairings frees them.
    for (auto& s : kb.slots) s.emplace().fill(0x77);
    kb.presence = true;
    link.Pair("ikarosu", 0);
    bench.Run(0);
    auto outcome = link.TakeOutcome();
    Check(outcome && outcome->kind == Link::Outcome::Kind::kFull && link.TakeKeyChanges().empty(), "pairing full");
    Check(!link.Busy(), "pairing ended");

    // Erase all pairings: presence-needed, then ok; bada drops its own key.
    kb.presence = false;
    link.SetPairing("ikarosu", Pairing{1, {}});
    link.UnpairAll("ikarosu", 1000);
    bench.Hold(1000, 3000);
    Check(link.Busy() && link.phase() == Link::Phase::kPairing, "waiting for the confirmation");
    kb.presence = true;
    bench.Hold(3250, 3500);
    outcome = link.TakeOutcome();
    auto changes = link.TakeKeyChanges();
    Check(outcome && outcome->kind == Link::Outcome::Kind::kErased && outcome->erase, "erased");
    Check(changes.size() == 1 && !changes[0].pairing && !link.Paired("ikarosu"), "and bada's key dropped");
    Check(std::none_of(kb.slots.begin(), kb.slots.end(), [](const auto& s) { return s.has_value(); }), "the keyboard's slots are free");
    Check(link.phase() == Link::Phase::kUnpaired, "unpaired");

    // Not confirmed within 60 s.
    kb.presence = false;
    link.Pair("ikarosu", 10000);
    kb.pairs = 0;
    bench.Hold(10000, 70250);
    outcome = link.TakeOutcome();
    Check(outcome && outcome->kind == Link::Outcome::Kind::kTimeout && kb.pairs == 120, "a timeout after 60 s, sent every 500 ms");
    Check(link.TakeKeyChanges().empty() && !link.Paired("ikarosu"), "nothing kept");

    // Cancel.
    link.Pair("ikarosu", 80000);
    link.Cancel();
    outcome = link.TakeOutcome();
    Check(outcome && outcome->kind == Link::Outcome::Kind::kCancelled && !link.Busy(), "cancelled");

    // Blocked: the keyboard refuses tide now (ikarosu in ANSI mode, or on Bluetooth).
    Data blocked = Hex("5555F104200000");
    blocked.resize(64, 0);
    link.Pair("ikarosu", 91000);
    Check(link.Tick(91000, nullptr, {}).has_value(), "pair sent");
    link.Received(91010, blocked);
    outcome = link.TakeOutcome();
    Check(outcome && outcome->kind == Link::Outcome::Kind::kBlocked, "pairing blocked");

    // Pair only a major-2 translator of this link, and only with randomness.
    Check(!link.Pair("other", 0), "not this link's");
    Link without({FromFile("/tide/ikarosu.json")}, Random{});
    Check(!without.Pair("ikarosu", 0), "no randomness, no pairing");
    Link v1(FromFile("/tide/ikarosu-v1.json"));
    Check(!v1.Pair("ikarosu-v1", 0), "major 1 doesn't pair");
}

// Forget this keyboard (§3): unpair frees the slot, so pairing again takes the same one.
void V2Forget() {
    std::array<std::uint8_t, 32> k{}, other{};
    k.fill(0x42);
    other.fill(9);
    {
        Keyboard kb;
        Link link({FromFile("/tide/ikarosu.json")}, Counting());
        Bench bench{link, kb, {}, {}, {}};
        kb.slots[0] = other;
        kb.slots[1] = k;
        link.SetPairing("ikarosu", Pairing{1, k});
        bench.Hold(0, 500);
        Check(link.phase() == Link::Phase::kHeld, "forget: held before");
        link.Forget("ikarosu", 1000);
        Check(link.Paired("ikarosu") && link.Forgetting() && !link.Busy(), "forget: the key stays until the keyboard answers");
        const std::vector<int> sent = bench.Run(1000);
        Check(sent == std::vector<int>({0x01, 0x22}), "forget: hello, then unpair");
        const auto f = link.TakeForgotten();
        Check(f && f->how == Link::Forgotten::How::kFreed && !link.Paired("ikarosu") && !link.Forgetting() && kb.unpairs == 1 &&
                  !kb.slots[1] && kb.slots[0] == other,
              "forget: slot 1 only is freed, the key dropped (" + link.TakeNote() + ")");
        Check(link.TakeKeyChanges().empty(), "forget: the helper deletes the key's file on TakeForgotten");
        Check(bench.Run(1250).empty() && link.phase() == Link::Phase::kUnpaired, "forget: unpaired after");
        kb.presence = true;
        Check(link.Pair("ikarosu", 2000), "forget: pairing again starts");
        bench.Run(2000);
        const auto outcome = link.TakeOutcome();
        Check(outcome && outcome->kind == Link::Outcome::Kind::kPaired && outcome->slot == 1,
              "forget: pairing again takes slot 1");
    }
    {
        // A v2.0 keyboard has no unpair one: freeing is impossible, so the key is dropped, the slot kept.
        Keyboard kb;
        kb.unpair_one = false;
        Link link({FromFile("/tide/ikarosu.json")}, Counting());
        Bench bench{link, kb, {}, {}, {}};
        kb.slots[2] = k;
        link.SetPairing("ikarosu", Pairing{2, k});
        bench.Hold(0, 500);
        Check(link.phase() == Link::Phase::kHeld, "forget, v2.0: held before");
        link.Forget("ikarosu", 1000);
        Check(bench.Run(1000) == std::vector<int>{0x01}, "forget, v2.0: hello only");
        const auto f = link.TakeForgotten();
        Check(f && f->how == Link::Forgotten::How::kImpossible && !link.Paired("ikarosu") && kb.slots[2] == k && kb.unpairs == 0,
              "forget, v2.0: impossible: key dropped, slot kept, no unpair");
    }
    {
        // No answer: the forget waits through §5's retries; the key is never dropped on a clock.
        Keyboard kb;
        Link link({FromFile("/tide/ikarosu.json")}, Counting());
        Bench bench{link, kb, {}, {}, {}};
        bench.mute = true;
        kb.slots[0] = k;
        link.SetPairing("ikarosu", Pairing{0, k});
        link.Forget("ikarosu", 0);
        bench.Hold(0, 30000);
        const auto w = link.Waiting();
        Check(link.Paired("ikarosu") && link.Forgetting() && !link.TakeForgotten() && w &&
                  w->kind == Link::ForgetWait::Kind::kSilent,
              "forget, no answer: the key is kept, silent");
        bench.mute = false;
        bench.Hold(30250, 70000);
        const auto f = link.TakeForgotten();
        Check(f && f->how == Link::Forgotten::How::kFreed && !kb.slots[0], "forget, no answer: freed once the keyboard answers");
    }
    {
        // A conflicting program: nothing is sent, the key kept; once it quits, freed.
        const Translator v2 = FromFile("/tide/ikarosu.json");
        Keyboard kb;
        Link link({v2}, Counting());
        Bench bench{link, kb, {}, {}, {}};
        kb.slots[3] = k;
        link.SetPairing("ikarosu", Pairing{3, k});
        bench.Hold(0, 500);
        bench.conflict = &v2.conflicts[0];
        bench.Hold(750, 1000);
        link.Forget("ikarosu", 1000);
        const int unpairs = kb.unpairs, auths = kb.auths;
        bench.Hold(1250, 120000);
        const auto w = link.Waiting();
        Check(kb.unpairs == unpairs && kb.auths == auths && link.Paired("ikarosu") && w &&
                  w->kind == Link::ForgetWait::Kind::kConflict && w->detail == "HHKB Keymap Tool",
              "forget, conflict: nothing sent, the key kept, the program named");
        Check(!link.Pair("ikarosu", 120000), "forget: no pairing while it is pending");
        bench.conflict = nullptr;
        bench.Hold(120250, 121500);
        const auto f = link.TakeForgotten();
        Check(f && f->how == Link::Forgotten::How::kFreed && !kb.slots[3] && !link.Paired("ikarosu"),
              "forget, conflict: freed once the program quit");
    }
    {
        // Cancelled while it waits: the key is used again, the session comes back.
        const Translator v2 = FromFile("/tide/ikarosu.json");
        Keyboard kb;
        Link link({v2}, Counting());
        Bench bench{link, kb, {}, {}, {}};
        kb.slots[0] = k;
        link.SetPairing("ikarosu", Pairing{0, k});
        bench.conflict = &v2.conflicts[0];
        link.Forget("ikarosu", 0);
        bench.Hold(0, 1000);
        Check(link.phase() == Link::Phase::kConflict && link.take().empty(), "forget, cancel: pending, nothing taken");
        link.CancelForget();
        bench.conflict = nullptr;
        bench.Hold(1250, 2500);
        Check(link.phase() == Link::Phase::kHeld && link.Paired("ikarosu") && !link.Forgetting() && !link.TakeForgotten() &&
                  kb.slots[0] && !link.Waiting(),
              "forget, cancel: the key kept, held again");
    }
    {
        // blocked: it waits; erasing every pairing may run, and ends the forget.
        Keyboard kb;
        Link link({FromFile("/tide/ikarosu.json")}, Counting());
        Bench bench{link, kb, {}, {}, {}};
        kb.slots[0] = k;
        link.SetPairing("ikarosu", Pairing{0, k});
        bench.Hold(0, 500);
        kb.OtherCommand(600);
        link.Forget("ikarosu", 750);
        bench.Hold(750, 2500);
        const auto w = link.Waiting();
        Check(w && w->kind == Link::ForgetWait::Kind::kBlocked && link.Paired("ikarosu"), "forget, blocked: it waits, the key kept");
        kb.presence = true;
        Check(link.UnpairAll("ikarosu", 2600), "forget: an erase may run");
        const auto p = link.Waiting();
        Check(p && p->kind == Link::ForgetWait::Kind::kPairing, "forget: the erase goes first");
        bench.Hold(2750, 4000);
        const auto f = link.TakeForgotten();
        Check(f && f->how == Link::Forgotten::How::kFreed && !link.Forgetting() && !link.Paired("ikarosu"),
              "forget: erasing every pairing ends it");
    }
    {
        // An error answer (the keyboard couldn't write the slot): pending, again a minute later.
        Keyboard kb;
        Link link({FromFile("/tide/ikarosu.json")}, Counting());
        Bench bench{link, kb, {}, {}, {}};
        kb.slots[1] = k;
        kb.unpair_fails = 1;
        link.SetPairing("ikarosu", Pairing{1, k});
        link.Forget("ikarosu", 0);
        bench.Hold(0, 30000);
        const auto w = link.Waiting();
        Check(w && w->kind == Link::ForgetWait::Kind::kAnswered && w->detail == "unsupported" && link.Paired("ikarosu") &&
                  kb.unpairs == 1,
              "forget, an error answer: the key kept, the status named");
        kb.unpair_fails = -1;
        bench.Hold(30250, 61000);
        const auto f = link.TakeForgotten();
        Check(f && f->how == Link::Forgotten::How::kFreed && !kb.slots[1], "forget, an error answer: freed when tried again");
    }
    {
        // No slot holds the key: each is tried, then the key goes, with nothing to free.
        Keyboard kb;
        Link link({FromFile("/tide/ikarosu.json")}, Counting());
        Bench bench{link, kb, {}, {}, {}};
        link.SetPairing("ikarosu", Pairing{2, k});
        link.Forget("ikarosu", 0);
        bench.Hold(0, 5000);
        const auto f = link.TakeForgotten();
        Check(f && f->how == Link::Forgotten::How::kNotHeld && !link.Paired("ikarosu") && kb.unpairs == 4,
              "forget, no slot holds the key: each tried once, then dropped (" + std::to_string(kb.unpairs) + ")");
    }
    {
        // The same key again from the helper changes nothing; none ends it here.
        Keyboard kb;
        Link link({FromFile("/tide/ikarosu.json")}, Counting());
        link.SetPairing("ikarosu", Pairing{0, k});
        link.Forget("ikarosu", 0);
        link.SetPairing("ikarosu", Pairing{0, k});
        Check(link.Paired("ikarosu") && link.Forgetting(), "forget: the same key again changes nothing");
        link.SetPairing("ikarosu", std::nullopt);
        Check(!link.Paired("ikarosu") && !link.Forgetting() && !link.TakeForgotten(),
              "forget: the key removed elsewhere: nothing left to forget here");
        // A translator without unpair: the key goes at once.
        std::string text = ReadFile(std::string(BADA_ROOT) + "/tide/ikarosu.json"), why;
        bool denied = false;
        const size_t cut = text.find("  \"unpair\": {");
        text.erase(cut, text.find("\"hello\"") - cut);
        Link old({*Translator::Parse(text, &why, &denied)}, Counting());
        old.SetPairing("ikarosu", Pairing{0, k});
        old.Forget("ikarosu", 0);
        const auto f = old.TakeForgotten();
        Check(f && f->how == Link::Forgotten::How::kImpossible && !old.Paired("ikarosu"),
              "forget, no unpair in the translator: dropped at once");
    }
}

void V2Group() {
    const Translator v2 = FromFile("/tide/ikarosu.json");
    const Translator v1 = FromFile("/tide/ikarosu-v1.json");
    Host host;
    // §5: one link for the two; without the v2 key, v1 first.
    Link link({v1, v2}, Counting());
    Check(link.translators()[0].major == 2, "the highest major first");
    auto r = link.Tick(0, nullptr, host);
    Check(r && (*r)[4] == 0x02 && link.translator().id == "ikarosu-v1", "no key: v1's hello");

    // With the key: v2 first; a v1 keyboard answers unsupported; then v1.
    link.SetPairing("ikarosu", Pairing{0, {}});
    r = link.Tick(100, nullptr, host);
    Check(r && (*r)[4] == 0x12 && link.translator().id == "ikarosu", "with the key: v2's hello");
    Data unsupported = Hex("5555F1010106010011B80B");
    unsupported.resize(64, 0);
    link.Received(150, unsupported);
    Check(link.translator().id == "ikarosu-v1" && link.phase() == Link::Phase::kConnecting, "unsupported: the next translator");
    r = link.Tick(160, nullptr, host);
    Check(r && *r == v1.Hello(), "v1's hello");
    Data ok = Hex("5555F1000106010011B80B");
    ok.resize(64, 0);
    link.Received(200, ok);
    Check(link.phase() == Link::Phase::kHeld && json::Write(link.Published()).find("\"translator\":\"ikarosu-v1\"") != std::string::npos &&
              json::Write(link.Published()).find("\"paired\":true") != std::string::npos,
          "held with v1, and paired for v2");

    // §5: v2 left out for want of a key, and v1 unsupported (a v2 keyboard's short reply to a v1
    // hello): unpaired, and v1 tried again in a minute.
    Link keyless({v1, v2}, Counting());
    r = keyless.Tick(0, nullptr, host);
    Check(r && *r == v1.Hello(), "no key: v1's hello");
    Data short_unsupported = Hex("5555F10101050200318813");
    short_unsupported.resize(64, 0);
    keyless.Received(10, short_unsupported);
    Check(keyless.phase() == Link::Phase::kUnpaired, "unsupported by v1, v2 without a key: unpaired");
    Check(!keyless.Tick(59000, nullptr, host), "nothing within a minute");
    r = keyless.Tick(60010, nullptr, host);
    Check(r && *r == v1.Hello() && keyless.phase() == Link::Phase::kConnecting, "v1 again after a minute");

    // Unsupported by every translator: tried again in a minute, from the top; never given up.
    Link alone({v2}, Counting());
    alone.SetPairing("ikarosu", Pairing{0, {}});
    r = alone.Tick(0, nullptr, host);
    alone.Received(10, unsupported);
    Check(alone.phase() == Link::Phase::kUnsupported, "unsupported");
    Check(!alone.Tick(59000, nullptr, host), "nothing within a minute");
    r = alone.Tick(60010, nullptr, host);
    Check(r && (*r)[3] == 0x01 && alone.phase() == Link::Phase::kConnecting, "hello again after a minute");

    // A reply nobody asked for is ignored (§4): a hello reply long after the hello.
    Link late({v1}, {});
    late.Tick(0, nullptr, host);
    late.Received(1500, ok);
    Check(late.phase() == Link::Phase::kConnecting, "a reply more than a second late is ignored");

    // A conflict ends a pairing.
    Keyboard kb;
    Link pairing({v2}, Counting());
    pairing.Pair("ikarosu", 0);
    pairing.Tick(0, &v2.conflicts[0], host);
    const auto outcome = pairing.TakeOutcome();
    Check(outcome && outcome->kind == Link::Outcome::Kind::kConflict && outcome->detail == "HHKB Keymap Tool" &&
              pairing.phase() == Link::Phase::kConflict,
          "a conflict ends a pairing");
    Check(pairing.Conflicting({"hhkbkeymaptool.exe"}) == &pairing.translators()[0].conflicts[0], "the group's conflicts");
}

void Commands() {
    using ipc::Command;
    for (Command c : {Command::kPair, Command::kUnpairAll, Command::kForget, Command::kCancelForget}) {
        Check(ipc::UnpackCommand(ipc::PackCommand(c)) == c, "a command word");
    }
    Check(!ipc::UnpackCommand(0x12345601) && !ipc::UnpackCommand(ipc::kCommandTag | 9), "not a command");
}

}  // namespace

int main() {
    Templates();
    Translators();
    Lease();
    Ipc();
    Crypto();
    V2Translators();
    V2Session();
    V2Pairing();
    V2Forget();
    V2Group();
    Commands();
    return test::Finish("bada_tide_tests");
}
