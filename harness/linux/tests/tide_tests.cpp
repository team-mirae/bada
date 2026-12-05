// bada-tide on Linux (docs/bada-tide-v2.md): the core (src/core/tide.h): the translators in the
// repository, templates, the deny list (§10), the cryptography against its standards' vectors, the
// open lease of major 1 (§5) on a clock of the test's own with reports made by hand, the paired
// sessions and pairing of major 2 (§3, §4) against a keyboard of the test's own (ikarosu's
// keyboard side, ikarosu_tide.c, ported), the report descriptor and the keys; the pairing keys'
// files (src/common/tide_keys.h); then the hub (src/common/tide_hub.h) on a /sys/class/hidraw and
// a /dev of the test's own, where the keyboard is a pseudo-terminal the test answers on.
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <deque>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "check.h"
#include "json.h"
#include "keys.h"
#include "tide.h"
#include "tide_crypto.h"
#include "tide_hub.h"
#include "tide_keys.h"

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

std::vector<std::uint8_t> Report(std::initializer_list<int> list, size_t size = 64) {
    std::vector<std::uint8_t> out;
    for (int b : list) out.push_back(static_cast<std::uint8_t>(b));
    out.resize(size, 0);
    return out;
}

// The ikarosu translator as its repository publishes it, with a Linux conflict.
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
                "match": {"macos": {"bundle_id": ["jp.co.pfu.hhkb-keymap-tool"]}, "linux": {"process": ["hhkb-keymap-tool"]}}}]})";

void Templates() {
    const auto t = Template::Parse("AA AA F1 {status} {lease_ms:le16} {x:be16}");
    Check(t.has_value(), "a template parses");
    CheckEq(t->LiteralPrefix(), "AA AA F1", "its literal prefix");
    const auto r = t->Encode({{"status", 4}, {"lease_ms", 3000}, {"x", 0x1234}}, 10);
    Check(r && *r == std::vector<std::uint8_t>({0xAA, 0xAA, 0xF1, 4, 0xB8, 0x0B, 0x12, 0x34, 0, 0}), "encode, padded");
    const auto f = t->Decode(*r);
    Check(f && f->at("lease_ms") == 3000 && f->at("x") == 0x1234 && f->at("status") == 4, "decode");
    Check(!t->Decode(Report({0xAA, 0xAB})).has_value(), "a literal byte that differs: no match");
    Check(!t->Encode({{"status", 1}}, 10).has_value(), "a missing field: nothing");
    Check(!t->Encode({{"status", 1}, {"lease_ms", 1}, {"x", 1}}, 4).has_value(), "too long: nothing");
    Check(!Template::Parse("AA {x:le24}").has_value(), "an unknown width is refused");
    Check(!Template::Parse("AAA").has_value(), "a byte of three digits is refused");
    Check(!Template::Parse("").has_value(), "an empty template is refused");
}

void Translators() {
    std::string why;
    bool denied = false;
    for (const char* file : {"/tide/dmk-hhkb-hybrid.json", "/tide/ikarosu.json", "/tide/ikarosu-v1.json"}) {
        const auto t = Translator::Parse(ReadFile(std::string(BADA_ROOT) + file), &why, &denied);
        Check(t.has_value(), std::string("the repository's ") + file + " reads: " + why);
    }
    const auto t = Translator::Parse(kIkarosu, &why, &denied);
    Check(t.has_value(), "ikarosu's translator reads: " + why);
    Check(t->match.vendor_id == 0x04FE && t->match.product_id == 0x22 && t->match.usage_page == 0xFF00 &&
              t->match.usage == 1 && t->match.report_size == 64,
          "its match");
    Check(t->conflicts.size() == 1 && t->conflicts[0].processes == std::vector<std::string>{"hhkb-keymap-tool"},
          "its Linux conflict");
    Check(t->Running({"fcitx5", "hhkb-keymap-tool"}) == &t->conflicts[0], "a running conflict is found");
    Check(t->Running({"fcitx5", "HHKB-Keymap-Tool"}) == nullptr, "names are matched as they are");
    Check(t->Running({"fcitx5"}) == nullptr, "no conflict running");
    const auto repo = Translator::Parse(ReadFile(std::string(BADA_ROOT) + "/tide/ikarosu.json"), &why, &denied);
    Check(repo && repo->conflicts.size() == 1 && repo->conflicts[0].processes.empty(),
          "the repository's ikarosu has no Linux program to pause for (PFU's tool has no Linux version)");
    Check(t->Hello() == Report({0xAA, 0xAA, 0xF1, 0x01, 0x02, 1, 0}), "hello");
    Host host;
    host.mode = Mode::kHenkan;
    host.profile = 1;
    host.caps = true;
    Check(t->State(host, {"Convert", "NonConvert"}) == Report({0xAA, 0xAA, 0xF1, 0x02, 0x04, 1, 1, 1, 6}), "state");
    host.profile = -1;
    Check(t->State(host, {}) == Report({0xAA, 0xAA, 0xF1, 0x02, 0x04, 1, 255, 1, 0}), "state with no profile");

    // §7: a send template that begins like a firmware update or a settings write is refused.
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
    bad.replace(bad.find("\"major\": 1"), 10, "\"major\": 3");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && !denied, "another major is invalid, not denied");
    bad = kIkarosu;
    bad.replace(bad.find("\"major\": 1"), 10, "\"major\": 2");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && !denied && why == "security is missing",
          "major 2 without its security: " + why);
    bad = kIkarosu;
    bad.replace(bad.find("\"id\": \"ikarosu\""), 15, "\"id\": \"../x\"");
    Check(!Translator::Parse(bad, &why, &denied).has_value(), "an id that isn't a slug (it names the key's file)");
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
    Check(!link.Received(now, Report({0x55, 0x55, 0xF1, 0, 1, 6, 1, 0, 0x11, 0xB8, 0x0B})), "the hello reply");
    Check(link.phase() == Link::Phase::kHeld, "the lease is held");
    r = link.Tick(now, nullptr, host);
    // CapsLock isn't the keyboard's to take here? It is: the translator lists it. The text service
    // never asks for it; this host does, and gets it.
    Check(r && *r == Report({0xAA, 0xAA, 0xF1, 0x02, 0x04, 0, 255, 0, 2 | 4 | 32 | 64}), "the state at once");
    Check(!link.Tick(now + 250, nullptr, host), "no renewal before a third of the lease");
    link.Received(now + 300, Report({0x55, 0x55, 0xF1, 0, 2, 6}));
    Check(link.Tick(now + 1000, nullptr, host).has_value(), "a renewal after a third of the lease");
    host.mode = Mode::kHenkan;
    host.profile = 0;
    r = link.Tick(now + 1010, nullptr, host);
    Check(r && (*r)[5] == 1 && (*r)[6] == 0, "a change goes at once");
    link.Received(now + 1020, Report({0x55, 0x55, 0xF1, 0, 2, 6}));

    // Keys: a taken key runs, with its modifiers (HID byte: left shift); one not taken doesn't.
    auto k = link.Received(now + 1100, Report({0x55, 0x55, 0xF1, 0, 0x10, 9, 138, 1, 0x02, 0, 0, 0, 0, 0, 0}));
    Check(k && k->code == "Convert" && k->down && k->mods.shift && !k->mods.ctrl, "変換 down, with Shift");
    k = link.Received(now + 1150, Report({0x55, 0x55, 0xF1, 0, 0x10, 9, 136, 1, 0, 1, 0, 0, 0, 0, 0}));
    Check(!k, "カタカナ isn't taken: the system has it");
    host.take = {};
    link.Tick(now + 1160, nullptr, host);
    k = link.Received(now + 1200, Report({0x55, 0x55, 0xF1, 0, 0x10, 9, 138, 0, 0, 2, 0, 0, 0, 0, 0}));
    Check(k && k->code == "Convert" && !k->down, "the release of a press that ran runs, take or not");
    k = link.Received(now + 1210, Report({0x55, 0x55, 0xF1, 0, 0x10, 9, 138, 1, 0, 3, 0, 0, 0, 0, 0}));
    Check(!k, "a key no longer taken doesn't run");
    host.take = {"Convert"};

    // §3: two seconds without a reply: the renewals stop, and hello starts again a second later.
    now += 1300;
    Check(!link.Tick(now + 2100, nullptr, host) && link.phase() == Link::Phase::kConnecting, "a quiet keyboard");
    Check(link.take().empty(), "takes nothing");
    Check(!link.Tick(now + 2600, nullptr, host), "no hello right away");
    Check(link.Tick(now + 3200, nullptr, host) == t.Hello(), "hello again");

    // §5: a conflicting program: nothing is sent, and the link says so.
    link.Received(now + 3300, Report({0x55, 0x55, 0xF1, 0, 1, 6, 1, 0, 0x11, 0xB8, 0x0B}));
    const Translator::Conflict* c = &t.conflicts[0];
    Check(!link.Tick(now + 3400, c, host) && link.phase() == Link::Phase::kConflict, "a conflict pauses the link");
    Check(json::Write(link.Published()).find("\"conflict\":\"pfu-hhkb-keymap-tool\"") != std::string::npos,
          "the conflict is published");
    Check(!link.Tick(now + 5000, c, host), "nothing while it runs");
    Check(link.Tick(now + 5250, nullptr, host) == t.Hello(), "hello once it quit");

    // blocked: wait retry_ms.
    link.Received(now + 5300, Report({0x55, 0x55, 0xF1, 4, 1, 6, 1, 0, 0x11, 0xB8, 0x0B}));
    Check(link.phase() == Link::Phase::kBlocked, "blocked");
    Check(!link.Tick(now + 9000, nullptr, host), "no hello while blocked");
    Check(link.Tick(now + 15400, nullptr, host) == t.Hello(), "hello after retry_ms");

    // no-lease: hello again at once.
    link.Received(now + 15500, Report({0x55, 0x55, 0xF1, 0, 1, 6, 1, 0, 0x11, 0xB8, 0x0B}));
    link.Tick(now + 15500, nullptr, host);
    link.Received(now + 15600, Report({0x55, 0x55, 0xF1, 2, 2, 6}));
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

// The HHKB Professional HYBRID's four interfaces, as /sys/class/hidraw/hidraw*/device/report_descriptor
// has them (ikarosu): the keyboard, consumer and system keys with report ids, the PFU vendor channel
// (tide), and the VIA channel.
const std::vector<std::uint8_t> kKeyboard = {0x05,0x01,0x09,0x06,0xa1,0x01,0x05,0x07,0x19,0xe0,0x29,0xe7,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x81,0x02,0x95,0x01,0x75,0x08,0x81,0x01,0x95,0x05,0x75,0x01,0x05,0x08,0x19,0x01,0x29,0x05,0x91,0x02,0x95,0x01,0x75,0x03,0x91,0x03,0x95,0x06,0x75,0x08,0x15,0x00,0x26,0xff,0x00,0x05,0x07,0x19,0x00,0x2a,0xff,0x00,0x81,0x00,0xc0};
const std::vector<std::uint8_t> kConsumer = {0x05,0x01,0x05,0x0c,0x09,0x01,0xa1,0x01,0x85,0x01,0x15,0x00,0x25,0x01,0x75,0x01,0x95,0x08,0x09,0x6f,0x09,0x70,0x09,0x30,0x09,0xb7,0x09,0xe2,0x09,0xe9,0x09,0xea,0x09,0xb8,0x81,0x02,0xc0,0x05,0x01,0x09,0x06,0xa1,0x01,0x85,0x02,0x05,0x07,0x95,0x01,0x75,0x08,0x81,0x03,0x95,0xe8,0x75,0x01,0x15,0x00,0x25,0x01,0x05,0x07,0x19,0x00,0x29,0xe7,0x81,0x02,0xc0};
const std::vector<std::uint8_t> kVendor = {0x06,0x00,0xff,0x09,0x01,0xa1,0x01,0x09,0x02,0x15,0x00,0x26,0xff,0x00,0x75,0x08,0x95,0x40,0x81,0x02,0x09,0x03,0x15,0x00,0x26,0xff,0x00,0x75,0x08,0x95,0x40,0x91,0x02,0xc0};
const std::vector<std::uint8_t> kVia = {0x06,0x60,0xff,0x09,0x61,0xa1,0x01,0x09,0x62,0x15,0x00,0x26,0xff,0x00,0x75,0x08,0x95,0x20,0x81,0x02,0x09,0x63,0x15,0x00,0x26,0xff,0x00,0x75,0x08,0x95,0x20,0x91,0x02,0xc0};

void Descriptors() {
    auto v = ParseDescriptor(kVendor);
    Check(v && v->usage_page == 0xFF00 && v->usage == 1 && v->in_size == 64 && v->out_size == 64 && !v->numbered,
          "the vendor channel: 0xFF00/1, 64 bytes each way, no report id");
    auto k = ParseDescriptor(kKeyboard);
    Check(k && k->usage_page == 1 && k->usage == 6 && k->in_size == 8 && k->out_size == 1, "the keyboard");
    auto c = ParseDescriptor(kConsumer);
    Check(c && c->usage_page == 0x0C && c->usage == 1 && c->numbered, "the consumer keys: numbered");
    auto via = ParseDescriptor(kVia);
    Check(via && via->usage_page == 0xFF60 && via->usage == 0x61 && via->in_size == 32, "VIA");
    Check(!ParseDescriptor({0x06, 0x00}).has_value(), "a cut descriptor");
    Check(!ParseDescriptor({}).has_value(), "an empty one");

    std::string why;
    bool denied = false;
    const Translator t = *Translator::Parse(kIkarosu, &why, &denied);
    HidDevice d{0x04FE, 0x22, 1, *v};
    Check(Matches(t.match, d), "ikarosu's vendor channel matches");
    for (const auto* other : {&kKeyboard, &kConsumer, &kVia}) {
        HidDevice o = d;
        o.info = *ParseDescriptor(*other);
        Check(!Matches(t.match, o), "its other interfaces don't");
    }
    HidDevice wrong = d;
    wrong.product_id = 0x21;
    Check(!Matches(t.match, wrong), "another product doesn't");
    Translator limited = t;
    limited.match.version_min = 2;
    Check(!Matches(limited.match, d), "below version_min");
    d.version.reset();
    Check(!Matches(limited.match, d), "version limits and no release number: no match");
    Check(Matches(t.match, d), "no limits: the release number isn't needed (Bluetooth)");
}

void KeyCodes() {
    for (const std::string& code : tide::Keys()) {
        unsigned evdev = 0, sym = 0;
        Check(EvdevOf(code, &evdev, &sym), code + " has an evdev code");
        CheckEq(CodeOf(evdev, sym), code, code + " reads back as itself");
    }
    unsigned evdev = 0, sym = 0;
    Check(!EvdevOf("KeyA", &evdev, &sym), "KeyA is no tide key");
}

namespace fs = std::filesystem;

// --- major 2: the cryptography

tide::Bytes Hex(const std::string& hex) {
    tide::Bytes out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<std::uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return out;
}

std::string HexOf(const std::uint8_t* p, size_t n) {
    std::string out;
    char b[3];
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(b, sizeof(b), "%02x", p[i]);
        out += b;
    }
    return out;
}

tide::Bytes Text(const std::string& s) { return tide::Bytes(s.begin(), s.end()); }

void Crypto() {
    using namespace tide::crypto;
    // FIPS 180-4's examples (and the two-block one).
    auto d = Sha256(Text("abc"));
    CheckEq(HexOf(d.data(), 32), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 abc");
    d = Sha256(Text(""));
    CheckEq(HexOf(d.data(), 32), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA-256 of nothing");
    d = Sha256(Text("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"));
    CheckEq(HexOf(d.data(), 32), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "SHA-256, two blocks");
    // RFC 4231, test cases 1, 2 and 6 (a key longer than a block).
    d = Hmac(tide::Bytes(20, 0x0b), {Text("Hi There")});
    CheckEq(HexOf(d.data(), 32), "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", "HMAC, RFC 4231 1");
    d = Hmac(Text("Jefe"), {Text("what do ya "), Text("want for nothing?")});
    CheckEq(HexOf(d.data(), 32), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
            "HMAC, RFC 4231 2, in two parts");
    d = Hmac(tide::Bytes(131, 0xaa), {Text("Test Using Larger Than Block-Size Key - Hash Key First")});
    CheckEq(HexOf(d.data(), 32), "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54", "HMAC, RFC 4231 6");
    // RFC 8439 §2.4.2: the sunscreen, from block 1; and A.1's first key stream, block 0.
    tide::Bytes key(32);
    for (int i = 0; i < 32; ++i) key[static_cast<size_t>(i)] = static_cast<std::uint8_t>(i);
    const tide::Bytes nonce = Hex("000000000000004a00000000");
    const tide::Bytes sunscreen = Text(
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.");
    const tide::Bytes c = ChaCha20(key.data(), nonce.data(), 1, sunscreen);
    CheckEq(HexOf(c.data(), c.size()),
            "6e2e359a2568f98041ba0728dd0d6981e97e7aec1d4360c20a27afccfd9fae0bf91b65c5524733ab8f593dabcd62b3571639d624e6"
            "5152ab8f530c359f0861d807ca0dbf500d6a6156a38e088a22b65e52bc514d16ccf806818ce91ab77937365af90bbf74a35be6b40b"
            "8eedf2785e42874d",
            "ChaCha20, RFC 8439 2.4.2");
    Check(ChaCha20(key.data(), nonce.data(), 1, c) == sunscreen, "and back");
    const tide::Bytes zero(32, 0);
    const tide::Bytes z = ChaCha20(zero.data(), zero.data(), 0, tide::Bytes(64, 0));
    CheckEq(HexOf(z.data(), z.size()),
            "76b8e0ada0f13d90405d6ae55386bd28bdd219b8a08ded1aa836efcc8b770dc7da41597c5157488d7724e03fb8d84a376a43b8f415"
            "18a11cc387b669b2ee6586",
            "ChaCha20, block 0, RFC 8439 A.1");
    Check(Equal(Text("same"), Text("same")) && !Equal(Text("same"), Text("sane")) && !Equal(Text("a"), Text("ab")),
          "the compare");
}

// --- major 2: the translators

void TranslatorsV2() {
    std::string why;
    bool denied = false;
    const std::string text = ReadFile(std::string(BADA_ROOT) + "/tide/ikarosu.json");
    const auto t = Translator::Parse(text, &why, &denied);
    Check(t && t->major == 2 && t->minor == 1 && t->security.slots == 4 && t->pair_send && t->auth_send && t->unpair_send,
          "the repository's ikarosu is major 2: " + why);
    Check(t->security.pairing == "A S D F held 2 s, nothing else", "what pairing asks for");
    CheckEq(t->ShortName(), "ikarosu on the HHKB Professional HYBRID Type-S, JIS, tide v2.1", "its name for a menu");
    Check(t->status.at("no-session") == 2 && t->status.at("presence-needed") == 5, "its statuses");
    const auto v1 = Translator::Parse(ReadFile(std::string(BADA_ROOT) + "/tide/ikarosu-v1.json"), &why, &denied);
    Check(v1 && v1->major == 1 && v1->status.at("no-session") == 2 && !v1->status.count("no-lease"),
          "major 1's no-lease is read as no-session");

    // Byte counts: bytes as they are; a field the harness doesn't know is read and ignored.
    const auto tpl = Template::Parse("55 {status} {len} {nk:3} {x:le16}");
    const auto f = tpl->Decode(Report({0x55, 4, 9, 0xA, 0xB, 0xC, 0x34, 0x12}));
    Check(f && f->raw.at("nk") == tide::Bytes({0xA, 0xB, 0xC}) && f->at("len") == 9 && f->at("x") == 0x1234,
          "{nk:3} and {len}");
    Fields fill;
    fill.n = {{"status", 1}, {"len", 0}, {"x", 2}};
    fill.raw["nk"] = {1, 2};
    Check(!tpl->Encode(fill, 64).has_value(), "a byte field of another length isn't sent");
    Check(!Template::Parse("{nk:0}").has_value() && !Template::Parse("{nk:100}").has_value() &&
              !Template::Parse("{Nk}").has_value(),
          "byte counts 1 to 99, names in lower case");

    // The reports, as ikarosu_tide.c has them.
    const tide::Bytes nh = Hex("000102030405060708090a0b0c0d0e0f");
    Check(t->Hello(nh) == Report({0xAA, 0xAA, 0xF1, 0x01, 0x12, 2, 1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}),
          "hello with Nh");
    Check(t->Auth(3, tide::Bytes(16, 0xEE))[5] == 3 && t->Auth(3, tide::Bytes(16, 0xEE))[21] == 0xEE, "auth");
    Check(t->UnpairAll() == Report({0xAA, 0xAA, 0xF1, 0x21, 0}), "unpair_all");
    Check(t->Unpair(2, tide::Bytes(16, 0xEE)) == Report({0xAA, 0xAA, 0xF1, 0x22, 0x11, 2, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE,
                                                          0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE, 0xEE}),
          "unpair: the slot and the tag");
    Check(t->Read(Report({0x55, 0x55, 0xF1, 0, 0x22, 0})).kind == Incoming::Kind::kUnpair &&
              t->Read(Report({0x55, 0x55, 0xF1, 0, 0x21, 0})).kind == Incoming::Kind::kUnpairAll,
          "an unpair reply isn't unpair_all's");
    const tide::Bytes st = t->State({1, 255, 0, 6}, 0x01020304, tide::Bytes(12, 0x77));
    Check(st == Report({0xAA, 0xAA, 0xF1, 0x03, 0x14, 4, 3, 2, 1, 1, 255, 0, 6, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77,
                        0x77, 0x77, 0x77, 0x77, 0x77, 0x77}),
          "state with its counter and tag");
    Incoming in = t->Read(Report({0x55, 0x55, 0xF1, 5, 0x20, 0}));
    Check(in.kind == Incoming::Kind::kPair && in.status == "presence-needed", "a pair reply, with no data");
    in = t->Read(Report({0x55, 0x55, 0xF1, 0, 0x02, 2, 0xB8, 0x0B}));
    Check(in.kind == Incoming::Kind::kAuth && in.status == "ok" && in.remaining_ms == 3000, "an auth reply");
    in = t->Read(Report({0x55, 0x55, 0xF1, 1, 0x01, 5, 2, 0, 0x31, 0xB8, 0x0B}));
    Check(in.kind == Incoming::Kind::kHello && in.status == "unsupported", "a hello refused carries less data");

    // §10, over every send template: pairing's too.
    for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
             {"AA AA F1 20 20 {key:32}", "AA AA E0 20 20 {key:32}"},
             {"AA AA F1 21 00", "AA AA 86 21 00"},
             {"AA AA F1 22 11 {slot}", "AA AA E1 22 11 {slot}"},
             {"AA AA F1 02 11 {slot}", "AA AA D0 02 11 {slot}"}}) {
        std::string bad = text;
        bad.replace(bad.find(from), from.size(), to);
        const bool refused = !Translator::Parse(bad, &why, &denied).has_value() && denied;
        Check(refused, "a dangerous " + to + " is refused (" + why + ")");
    }
    // Fields: sizes as §4 has them, and no field bada can't fill in a send.
    for (const auto& [from, to] : std::vector<std::pair<std::string, std::string>>{
             {"{nh:16}", "{nh:15}"}, {"{tag:12}", "{tag:16}"}, {"{key:32}", "{key}"},
             {"AA AA F1 21 00", "AA AA F1 21 {len}"}, {"{nk:16} {nh_echo:4}", "{nk:16}"}, {"{ctr:le32}", "{ctr}"},
             {"AA AA F1 22 11 {slot} {tag:16}", "AA AA F1 22 11 {slot} {tag:12}"},
             {"AA AA F1 22 11 {slot} {tag:16}", "AA AA F1 22 11 {tag:16}"},
             {"55 55 F1 {status} 22 {len}", "55 55 F1 22 {len}"}}) {
        std::string bad = text;
        bad.replace(bad.find(from), from.size(), to);
        Check(!Translator::Parse(bad, &why, &denied).has_value() && !denied, to + " is invalid: " + why);
    }
    std::string bad = text;
    bad.replace(bad.find("\"auth-failed\": 6"), 16, "\"other\": 6");
    Check(!Translator::Parse(bad, &why, &denied).has_value(), "major 2 needs auth-failed: " + why);
    bad = text;
    bad.replace(bad.find("paired-hmac"), 11, "unpaired-x");
    Check(!Translator::Parse(bad, &why, &denied).has_value(), "an unknown scheme: " + why);
    // unpair is optional on major 2, and major 2's only.
    bad = text;
    const size_t from = bad.find("  \"unpair\": {"), to = bad.find("\"hello\"");
    bad.erase(from, to - from);
    const auto without = Translator::Parse(bad, &why, &denied);
    Check(without && !without->unpair_send && without->Unpair(0, tide::Bytes(16, 0)).empty(),
          "a translator without unpair: " + why);
    const std::string v1text = ReadFile(std::string(BADA_ROOT) + "/tide/ikarosu-v1.json");
    bad = v1text;
    bad.insert(bad.rfind('}'),
               ", \"unpair\": {\"send\": \"AA AA F1 22 11 {slot} {tag:16}\", \"reply\": \"55 55 F1 {status} 22 {len}\"}");
    Check(!Translator::Parse(bad, &why, &denied).has_value() && why.find("unpair") != std::string::npos,
          "unpair on major 1 is refused: " + why);
}

// --- major 2: a keyboard of the test's own

// ikarosu's keyboard side (ikarosu/recovery/keyboard/modules/pfu/ikarosu_tide.c), ported line by
// line: pairing slots, the presence chord as a flag, hello, auth, state, the event queue and the
// backstop. Its randomness counts, so every run is the same.
class Keyboard {
public:
    static constexpr std::uint32_t kLease = 3000, kBlock = 10000;
    static constexpr unsigned kSlots = 4, kQueue = 6;

    int major = 2;
    bool unpair_one = true;                 // v2.1's unpair (features bit 6); false: a v2.0 keyboard
    int unpair_fails = -1;                  // unpair one answers this status (ikarosu: 1 when it can't write)
    std::array<tide::Bytes, kSlots> slots;  // empty: free
    bool presence = false;                  // A S D F held 2 s
    int handled = 0;                        // requests answered

    std::optional<tide::Bytes> Handle(const tide::Bytes& req, std::uint32_t now) {
        if (req.size() < 5 || req[0] != 0xAA || req[1] != 0xAA || req[2] != 0xF1) {
            OtherCommand(now);  // the backstop
            return std::nullopt;
        }
        ++handled;
        const std::uint8_t sub = req[3], len = req[4];
        const std::uint8_t* in = req.data() + 5;
        tide::Bytes reply(64, 0);
        reply[0] = 0x55, reply[1] = 0x55, reply[2] = 0xF1, reply[4] = sub;
        std::uint8_t* out = reply.data() + 6;
        std::uint8_t st = 1, n = 0;
        if (5u + len > req.size() || len > 59) {
            reply[3] = 3;
            return reply;
        }
        (void)Remaining(now);
        if (sub == 0x20 && len == 32) {
            st = Pair(in, out);
            n = st == 0 ? 1 : 0;
        } else if (sub == 0x21 && len == 0) {
            st = 5;
            if (presence) {
                st = 0;
                for (auto& s : slots) s.clear();
                EndSession();
            }
        } else if (sub == 0x01 && len == 18) {
            out[0] = static_cast<std::uint8_t>(major), out[1] = unpair_one ? 1 : 0, out[2] = unpair_one ? 0x71 : 0x31;
            Put16(out + 3, kLease);
            n = 5;
            if (in[0] != major) {
                st = 1;
            } else if (Blocked(now)) {
                st = 4;
            } else {
                Random(nk_, 16);
                std::copy(in + 2, in + 18, nh_);
                challenge_ = true;
                std::copy(nk_, nk_ + 16, out + 5);
                std::copy(nh_, nh_ + 4, out + 21);
                n = 25;
                st = 0;
            }
        } else if ((sub == 0x02 || (sub == 0x22 && unpair_one)) && len == 17) {
            // auth, unpair one: the same proof, another label
            if (Blocked(now)) {
                st = 4;
            } else if (!challenge_) {
                st = 2;
            } else {
                challenge_ = false;  // one try per challenge
                st = 6;
                if (in[0] < kSlots && !slots[in[0]].empty()) {
                    const tide::Bytes& k = slots[in[0]];
                    const auto tag = tide::crypto::Hmac(k, {Text(sub == 0x22 ? "tide-unpair" : "tide-auth"), Nk(), Nh()});
                    if (tide::crypto::Equal(tag.data(), in + 1, 16) && sub == 0x22 && unpair_fails >= 0) {
                        st = static_cast<std::uint8_t>(unpair_fails);
                    } else if (tide::crypto::Equal(tag.data(), in + 1, 16) && sub == 0x22) {
                        EndSession();
                        slots[in[0]].clear();
                        st = 0;
                    } else if (tide::crypto::Equal(tag.data(), in + 1, 16)) {
                        EndSession();
                        const auto mac = tide::crypto::Hmac(k, {Text("tide-mac"), Nk(), Nh()});
                        const auto enc = tide::crypto::Hmac(k, {Text("tide-enc"), Nk(), Nh()});
                        kmac_.assign(mac.begin(), mac.end());
                        kenc_.assign(enc.begin(), enc.end());
                        ctr_ = 0;
                        held_ = true;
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
                tide::Bytes body = {0x03};
                body.insert(body.end(), in, in + 8);
                const auto tag = tide::crypto::Hmac(kmac_, {body});
                if (!tide::crypto::Equal(tag.data(), in + 8, 12) || ctr <= ctr_) {
                    st = 6;
                } else if (in[4] > 1 || (in[6] & ~1u) || (in[7] & 0x80)) {
                    st = 3;
                } else {
                    ctr_ = ctr;
                    mode_ = in[4], profile_ = in[5], caps_ = in[6], take_ = in[7];
                    until_ = now + kLease;
                    tide::Bytes plain = {mode_, profile_, caps_, take_, 0, 0};
                    Put16(plain.data() + 4, kLease);
                    plain = Crypt('R', ctr, plain);
                    std::copy(plain.begin(), plain.end(), out);
                    n = 6;
                    st = 0;
                }
            }
        }
        reply[3] = st;
        reply[5] = n;
        return reply;
    }

    bool Active(std::uint32_t now) { return Remaining(now) > 0; }
    std::uint8_t take() const { return take_; }

    void Key(std::uint8_t usage, bool pressed, std::uint8_t mods, std::uint32_t now) {
        if (!Active(now) || Bit(usage) < 0) return;
        if (queue_.size() == kQueue) {
            queue_.pop_front();
            dropped_ = true;
        }
        queue_.push_back({usage, static_cast<std::uint8_t>(pressed ? 1 : 0), mods, now});
    }

    std::optional<tide::Bytes> NextEvent(std::uint32_t now) {
        if (!Active(now)) {
            queue_.clear();
            seq_ = 0;
            dropped_ = false;
            return std::nullopt;
        }
        if (queue_.empty()) return std::nullopt;
        const Event e = queue_.front();
        queue_.pop_front();
        tide::Bytes r(64, 0);
        r[0] = 0x55, r[1] = 0x55, r[2] = 0xF1, r[4] = 0x10, r[5] = 12;
        Put32(r.data() + 6, seq_);
        tide::Bytes p = {e.usage, e.edge, e.mods, 0, 0, 0, 0, static_cast<std::uint8_t>(dropped_ ? 1 : 0)};
        Put32(p.data() + 3, e.time);
        p = Crypt('E', seq_, p);
        std::copy(p.begin(), p.end(), r.begin() + 10);
        ++seq_;
        dropped_ = false;
        return r;
    }

    void OtherCommand(std::uint32_t now) {
        EndSession();
        challenge_ = false;
        block_until_ = now + kBlock;
        blocked_ = true;
    }

private:
    struct Event {
        std::uint8_t usage, edge, mods;
        std::uint32_t time;
    };
    static void Put16(std::uint8_t* p, std::uint32_t v) { p[0] = static_cast<std::uint8_t>(v), p[1] = static_cast<std::uint8_t>(v >> 8); }
    static void Put32(std::uint8_t* p, std::uint32_t v) { Put16(p, v), Put16(p + 2, v >> 16); }
    static std::uint32_t Get32(const std::uint8_t* p) {
        return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
               static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
    }
    static int Bit(std::uint8_t usage) {
        static const std::uint8_t keys[7] = {0x35, 0x8B, 0x8A, 0x88, 0x91, 0x90, 0x39};
        for (int i = 0; i < 7; ++i) {
            if (usage == keys[i]) return i;
        }
        return -1;
    }
    tide::Bytes Nk() const { return tide::Bytes(nk_, nk_ + 16); }
    tide::Bytes Nh() const { return tide::Bytes(nh_, nh_ + 16); }
    void Random(std::uint8_t* out, size_t n) {
        for (size_t i = 0; i < n; ++i) out[i] = static_cast<std::uint8_t>((random_ = random_ * 1103515245u + 12345u) >> 16);
    }
    tide::Bytes Crypt(char dir, std::uint32_t n, const tide::Bytes& p) const {
        std::uint8_t nonce[12] = {static_cast<std::uint8_t>(dir)};
        Put32(nonce + 4, n);
        return tide::crypto::ChaCha20(kenc_.data(), nonce, 0, p);
    }
    void EndSession() {
        held_ = false;
        mode_ = 0, profile_ = 0xFF, caps_ = 0, take_ = 0;
        kmac_.assign(32, 0);
        kenc_.assign(32, 0);
        queue_.clear();
        dropped_ = false;
        seq_ = 0;
    }
    std::uint32_t Remaining(std::uint32_t now) {
        if (!held_) return 0;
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
        const tide::Bytes k(key, key + 32);
        if (std::all_of(k.begin(), k.end(), [](std::uint8_t b) { return b == 0; })) return 3;
        if (!presence) return 5;
        int free = -1;
        for (unsigned i = 0; i < kSlots; ++i) {
            if (slots[i].empty()) {
                if (free < 0) free = static_cast<int>(i);
            } else if (slots[i] == k) {
                *slot = static_cast<std::uint8_t>(i);
                return 0;
            }
        }
        if (free < 0) return 3;  // full: unpair all first
        slots[static_cast<size_t>(free)] = k;
        *slot = static_cast<std::uint8_t>(free);
        return 0;
    }

    std::uint32_t until_ = 0;
    bool held_ = false;
    std::uint8_t mode_ = 0, profile_ = 0xFF, caps_ = 0, take_ = 0;
    tide::Bytes kmac_ = tide::Bytes(32, 0), kenc_ = tide::Bytes(32, 0);
    std::uint32_t ctr_ = 0;
    bool challenge_ = false;
    std::uint8_t nk_[16] = {}, nh_[16] = {};
    std::uint32_t block_until_ = 0;
    bool blocked_ = false;
    std::deque<Event> queue_;
    bool dropped_ = false;
    std::uint32_t seq_ = 0;
    std::uint32_t random_ = 7;
};

// A keyboard on tide major 1 (dmk's, ikarosu before v2): it refuses any other major.
std::optional<tide::Bytes> KeyboardV1(const tide::Bytes& req) {
    if (req[3] == 0x01) {
        if (req[4] == 2 && req[5] == 1) return Report({0x55, 0x55, 0xF1, 0, 1, 6, 1, 0, 0x11, 0xB8, 0x0B});
        return Report({0x55, 0x55, 0xF1, 1, 1, 6, 1, 0, 0x11, 0xB8, 0x0B});
    }
    if (req[3] == 0x02 && req[4] == 4) return Report({0x55, 0x55, 0xF1, 0, 2, 6});
    return std::nullopt;
}

// The harness's randomness, made the same every run.
tide::Random TestRandom(std::uint32_t seed = 1) {
    auto state = std::make_shared<std::uint32_t>(seed);
    return [state](std::uint8_t* out, size_t n) {
        for (size_t i = 0; i < n; ++i) {
            *state ^= *state << 13, *state ^= *state >> 17, *state ^= *state << 5;
            out[i] = static_cast<std::uint8_t>(*state);
        }
        return true;
    };
}

Translator Repo(const char* file) {
    std::string why;
    bool denied = false;
    return *Translator::Parse(ReadFile(std::string(BADA_ROOT) + "/tide/" + file), &why, &denied);
}

// A link and a keyboard on a clock of the test's own: every report the link sends reaches the
// keyboard, and every answer the link, as the hub would pass them (Tick again after each).
struct Bench {
    Keyboard kb;
    bool v1 = false;    // a major-1 keyboard instead
    bool mute = false;  // a keyboard that answers nothing (unplugged)
    const Translator::Conflict* conflict = nullptr;  // a conflicting program runs
    Link link;
    std::uint64_t now = 100000;
    Host host;
    std::vector<Link::Key> keys;
    std::vector<tide::Bytes> sent;
    std::vector<Link::PairResult> results;

    explicit Bench(std::vector<Translator> group) : link(std::move(group), TestRandom()) {}

    std::optional<tide::Bytes> Answer(const tide::Bytes& req) {
        if (mute) return std::nullopt;
        return v1 ? KeyboardV1(req) : kb.Handle(req, static_cast<std::uint32_t>(now));
    }
    void Deliver(const tide::Bytes& report) {
        if (auto k = link.Received(now, report)) keys.push_back(*k);
        if (auto r = link.TakePairResult()) results.push_back(*r);
    }
    // One tick: what the link sends, the keyboard's answer, and again while there is more.
    std::optional<tide::Bytes> TickOnce() {
        auto r = link.Tick(now, conflict, host);
        if (auto p = link.TakePairResult()) results.push_back(*p);
        if (r) sent.push_back(*r);
        return r;
    }
    void Step() {
        for (int i = 0; i < 8; ++i) {
            const auto r = TickOnce();
            if (!r) break;
            if (const auto a = Answer(*r)) Deliver(*a);
        }
        while (const auto e = kb.NextEvent(static_cast<std::uint32_t>(now))) Deliver(*e);
    }
    void Run(int ms) {
        for (int t = 0; t < ms; t += 50) {
            now += 50;
            Step();
        }
    }
    int Count(std::uint8_t sub, size_t from = 0) const {
        int n = 0;
        for (size_t i = from; i < sent.size(); ++i) n += sent[i][3] == sub;
        return n;
    }
    std::string State() const { return Link::PhaseName(link.phase()); }
};

void PairedSession() {
    Bench b({Repo("ikarosu.json")});
    b.host.take = {"Convert", "Lang1"};
    // No key: unpaired, and nothing is sent (§4).
    b.Run(5000);
    CheckEq(b.State(), "unpaired", "no key: unpaired");
    Check(b.sent.empty(), "and nothing is sent to the keyboard");
    Check(json::Write(b.link.Published()).find("\"paired\":false") != std::string::npos, "published unpaired");

    // Pairing: pair every 500 ms while the keyboard asks for presence, then ok (§3).
    Check(b.link.StartPair(b.now, false), "pairing starts");
    CheckEq(b.State(), "pairing", "the link is pairing");
    b.Run(1500);
    const int asked = b.Count(0x20);
    Check(asked >= 3 && asked <= 4, "pair every 500 ms: " + std::to_string(asked));
    Check(b.results.empty(), "presence-needed isn't an end");
    b.kb.presence = true;
    b.Run(600);
    b.kb.presence = false;
    Check(b.results.size() == 1 && b.results[0].outcome == Link::PairResult::Outcome::kOk && !b.results[0].erase &&
              b.results[0].key.slot == 0 && b.results[0].key.key == b.kb.slots[0] && b.results[0].translator == "ikarosu",
          "paired in slot 0, the key the keyboard keeps");
    Check(b.results[0].key.key.size() == 32 && b.results[0].key.key != tide::Bytes(32, 0), "a key of 32 random bytes");

    // A session: hello, auth, state; held only once a state reply decrypted right (§4).
    b.Run(400);
    CheckEq(b.State(), "held", "held after pairing");
    Check(b.Count(0x01) == 1 && b.Count(0x02) == 1, "one hello, one auth");
    Check(b.link.take() == std::set<std::string>({"Convert", "Lang1"}) && b.kb.take() == (4 | 32),
          "takes 変換 and かな, and the keyboard knows it");
    Check(json::Write(b.link.Published()).find("\"version\":\"2.1\"") != std::string::npos &&
              json::Write(b.link.Published()).find("\"paired\":true") != std::string::npos &&
              json::Write(b.link.Published()).find("\"paired\",\"take\"") != std::string::npos,
          "published: " + json::Write(b.link.Published()));
    // Renewals: every second, each with a counter one more (the keyboard refuses any other).
    const size_t before = b.sent.size();
    b.Run(5000);
    const int renewals = b.Count(0x03, before);
    Check(renewals >= 4 && renewals <= 6 && b.State() == "held", "renewed every second: " + std::to_string(renewals));

    // Key events, decrypted.
    b.kb.Key(0x8A, true, 0x02, static_cast<std::uint32_t>(b.now));
    b.kb.Key(0x8A, false, 0, static_cast<std::uint32_t>(b.now));
    b.kb.Key(0x88, true, 0, static_cast<std::uint32_t>(b.now));
    b.Run(50);
    Check(b.keys.size() == 2 && b.keys[0].code == "Convert" && b.keys[0].down && b.keys[0].mods.shift &&
              b.keys[1].code == "Convert" && !b.keys[1].down,
          "変換 down with Shift, and up; カタカナ isn't taken");

    // A recorded event can't be replayed (§4): its seq isn't above the last one used.
    b.kb.Key(0x90, true, 0, static_cast<std::uint32_t>(b.now));
    const auto event = b.kb.NextEvent(static_cast<std::uint32_t>(b.now));
    b.keys.clear();
    b.Deliver(*event);
    b.Deliver(*event);
    Check(b.keys.size() == 1 && b.keys[0].code == "Lang1", "the event runs once, its replay doesn't");
    // Garbage that looks like an event doesn't run.
    tide::Bytes forged = *event;
    forged[6] = 0x7F;  // seq far ahead
    b.keys.clear();
    b.Deliver(forged);
    Check(b.keys.empty(), "a forged event doesn't decrypt to a key");
    b.kb.Key(0x90, false, 0, static_cast<std::uint32_t>(b.now));
    b.Run(50);
    Check(b.keys.size() == 1 && !b.keys[0].down, "and doesn't hold back the next real one");

    // The keyboard rejects a replayed state (its counter didn't increase): auth-failed.
    tide::Bytes old;
    for (const tide::Bytes& r : b.sent) {
        if (r[3] == 0x03) old = r;
    }
    const auto replayed = b.kb.Handle(old, static_cast<std::uint32_t>(b.now));
    Check(replayed && (*replayed)[3] == 6, "a replayed state: auth-failed");

    // Erase all pairings: the same prompt and retries; then bada's key is gone too.
    b.results.clear();
    Check(b.link.StartPair(b.now, true), "erasing starts");
    b.Run(1000);
    Check(b.results.empty() && b.Count(0x21) >= 2, "unpair_all every 500 ms while presence is needed");
    b.kb.presence = true;
    b.Run(500);
    Check(b.results.size() == 1 && b.results[0].erase && b.results[0].outcome == Link::PairResult::Outcome::kOk,
          "erased");
    Check(std::all_of(b.kb.slots.begin(), b.kb.slots.end(), [](const tide::Bytes& s) { return s.empty(); }),
          "the keyboard's slots are empty");
    CheckEq(b.State(), "unpaired", "and the link is unpaired");
}

// A session started by hand, step by step: hello, its reply, auth, its reply, the first state.
struct Manual {
    Bench& b;
    tide::Bytes Send() {
        auto r = b.TickOnce();
        Check(r.has_value(), "the link sends");
        return r.value_or(tide::Bytes(64, 0));
    }
    void Through(const tide::Bytes& req) {
        if (const auto a = b.Answer(req)) b.Deliver(*a);
    }
};

void Paired(Bench& b, int slot = 0) {
    b.kb.slots[static_cast<size_t>(slot)] = tide::Bytes(32, 0x42);
    b.link.SetKey("ikarosu", PairKey{slot, tide::Bytes(32, 0x42)});
}

void OtherPrograms() {
    // §4: a hello reply whose echo isn't ours answers someone else's challenge, and is ignored.
    {
        Bench b({Repo("ikarosu.json")});
        Paired(b);
        Manual m{b};
        const tide::Bytes hello = m.Send();
        // Another program's hello reaches the keyboard first.
        tide::Bytes theirs = hello;
        for (int i = 7; i < 23; ++i) theirs[static_cast<size_t>(i)] ^= 0x5A;
        m.Through(theirs);
        CheckEq(b.State(), "connecting", "someone else's hello reply is ignored");
        Check(!b.TickOnce().has_value(), "no auth for it");
        m.Through(hello);
        const tide::Bytes auth = m.Send();
        Check(auth[3] == 0x02, "auth for ours");
        m.Through(auth);
        const tide::Bytes state = m.Send();
        Check(state[3] == 0x03, "the first state");
        // A state reply that isn't ours (it decrypts to something else) doesn't make the link held.
        tide::Bytes forged = Report({0x55, 0x55, 0xF1, 0, 0x03, 6, 1, 2, 3, 4, 5, 6});
        b.Deliver(forged);
        CheckEq(b.State(), "connecting", "a foreign state reply is ignored");
        m.Through(state);
        CheckEq(b.State(), "held", "ours decrypts to what was sent: held");
        b.Deliver(forged);
        b.Run(3000);
        CheckEq(b.State(), "held", "still held after more foreign replies");
    }
    // Before a state reply decrypted right, no key event is used (§4), and nothing is taken.
    {
        Bench b({Repo("ikarosu.json")});
        b.host.take = {"Convert"};
        Paired(b);
        Manual m{b};
        m.Through(m.Send());
        m.Through(m.Send());  // auth: the keyboard's lease starts
        const tide::Bytes state = m.Send();
        Check(state[12] == 0, "the first state takes nothing");
        b.kb.Key(0x8A, true, 0, static_cast<std::uint32_t>(b.now));
        b.Deliver(*b.kb.NextEvent(static_cast<std::uint32_t>(b.now)));
        Check(b.keys.empty() && b.State() == "connecting", "an event before then isn't used");
        m.Through(state);
        const tide::Bytes next = m.Send();
        Check(b.State() == "held" && next[3] == 0x03 && next[12] == 4, "held: the next state takes 変換 at once");
    }
    // Someone else's hello between ours and our auth replaced the challenge: auth-failed, and the
    // link starts again with the same slot, not the next one.
    {
        Bench b({Repo("ikarosu.json")});
        Paired(b, 2);
        Manual m{b};
        const tide::Bytes hello = m.Send();
        m.Through(hello);
        const tide::Bytes auth = m.Send();
        tide::Bytes theirs = hello;
        theirs[7] ^= 0xFF;
        m.Through(theirs);  // the keyboard's challenge is theirs now; we see the reply
        m.Through(auth);
        CheckEq(b.State(), "connecting", "auth-failed after a replaced challenge");
        b.Run(500);
        CheckEq(b.State(), "held", "held after a new hello");
        int slot2 = 0;
        for (const tide::Bytes& r : b.sent) slot2 += r[3] == 0x02 && r[5] == 2;
        Check(b.Count(0x02) == 2 && slot2 == 2, "both auths with slot 2");
    }
    // auth-failed with no other hello: the slot doesn't hold K; the others are tried, one hello
    // each; the key was found in another slot.
    {
        Bench b({Repo("ikarosu.json")});
        b.kb.slots[3] = tide::Bytes(32, 0x42);
        b.link.SetKey("ikarosu", PairKey{1, tide::Bytes(32, 0x42)});
        b.Run(1000);
        std::string order;
        for (const tide::Bytes& r : b.sent) {
            if (r[3] == 0x02) order += std::to_string(r[5]);
        }
        CheckEq(order, "1023", "the stored slot first, then the others");
        CheckEq(b.State(), "held", "held with the slot that has K");
    }
    // No slot has K (the keyboard's pairings were erased): unpaired, and nothing more is sent.
    {
        Bench b({Repo("ikarosu.json")});
        for (auto& s : b.kb.slots) s = tide::Bytes(32, 0x11);
        b.link.SetKey("ikarosu", PairKey{0, tide::Bytes(32, 0x42)});
        b.Run(2000);
        CheckEq(b.State(), "unpaired", "every slot refused the key: unpaired");
        Check(b.Count(0x02) == 4 && b.Count(0x01) == 4, "four slots, one hello each");
        const size_t n = b.sent.size();
        b.Run(180000);
        Check(b.sent.size() == n, "then nothing is sent until the user pairs");
        Check(json::Write(b.link.Published()).find("\"paired\":true") != std::string::npos,
              "bada still has a key (the keyboard doesn't know it)");
        // A new key (the user paired again) starts over.
        b.kb.slots[1] = tide::Bytes(32, 0x43);
        b.link.SetKey("ikarosu", PairKey{1, tide::Bytes(32, 0x43)});
        b.Run(500);
        CheckEq(b.State(), "held", "a new key: held");
    }
    // Another harness authenticated (our next state gets auth-failed): start again.
    {
        Bench b({Repo("ikarosu.json")});
        Paired(b);
        b.Run(500);
        CheckEq(b.State(), "held", "held");
        // The other harness, with the same key here, runs a session of its own.
        Bench other({Repo("ikarosu.json")});
        other.link.SetKey("ikarosu", PairKey{0, tide::Bytes(32, 0x42)});
        Manual o{other};
        for (int i = 0; i < 3; ++i) {
            const tide::Bytes r = o.Send();
            if (const auto a = b.kb.Handle(r, static_cast<std::uint32_t>(b.now))) other.Deliver(*a);
        }
        b.Run(1100);
        Check(b.Count(0x01) >= 2, "a new hello after auth-failed to state");
    }
}

void Backoff() {
    // blocked: retry_ms, then again (§5).
    {
        Bench b({Repo("ikarosu.json")});
        Paired(b);
        b.Run(500);
        b.kb.OtherCommand(static_cast<std::uint32_t>(b.now));  // another program used the channel
        b.Run(1500);
        CheckEq(b.State(), "blocked", "the backstop: blocked");
        const size_t n = b.sent.size();
        b.Run(8000);
        Check(b.sent.size() == n, "nothing while blocked");
        b.Run(2500);
        CheckEq(b.State(), "held", "held again after retry_ms");
    }
    // unsupported: no other translator: a minute, then again; never for good.
    {
        Bench b({Repo("ikarosu.json")});
        b.kb.major = 3;
        Paired(b);
        b.Run(500);
        CheckEq(b.State(), "unsupported", "another major: unsupported");
        const int hellos = b.Count(0x01);
        b.Run(55000);
        Check(b.Count(0x01) == hellos, "no hello for a minute");
        b.Run(6000);
        Check(b.Count(0x01) == hellos + 1, "then one");
        b.kb.major = 2;  // the firmware was updated
        b.Run(61000);
        CheckEq(b.State(), "held", "and it can still work");
    }
    // One keyboard, two majors: the major-2 translator first, then the major-1 one (§5).
    {
        Bench b({Repo("ikarosu-v1.json"), Repo("ikarosu.json")});
        b.v1 = true;
        Paired(b);
        b.Run(500);
        CheckEq(b.State(), "held", "a major-1 keyboard with both translators: held");
        CheckEq(b.link.translator().id, "ikarosu-v1", "on the major-1 translator");
        Check(b.sent.front()[4] == 0x12 && b.Count(0x01) == 2, "after one major-2 hello");
    }
    {
        Bench b({Repo("ikarosu-v1.json"), Repo("ikarosu.json")});
        b.v1 = true;
        b.Run(500);
        Check(b.State() == "held" && b.sent.front()[4] == 0x02, "no key: the major-2 translator isn't tried");
    }
    // A major-2 keyboard with no key: the major-1 translator gets a short unsupported (its
    // reply's length is a field), and the link is unpaired, trying major 1 again each minute.
    {
        Bench b({Repo("ikarosu.json"), Repo("ikarosu-v1.json")});
        b.Run(500);
        Check(b.State() == "unpaired" && b.Count(0x01) == 1 && b.sent.front()[4] == 0x02,
              "no key on a major-2 keyboard: unpaired after one major-1 hello: " + b.State());
        b.Run(55000);
        Check(b.Count(0x01) == 1, "then a minute of rest");
        b.Run(6000);
        Check(b.Count(0x01) == 2 && b.State() == "unpaired", "then major 1 again");
    }
    {
        Bench b({Repo("ikarosu.json"), Repo("ikarosu-v1.json")});
        Paired(b);
        b.Run(500);
        Check(b.State() == "held" && b.link.translator().id == "ikarosu", "a major-2 keyboard: the major-2 translator");
    }
}

// Forget this keyboard (§3): unpair frees the slot, so pairing again takes the same one. The key is
// never dropped while the slot can still be freed later.
void Forget() {
    using How = Link::Forgotten::How;
    using Wait = Link::ForgetWait::Kind;
    const tide::Bytes other(32, 9);
    {
        Bench b({Repo("ikarosu.json")});
        b.kb.slots[0] = other;
        Paired(b, 1);
        b.Run(500);
        CheckEq(b.State(), "held", "forget: held before");
        b.link.Forget(b.now, "ikarosu");
        Check(b.link.HasKey("ikarosu") && b.link.forgetting() && !b.link.TakeForgotten(),
              "forget: the key stays until the keyboard answers");
        const size_t from = b.sent.size();
        b.Run(500);
        const auto f = b.link.TakeForgotten();
        Check(f && f->how == How::kFreed && f->translator == "ikarosu" && !b.link.HasKey("ikarosu") && !b.link.forgetting(),
              "forget: the keyboard freed the slot, the key is dropped (" + b.link.TakeNote() + ")");
        Check(b.kb.slots[1].empty() && b.kb.slots[0] == other, "forget: slot 1 only is erased");
        Check(b.Count(0x01, from) == 1 && b.Count(0x22, from) == 1 && b.Count(0x02, from) == 0,
              "forget: one hello, one unpair, no auth");
        tide::Bytes unpair;
        for (size_t i = from; i < b.sent.size(); ++i) {
            if (b.sent[i][3] == 0x22) unpair = b.sent[i];
        }
        Check(unpair.size() == 64 && unpair[4] == 0x11 && unpair[5] == 1, "forget: unpair names the stored slot");
        CheckEq(b.State(), "unpaired", "forget: unpaired after");
        b.kb.presence = true;
        Check(b.link.StartPair(b.now, false), "forget: pairing again starts");
        b.Run(1000);
        Check(b.results.size() == 1 && b.results[0].outcome == Link::PairResult::Outcome::kOk && b.results[0].key.slot == 1,
              "forget: pairing again takes slot 1");
    }
    {
        // A v2.0 keyboard has no unpair one: freeing is impossible, so the key is dropped, the slot kept.
        Bench b({Repo("ikarosu.json")});
        b.kb.unpair_one = false;
        Paired(b, 2);
        b.Run(500);
        CheckEq(b.State(), "held", "forget, v2.0: held before");
        b.link.Forget(b.now, "ikarosu");
        b.Run(500);
        const auto f = b.link.TakeForgotten();
        Check(f && f->how == How::kImpossible && !b.link.HasKey("ikarosu") && b.kb.slots[2] == tide::Bytes(32, 0x42) &&
                  b.Count(0x22) == 0,
              "forget, v2.0: impossible: key dropped, slot kept, no unpair sent");
        CheckEq(b.State(), "unpaired", "forget, v2.0: unpaired after");
    }
    {
        // No answer: the forget waits through §5's retries; the key is never dropped on a clock.
        Bench b({Repo("ikarosu.json")});
        Paired(b, 0);
        b.mute = true;
        b.link.Forget(b.now, "ikarosu");
        b.Run(30000);
        const auto w = b.link.Waiting();
        Check(b.link.HasKey("ikarosu") && b.link.forgetting() && !b.link.TakeForgotten() && w && w->kind == Wait::kSilent,
              "forget, no answer: the key is kept, silent");
        b.mute = false;
        b.Run(40000);
        const auto f = b.link.TakeForgotten();
        Check(f && f->how == How::kFreed && b.kb.slots[0].empty(), "forget, no answer: freed once the keyboard answers");
    }
    {
        // A conflicting program: nothing is sent, the key kept; once it quits, the slot is freed.
        Bench b({Repo("ikarosu.json"), Repo("ikarosu-v1.json")});
        const Translator t = Repo("ikarosu.json");
        Paired(b, 3);
        b.Run(500);
        CheckEq(b.State(), "held", "forget, conflict: held before");
        b.conflict = &t.conflicts[0];
        b.Run(300);
        const size_t n = b.sent.size();
        b.link.Forget(b.now, "ikarosu");
        b.Run(120000);
        const auto w = b.link.Waiting();
        Check(b.sent.size() == n && b.link.HasKey("ikarosu") && w && w->kind == Wait::kConflict && w->detail == "HHKB Keymap Tool",
              "forget, conflict: nothing sent, the key kept, the program named");
        b.conflict = nullptr;
        b.Run(1000);
        const auto f = b.link.TakeForgotten();
        Check(f && f->how == How::kFreed && b.kb.slots[3].empty() && !b.link.HasKey("ikarosu"),
              "forget, conflict: freed once the program quit");
    }
    {
        // Cancelled while it waits: the key is used again, the session comes back.
        Bench b({Repo("ikarosu.json")});
        const Translator t = Repo("ikarosu.json");
        b.host.take = {"Lang1"};
        Paired(b, 0);
        b.conflict = &t.conflicts[0];
        b.link.Forget(b.now, "ikarosu");
        b.Run(1000);
        Check(b.link.phase() == Link::Phase::kConflict && b.link.take().empty(), "forget, cancel: pending, nothing taken");
        Check(!b.link.StartPair(b.now, false), "forget: no pairing while it is pending");
        b.link.CancelForget();
        b.conflict = nullptr;
        b.Run(1000);
        Check(b.State() == "held" && b.link.HasKey("ikarosu") && !b.link.forgetting() && !b.link.TakeForgotten() &&
                  !b.kb.slots[0].empty() && !b.link.Waiting(),
              "forget, cancel: the key kept, held again");
    }
    {
        // blocked: it waits retry_ms; erasing every pairing may run, and ends the forget.
        Bench b({Repo("ikarosu.json")});
        Paired(b, 0);
        b.Run(500);
        b.kb.OtherCommand(static_cast<std::uint32_t>(b.now));
        b.link.Forget(b.now, "ikarosu");
        b.Run(2000);
        const auto w = b.link.Waiting();
        Check(w && w->kind == Wait::kBlocked && b.link.HasKey("ikarosu"), "forget, blocked: it waits, the key kept");
        b.kb.presence = true;
        Check(b.link.StartPair(b.now, true), "forget: an erase may run");
        const auto p = b.link.Waiting();
        Check(p && p->kind == Wait::kPairing, "forget: the erase goes first");
        b.Run(1000);
        const auto f = b.link.TakeForgotten();
        Check(f && f->how == How::kFreed && !b.link.forgetting() && !b.link.HasKey("ikarosu"),
              "forget: erasing every pairing ends it");
    }
    {
        // An error answer (the keyboard couldn't write the slot): pending, again a minute later.
        Bench b({Repo("ikarosu.json")});
        Paired(b, 1);
        b.kb.unpair_fails = 1;
        b.link.Forget(b.now, "ikarosu");
        b.Run(30000);
        const auto w = b.link.Waiting();
        Check(w && w->kind == Wait::kAnswered && w->detail == "unsupported" && b.link.HasKey("ikarosu") && b.Count(0x22) == 1,
              "forget, an error answer: the key kept, the status named");
        b.kb.unpair_fails = -1;
        b.Run(31000);
        const auto f = b.link.TakeForgotten();
        Check(f && f->how == How::kFreed && b.kb.slots[1].empty(), "forget, an error answer: freed when tried again");
    }
    {
        // No slot holds the key: each is tried, then the key goes, with nothing to free.
        Bench b({Repo("ikarosu.json")});
        b.link.SetKey("ikarosu", PairKey{2, tide::Bytes(32, 0x42)});
        b.link.Forget(b.now, "ikarosu");
        b.Run(5000);
        std::vector<int> tried;
        for (const auto& r : b.sent) {
            if (r[3] == 0x22) tried.push_back(r[5]);
        }
        const auto f = b.link.TakeForgotten();
        Check(f && f->how == How::kNotHeld && !b.link.HasKey("ikarosu") && tried == std::vector<int>{2, 0, 1, 3},
              "forget, no slot holds the key: each tried once, then dropped");
    }
    {
        // The same key again (the hub reads the file every scan) changes nothing; none ends it.
        Bench b({Repo("ikarosu.json")});
        Paired(b, 0);
        b.mute = true;
        b.link.Forget(b.now, "ikarosu");
        b.link.SetKey("ikarosu", PairKey{0, tide::Bytes(32, 0x42)});
        Check(b.link.forgetting() && b.link.HasKey("ikarosu"), "forget: the same key read again changes nothing");
        b.link.SetKey("ikarosu", std::nullopt);
        Check(!b.link.forgetting() && !b.link.HasKey("ikarosu") && !b.link.TakeForgotten(),
              "forget: the key removed elsewhere: nothing left to forget here");
    }
}

void Pairing() {
    using Outcome = Link::PairResult::Outcome;
    // Every slot is used: bad-value, said as such.
    {
        Bench b({Repo("ikarosu.json")});
        for (auto& s : b.kb.slots) s = tide::Bytes(32, 0x11);
        b.kb.presence = true;
        b.link.StartPair(b.now, false);
        b.Run(200);
        Check(b.results.size() == 1 && b.results[0].outcome == Outcome::kFull, "every slot used: full");
        CheckEq(b.State(), "unpaired", "still unpaired");
        Check(!b.link.HasKey("ikarosu"), "and K is dropped");
    }
    // No confirmation within 60 s.
    {
        Bench b({Repo("ikarosu.json")});
        b.link.StartPair(b.now, false);
        b.Run(59000);
        Check(b.results.empty(), "still asking after 59 s");
        b.Run(1500);
        Check(b.results.size() == 1 && b.results[0].outcome == Outcome::kTimeout, "60 s: not confirmed");
        const int asked = b.Count(0x20);
        Check(asked >= 118 && asked <= 121, "pair every 500 ms: " + std::to_string(asked));
    }
    // The keyboard refuses tide now: blocked. (ikarosu's pair isn't held back by its backstop.)
    {
        Bench b({Repo("ikarosu.json")});
        b.link.StartPair(b.now, false);
        const auto pair = b.TickOnce();
        Check(pair && (*pair)[3] == 0x20 && (*pair)[4] == 32, "pair, with K");
        b.Deliver(Report({0x55, 0x55, 0xF1, 4, 0x20, 0}));
        Check(b.results.size() == 1 && b.results[0].outcome == Outcome::kBlocked, "blocked");
        b.results.clear();
        b.kb.OtherCommand(static_cast<std::uint32_t>(b.now));
        b.kb.presence = true;
        b.link.StartPair(b.now, false);
        b.Run(100);
        Check(b.results.size() == 1 && b.results[0].outcome == Outcome::kOk, "and then paired");
        // A reply to no pair of ours is someone else's.
        b.results.clear();
        b.link.StartPair(b.now, true);
        b.Deliver(Report({0x55, 0x55, 0xF1, 0, 0x21, 0}));
        Check(b.results.empty(), "an unpair_all reply nobody asked for is ignored");
    }
    // No major-2 translator: nothing to pair.
    {
        Bench b({Repo("ikarosu-v1.json")});
        Check(!b.link.StartPair(b.now, false), "a major-1 keyboard can't be paired");
    }
}

// --- the pairing keys' files

void KeyFiles() {
    const fs::path dir = fs::temp_directory_path() / ("bada-tide-keys-" + std::to_string(getpid())) / "state/bada/tide-keys";
    fs::remove_all(dir.parent_path().parent_path());
    std::string error;
    PairKey key{2, tide::Bytes(32, 0x5C)};
    Check(SaveKey(dir, "ikarosu", key, &error), "a key is stored: " + error);
    struct stat st = {};
    stat(dir.c_str(), &st);
    Check((st.st_mode & 0777) == 0700, "the folder is the user's only");
    stat((dir / "ikarosu.key").c_str(), &st);
    Check((st.st_mode & 0777) == 0600 && st.st_size == 33, "the file too, 33 bytes");
    const auto loaded = LoadKey(dir, "ikarosu");
    Check(loaded && *loaded == key, "and reads back");
    Check(std::distance(fs::directory_iterator(dir), fs::directory_iterator()) == 1, "no temporary file is left");
    key.slot = 3;
    Check(SaveKey(dir, "ikarosu", key, &error) && LoadKey(dir, "ikarosu")->slot == 3, "replaced whole");
    chmod(dir.c_str(), 0755);
    SaveKey(dir, "other", key, &error);
    stat(dir.c_str(), &st);
    Check((st.st_mode & 0777) == 0700, "a folder with looser permissions is made the user's only");
    std::ofstream(dir / "short.key") << "abc";
    Check(!LoadKey(dir, "short").has_value(), "a file that isn't a key is none");
    Check(!LoadKey(dir, "none").has_value(), "no file: no key");
    Check(ForgetKey(dir, "ikarosu", &error) && !fs::exists(dir / "ikarosu.key"), "forget deletes it");
    Check(ForgetKey(dir, "ikarosu", &error), "forgetting twice is fine");
    const std::string home = std::getenv("HOME") ? std::getenv("HOME") : "";
    setenv("XDG_STATE_HOME", "/somewhere/state", 1);
    CheckEq(KeysDir().string(), "/somewhere/state/bada/tide-keys", "$XDG_STATE_HOME");
    unsetenv("XDG_STATE_HOME");
    setenv("HOME", "/home/me", 1);
    CheckEq(KeysDir().string(), "/home/me/.local/state/bada/tide-keys", "or ~/.local/state");
    setenv("HOME", home.c_str(), 1);
    fs::remove_all(dir.parent_path().parent_path().parent_path());
}

// --- the hub, on a keyboard of the test's own

struct Fake {
    fs::path root;
    int master = -1;

    Fake() {
        root = fs::temp_directory_path() / ("bada-tide-test-" + std::to_string(getpid()));
        fs::remove_all(root);
        fs::create_directories(root / "sys/hidraw7/device");
        fs::create_directories(root / "sys/hidraw6/device");
        fs::create_directories(root / "dev");
        fs::create_directories(root / "config/tide");
        fs::create_directories(root / "proc/4242");
        Write(root / "sys/hidraw7/device/uevent", "DRIVER=hid-generic\nHID_ID=0003:000004FE:00000022\nHID_NAME=PFU\n");
        Write(root / "sys/hidraw7/device/report_descriptor", std::string(kVendor.begin(), kVendor.end()));
        Write(root / "sys/hidraw7/device/product", "HHKB-Hybrid\n");  // a USB device's, a few folders up in sysfs
        Write(root / "sys/hidraw6/device/uevent", "HID_ID=0003:000004FE:00000022\n");
        Write(root / "sys/hidraw6/device/report_descriptor", std::string(kKeyboard.begin(), kKeyboard.end()));
        Write(root / "proc/4242/comm", "fcitx5\n");
        // The keyboard: a pseudo-terminal in raw mode, its other end where /dev/hidraw7 would be.
        master = posix_openpt(O_RDWR | O_NOCTTY);
        grantpt(master);
        unlockpt(master);
        const std::string slave = ptsname(master);
        termios raw;
        const int s = open(slave.c_str(), O_RDWR | O_NOCTTY);
        tcgetattr(s, &raw);
        cfmakeraw(&raw);
        tcsetattr(s, TCSANOW, &raw);
        close(s);
        fs::create_symlink(slave, root / "dev/hidraw7");
    }
    ~Fake() {
        if (master >= 0) close(master);
        fs::remove_all(root);
    }
    static void Write(const fs::path& p, const std::string& text) {
        std::ofstream out(p, std::ios::binary);
        out << text;
    }
    // A report the hub sent: 65 bytes, the report id first.
    std::optional<std::vector<std::uint8_t>> Sent(int ms = 1000) {
        std::vector<std::uint8_t> out;
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (out.size() < 65 && std::chrono::steady_clock::now() < end) {
            pollfd p{master, POLLIN, 0};
            if (poll(&p, 1, 20) <= 0) continue;
            std::uint8_t b[65];
            const ssize_t n = read(master, b, 65 - out.size());
            if (n > 0) out.insert(out.end(), b, b + n);
        }
        if (out.size() != 65) return std::nullopt;
        return out;
    }
    // One report from the keyboard. A pseudo-terminal keeps no report apart from the next, as
    // hidraw does: the hub reads each before the next goes (Settle).
    void Answer(const std::vector<std::uint8_t>& report) {
        if (write(master, report.data(), report.size()) != static_cast<ssize_t>(report.size())) {
            Check(false, "the keyboard answered");
        }
    }
};

// Runs the hub's loop until `done` or `ms` passed.
template <typename F>
void Run(TideHub& hub, int ms, F done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!done() && std::chrono::steady_clock::now() < end) {
        pollfd p{hub.fd(), POLLIN, 0};
        if (poll(&p, 1, 20) > 0) hub.Dispatch();
    }
}

// The keyboard answers, and the hub reads it.
void Answer(Fake& fake, TideHub& hub, const std::vector<std::uint8_t>& report) {
    fake.Answer(report);
    Run(hub, 100, [] { return false; });
}

void Hub() {
    Fake fake;
    std::string translator = kIkarosu;
    Fake::Write(fake.root / "config/tide/ikarosu.json", translator);
    Fake::Write(fake.root / "config/tide/broken.json", "{\"format\": \"nope\"}");
    std::vector<Link::Key> keys;
    int changes = 0;
    TideHub::Options options;
    options.settings_dir = fake.root / "config";
    options.sys_dir = fake.root / "sys";
    options.dev_dir = fake.root / "dev";
    options.proc_dir = fake.root / "proc";
    options.key = [&](const Link::Key& k) { keys.push_back(k); };
    options.changed = [&] { ++changes; };
    TideHub hub(std::move(options));
    Check(hub.fd() >= 0, "the hub has a descriptor to wait on");
    const std::string status = hub.Status();
    Check(status.find("\"translator\":\"ikarosu\"") != std::string::npos, "the vendor channel is linked: " + status);
    Check(status.find("tide/broken.json") != std::string::npos, "a broken translator is a problem");
    Check(status.find("hidraw6") == std::string::npos, "the keyboard interface isn't opened");

    // hello, with the report id 0 first.
    Host host;
    host.take = {"Convert", "Lang1"};
    hub.SetHost(host);
    Run(hub, 300, [] { return false; });
    auto sent = fake.Sent();
    Check(sent && (*sent)[0] == 0 && std::vector<std::uint8_t>(sent->begin() + 1, sent->end()) ==
                                         Report({0xAA, 0xAA, 0xF1, 0x01, 0x02, 1, 0}),
          "hello went out");
    fake.Answer(Report({0x55, 0x55, 0xF1, 0, 1, 6, 1, 0, 0x11, 0xB8, 0x0B}));
    Run(hub, 500, [&] { return hub.Status().find("\"state\":\"held\"") != std::string::npos; });
    Check(hub.Status().find("\"state\":\"held\"") != std::string::npos, "the lease is held: " + hub.Status());
    sent = fake.Sent();
    Check(sent && (*sent)[1] == 0xAA && (*sent)[4] == 0x02 && (*sent)[9] == (4 | 32), "the state, taking 変換 and Lang1");
    Answer(fake, hub, Report({0x55, 0x55, 0xF1, 0, 2, 6}));

    // A change goes at once.
    host.mode = Mode::kHenkan;
    hub.SetHost(host);
    sent = fake.Sent(300);
    Check(sent && (*sent)[6] == 1, "henkan, at once");
    Answer(fake, hub, Report({0x55, 0x55, 0xF1, 0, 2, 6}));

    // A taken key comes to the frontend.
    fake.Answer(Report({0x55, 0x55, 0xF1, 0, 0x10, 9, 138, 1, 0x01, 0, 0, 0, 0, 0, 0}));
    Run(hub, 500, [&] { return !keys.empty(); });
    Check(keys.size() == 1 && keys[0].code == "Convert" && keys[0].down && keys[0].mods.ctrl, "変換 down, with Control");

    // A conflicting program pauses the link.
    std::string conflicted = translator;
    conflicted.replace(conflicted.find("[\"hhkb-keymap-tool\"]"), 20, "[\"keymap-thing\"]");
    Fake::Write(fake.root / "config/tide/ikarosu.json", conflicted);
    Fake::Write(fake.root / "proc/4242/comm", "keymap-thing\n");
    hub.Reload();
    Run(hub, 600, [&] { return hub.Status().find("\"state\":\"conflict\"") != std::string::npos; });
    Check(hub.Status().find("\"conflict\":\"pfu-hhkb-keymap-tool\"") != std::string::npos,
          "paused while the program runs: " + hub.Status());

    // Unplugged: the link goes.
    fs::remove_all(fake.root / "sys/hidraw7");
    Run(hub, 2600, [&] { return hub.Status().find("ikarosu") == std::string::npos; });
    Check(hub.Status().find("\"links\":[]") != std::string::npos, "unplugged: no link");
    Check(changes > 0, "the frontend heard of the changes");
}

// --- the hub on major 2, with ikarosu's keyboard side behind the pseudo-terminal

// What the hub sends goes to the keyboard; its answers and events come back one report at a time,
// each once the hub has read the one before.
struct Wire {
    Fake& fake;
    Keyboard& kb;
    TideHub& hub;
    int slave = -1;
    tide::Bytes in;
    std::deque<tide::Bytes> out;

    Wire(Fake& f, Keyboard& k, TideHub& h) : fake(f), kb(k), hub(h) {
        slave = open(ptsname(fake.master), O_RDWR | O_NOCTTY | O_NONBLOCK);
    }
    ~Wire() {
        if (slave >= 0) close(slave);
    }
    static std::uint32_t Clock() {
        return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch())
                                              .count());
    }
    template <typename F>
    void Run(int ms, F done) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (!done() && std::chrono::steady_clock::now() < end) {
            pollfd p[2] = {{hub.fd(), POLLIN, 0}, {fake.master, POLLIN, 0}};
            poll(p, 2, 10);
            if (p[0].revents & POLLIN) hub.Dispatch();
            if (p[1].revents & POLLIN) {
                std::uint8_t b[256];
                const ssize_t n = read(fake.master, b, sizeof(b));
                if (n > 0) in.insert(in.end(), b, b + n);
            }
            while (in.size() >= 65) {
                const tide::Bytes req(in.begin() + 1, in.begin() + 65);  // after the report id
                in.erase(in.begin(), in.begin() + 65);
                if (const auto a = kb.Handle(req, Clock())) out.push_back(*a);
            }
            while (const auto e = kb.NextEvent(Clock())) out.push_back(*e);
            int pending = 0;
            ioctl(slave, FIONREAD, &pending);
            if (!out.empty() && pending == 0) {
                fake.Answer(out.front());
                out.pop_front();
            }
        }
    }
    void Run(int ms) {
        Run(ms, [] { return false; });
    }
};

void HubV2() {
    Fake fake;
    Fake::Write(fake.root / "config/tide/ikarosu.json", ReadFile(std::string(BADA_ROOT) + "/tide/ikarosu.json"));
    const fs::path keys = fake.root / "state/bada/tide-keys";
    std::vector<Link::Key> pressed;
    std::vector<std::string> said;
    int changes = 0;
    TideHub::Options options;
    options.settings_dir = fake.root / "config";
    options.sys_dir = fake.root / "sys";
    options.dev_dir = fake.root / "dev";
    options.proc_dir = fake.root / "proc";
    options.keys_dir = keys;
    options.key = [&](const Link::Key& k) { pressed.push_back(k); };
    options.changed = [&] { ++changes; };
    options.pairing = [&](const std::string& message, bool) { said.push_back(message); };
    TideHub hub(std::move(options));
    Keyboard kb;
    Wire wire(fake, kb, hub);
    Host host;
    host.take = {"Convert", "Lang1"};
    hub.SetHost(host);
    const auto has = [&](const std::string& s) { return hub.Status().find(s) != std::string::npos; };

    // No key: unpaired, and the keyboard hears nothing.
    wire.Run(1200);
    Check(has("\"state\":\"unpaired\"") && has("\"paired\":false"), "unpaired: " + hub.Status());
    Check(kb.handled == 0, "nothing sent without a key");
    auto list = hub.Keyboards();
    Check(list.size() == 1 && list[0].translator == "ikarosu" && list[0].connected && !list[0].paired,
          "the keyboard is listed to pair");

    // Pair: the prompt first, then pair every 500 ms until the keyboard confirms.
    hub.Pair("ikarosu");
    Check(!said.empty() && said[0].find("Hold A S D F (and nothing else) on the keyboard for 2 seconds.") != std::string::npos &&
              said[0].find("A S D F held 2 s, nothing else") != std::string::npos,
          "the prompt: " + (said.empty() ? std::string() : said[0]));
    wire.Run(1100);
    Check(has("\"state\":\"pairing\"") && said.size() == 1 && kb.handled >= 2, "pairing, asking again");
    Check(hub.Keyboards()[0].busy, "busy while pairing");
    Check(hub.Keyboards()[0].name == "HHKB-Hybrid", "the menu names the keyboard by its USB product name");
    kb.presence = true;
    wire.Run(1500, [&] { return said.size() >= 2; });
    kb.presence = false;
    Check(said.size() == 2 && said[1].find("Paired with HHKB-Hybrid,") == 0 &&
              said[1].find("in slot 0.") != std::string::npos,
          "the outcome: " + (said.size() > 1 ? said[1] : std::string()));
    struct stat st = {};
    Check(stat(keys.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700, "the keys' folder: 0700");
    Check(stat((keys / "ikarosu.key").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600 && st.st_size == 33,
          "the key's file: 0600, 33 bytes");
    const auto stored = LoadKey(keys, "ikarosu");
    Check(stored && stored->slot == 0 && stored->key == kb.slots[0], "the key stored is the keyboard's");

    // Held, with the session of §4.
    wire.Run(2000, [&] { return has("\"state\":\"held\""); });
    Check(has("\"state\":\"held\"") && has("\"paired\":true") && has("\"version\":\"2.1\""), "held: " + hub.Status());
    wire.Run(300);
    Check(kb.take() == (4 | 32), "the keyboard takes 変換 and かな");
    kb.Key(0x8A, true, 0x01, Wire::Clock());
    wire.Run(1000, [&] { return !pressed.empty(); });
    Check(pressed.size() == 1 && pressed[0].code == "Convert" && pressed[0].down && pressed[0].mods.ctrl,
          "変換 down, with Control, decrypted");
    kb.Key(0x8A, false, 0, Wire::Clock());
    wire.Run(1000, [&] { return pressed.size() >= 2; });
    Check(pressed.size() == 2 && !pressed[1].down, "and up");
    wire.Run(2500);
    Check(has("\"state\":\"held\""), "renewed: still held");
    Check(hub.Keyboards()[0].paired && !hub.Keyboards()[0].busy, "listed as paired");

    // Forget: the keyboard frees the slot (unpair), then the key's file goes, and the link is unpaired.
    said.clear();
    hub.Forget("ikarosu");
    Check(fs::exists(keys / "ikarosu.key") && hub.Keyboards()[0].forgetting,
          "forget: the file stays until the keyboard freed the slot");
    wire.Run(2000, [&] { return said.size() >= 2; });
    Check(said.size() == 2 && said[0].find("Freeing bada's slot on HHKB-Hybrid") == 0 &&
              said[1].find("the keyboard freed its slot") != std::string::npos,
          "said: " + (said.empty() ? std::string() : said.back()));
    Check(kb.slots[0].empty() && !fs::exists(keys / "ikarosu.key"), "the keyboard's slot 0 is free, the file gone");
    wire.Run(300);
    const int handled = kb.handled;
    wire.Run(1500);
    Check(has("\"state\":\"unpaired\"") && kb.handled == handled && !hub.Keyboards()[0].forgetting,
          "unpaired, and nothing more is sent");
    Check(changes > 0, "the frontend heard of the changes");
}

// The command line's side of a request (§3): connects, sends one line, and reads the answers.
struct Asker {
    int fd = -1;
    std::string got;
    Asker(const fs::path& socket_path, const std::string& line) {
        fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        sockaddr_un a = {};
        a.sun_family = AF_UNIX;
        std::copy(socket_path.native().begin(), socket_path.native().end(), a.sun_path);
        if (connect(fd, reinterpret_cast<const sockaddr*>(&a), sizeof(a)) != 0) {
            close(fd);
            fd = -1;
            return;
        }
        if (!line.empty() && write(fd, line.data(), line.size()) != static_cast<ssize_t>(line.size())) {
            Check(false, "the request went");
        }
    }
    ~Asker() {
        if (fd >= 0) close(fd);
    }
    // Reads what has come; true once the hub closed the connection.
    bool Closed() {
        for (;;) {
            pollfd p{fd, POLLIN, 0};
            if (fd < 0 || poll(&p, 1, 0) <= 0) return false;
            char b[512];
            const ssize_t n = read(fd, b, sizeof(b));
            if (n <= 0) return true;
            got.append(b, static_cast<size_t>(n));
        }
    }
    std::vector<json::Value> Lines() const {
        std::vector<json::Value> out;
        std::istringstream in(got);
        std::string line;
        while (std::getline(in, line)) {
            if (auto v = json::Parse(line)) out.push_back(std::move(*v));
        }
        return out;
    }
};

void HubRequests() {
    Fake fake;
    // The repository's translator, with a Linux name for its conflict.
    std::string translator = ReadFile(std::string(BADA_ROOT) + "/tide/ikarosu.json");
    const std::string windows = "\"windows\": {";
    translator.insert(translator.find(windows), "\"linux\": {\"process\": [\"hhkb-keymap-tool\"]}, ");
    Fake::Write(fake.root / "config/tide/ikarosu.json", translator);
    const fs::path keys = fake.root / "state/bada/tide-keys";
    const fs::path sock = fake.root / "run/bada/tide.sock";
    std::vector<std::string> said;
    TideHub::Options options;
    options.settings_dir = fake.root / "config";
    options.sys_dir = fake.root / "sys";
    options.dev_dir = fake.root / "dev";
    options.proc_dir = fake.root / "proc";
    options.keys_dir = keys;
    options.requests = sock;
    options.pairing = [&](const std::string& message, bool) { said.push_back(message); };
    auto hub = std::make_unique<TideHub>(std::move(options));
    Keyboard kb;
    Wire wire(fake, kb, *hub);
    hub->SetHost(Host{});
    struct stat st = {};
    Check(stat(sock.c_str(), &st) == 0 && S_ISSOCK(st.st_mode) && (st.st_mode & 0777) == 0600, "the socket: 0600");
    Check(stat(sock.parent_path().c_str(), &st) == 0 && (st.st_mode & 0777) == 0700, "its folder: 0700");
    wire.Run(1200);

    // Not a request: answered, and nothing is paired.
    {
        Asker bad(sock, "{\"do\": \"dance\"}\n");
        wire.Run(1000, [&] { return bad.Closed(); });
        const auto lines = bad.Lines();
        Check(lines.size() == 1 && lines[0].GetBool("done") && !lines[0].GetBool("ok", true) &&
                  lines[0].GetString("message").find("can't read the request") != std::string::npos,
              "a request it can't read: " + bad.got);
        Check(said.empty(), "nothing was started");
    }
    // A translator that isn't there.
    {
        Asker none(sock, "{\"do\": \"pair\", \"translator\": \"nope\"}\n");
        wire.Run(1000, [&] { return none.Closed(); });
        const auto lines = none.Lines();
        Check(lines.size() == 1 && !lines[0].GetBool("ok", true) &&
                  lines[0].GetString("message").find("No keyboard nope:") == 0,
              "no such keyboard: " + none.got);
    }
    // Silent: let go after a while, and nothing is paired.
    {
        Asker silent(sock, "");
        wire.Run(6000, [&] { return silent.Closed(); });
        Check(silent.Closed() && silent.got.empty(), "a client that asks nothing is let go");
    }
    // A second harness leaves the socket to the first.
    {
        TideHub::Options second;
        second.settings_dir = fake.root / "elsewhere";
        second.sys_dir = fake.root / "sys";
        second.dev_dir = fake.root / "dev";
        second.proc_dir = fake.root / "proc";
        second.keys_dir = keys;
        second.requests = sock;
        TideHub other(std::move(second));
    }
    Check(fs::exists(sock), "the first harness's socket stays");

    // Pair, with no translator named: the one connected keyboard. The prompt, then the outcome.
    said.clear();
    Asker pair(sock, "{\"do\": \"pair\"}\n");
    wire.Run(1500, [&] { pair.Closed(); return !pair.Lines().empty(); });
    auto lines = pair.Lines();
    Check(lines.size() == 1 && !lines[0].GetBool("done", true) &&
              lines[0].GetString("message").find("Hold A S D F") != std::string::npos,
          "the prompt comes first: " + pair.got);
    Check(said.size() == 1 && said[0] == lines[0].GetString("message"), "the menu's words, the same");
    kb.presence = true;
    wire.Run(2000, [&] { return pair.Closed(); });
    kb.presence = false;
    lines = pair.Lines();
    Check(lines.size() == 2 && lines[1].GetBool("done") && lines[1].GetBool("ok") &&
              lines[1].GetString("message").find("Paired with HHKB-Hybrid") == 0,
          "paired, and the connection closed: " + pair.got);
    Check(LoadKey(keys, "ikarosu").has_value(), "the key is kept");
    wire.Run(2000, [&] { return hub->Status().find("\"state\":\"held\"") != std::string::npos; });
    Check(hub->Status().find("\"state\":\"held\"") != std::string::npos, "held: " + hub->Status());

    // Forget, with no translator named: the one keyboard bada has a key for. The keyboard frees the slot.
    {
        Asker forget(sock, "{\"do\": \"forget\"}\n");
        wire.Run(3000, [&] { return forget.Closed(); });
        const auto f = forget.Lines();
        Check(f.size() == 2 && !f[0].GetBool("done", true) && f[1].GetBool("done") && f[1].GetBool("ok") &&
                  f[1].GetString("message").find("the keyboard freed its slot") != std::string::npos,
              "forgotten, the slot freed: " + forget.got);
        Check(!LoadKey(keys, "ikarosu").has_value() && kb.slots[0].empty(), "the key's file and the slot are gone");
    }
    // Nothing left to forget: named, it is done already; unnamed, there is no keyboard to pick.
    {
        Asker named(sock, "{\"do\": \"forget\", \"translator\": \"ikarosu\"}\n");
        wire.Run(1000, [&] { return named.Closed(); });
        const auto f = named.Lines();
        Check(f.size() == 1 && f[0].GetBool("ok") && f[0].GetString("message").find("nothing to forget") != std::string::npos,
              "named, nothing to forget: " + named.got);
        Asker unnamed(sock, "{\"do\": \"forget\"}\n");
        wire.Run(1000, [&] { return unnamed.Closed(); });
        const auto g = unnamed.Lines();
        Check(g.size() == 1 && !g[0].GetBool("ok", true) && g[0].GetString("message") == "bada has no key for any keyboard.",
              "unnamed, no keyboard to pick: " + unnamed.got);
    }
    // Pair again, then erase every pairing: the prompt, then the outcome, and bada's key goes too.
    {
        kb.presence = true;
        Asker again(sock, "{\"do\": \"pair\", \"translator\": \"ikarosu\"}\n");
        wire.Run(3000, [&] { return again.Closed(); });
        Check(again.Lines().size() == 2 && again.Lines()[1].GetBool("ok"), "paired again: " + again.got);
        wire.Run(2000, [&] { return hub->Status().find("\"state\":\"held\"") != std::string::npos; });
        Asker erase(sock, "{\"do\": \"erase\"}\n");
        wire.Run(3000, [&] { return erase.Closed(); });
        kb.presence = false;
        const auto e = erase.Lines();
        Check(e.size() == 2 && !e[0].GetBool("done", true) && e[0].GetString("message").find("Erasing every pairing") == 0 &&
                  e[1].GetBool("ok") && e[1].GetString("message").find("is erased") != std::string::npos,
              "erased: " + erase.got);
        Check(!LoadKey(keys, "ikarosu").has_value(), "bada's key went with them");
        bool any = false;
        for (const auto& s : kb.slots) any = any || !s.empty();
        Check(!any, "every slot on the keyboard is free");
    }
    // A forget while a conflicting program runs waits, says why once, and is cancelled.
    {
        kb.presence = true;
        Asker again(sock, "{\"do\": \"pair\", \"translator\": \"ikarosu\"}\n");
        wire.Run(3000, [&] { return again.Closed(); });
        kb.presence = false;
        wire.Run(2000, [&] { return hub->Status().find("\"state\":\"held\"") != std::string::npos; });
        fs::create_directories(fake.root / "proc/4343");
        Fake::Write(fake.root / "proc/4343/comm", "hhkb-keymap-tool\n");
        wire.Run(1000, [&] { return hub->Status().find("\"state\":\"conflict\"") != std::string::npos; });
        Asker forget(sock, "{\"do\": \"forget\"}\n");
        wire.Run(3000);
        const bool closed = forget.Closed();
        auto f = forget.Lines();
        Check(!closed && f.size() == 2 && !f[1].GetBool("done", true) &&
                  f[1].GetString("message").find("Forget is waiting: HHKB Keymap Tool is running.") == 0,
              "a forget in a conflict waits, and says why once: " + forget.got);
        Check(LoadKey(keys, "ikarosu").has_value() && !kb.slots[0].empty(), "the key and the slot stay");
        Asker pair(sock, "{\"do\": \"pair\"}\n");
        wire.Run(1000, [&] { return pair.Closed(); });
        Check(pair.Lines().size() == 1 && !pair.Lines()[0].GetBool("ok", true) &&
                  pair.Lines()[0].GetString("message").find("cancel the forget first") != std::string::npos,
              "no pairing while the forget waits: " + pair.got);
        Asker follow(sock, "{\"do\": \"forget\", \"translator\": \"ikarosu\"}\n");
        wire.Run(500);
        Check(!follow.Closed() && follow.Lines().size() == 1 &&
                  follow.Lines()[0].GetString("message").find("Forget is waiting: HHKB Keymap Tool") == 0,
              "a second forget follows the first: " + follow.got);
        Asker cancel(sock, "{\"do\": \"cancel\"}\n");
        wire.Run(1000, [&] { return cancel.Closed() && forget.Closed() && follow.Closed(); });
        f = forget.Lines();
        Check(cancel.Lines().size() == 1 && cancel.Lines()[0].GetBool("ok") && f.size() == 3 && f[2].GetBool("done") &&
                  !f[2].GetBool("ok", true) && f[2].GetString("message").find("is cancelled") != std::string::npos,
              "cancelled: ok for the cancel, not for the forget: " + cancel.got + " / " + forget.got);
        Check(LoadKey(keys, "ikarosu").has_value(), "the key is kept");
        Asker none(sock, "{\"do\": \"cancel\"}\n");
        wire.Run(1000, [&] { return none.Closed(); });
        Check(none.Lines().size() == 1 && !none.Lines()[0].GetBool("ok", true), "nothing to cancel: " + none.got);
        fs::remove_all(fake.root / "proc/4343");
        wire.Run(3000, [&] { return hub->Status().find("\"state\":\"held\"") != std::string::npos; });
        Check(hub->Status().find("\"state\":\"held\"") != std::string::npos, "held again with the key: " + hub->Status());
    }

    hub.reset();
    Check(!fs::exists(sock), "the socket goes with the harness");
}

}  // namespace

int main() {
    Templates();
    Translators();
    Lease();
    Descriptors();
    KeyCodes();
    Crypto();
    TranslatorsV2();
    PairedSession();
    OtherPrograms();
    Backoff();
    Pairing();
    Forget();
    KeyFiles();
    Hub();
    HubV2();
    HubRequests();
    return test::Finish("bada_tide_tests");
}
