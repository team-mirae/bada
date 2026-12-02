#include "tide.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

#include "tide_crypto.h"

namespace bada::tide {
namespace {

// A whole number in a JSON value, or nullopt.
std::optional<int> Int(const json::Value* v) {
    if (!v || !v->IsNumber() || std::floor(v->number) != v->number || std::fabs(v->number) > 2147483647.0) {
        return std::nullopt;
    }
    return static_cast<int>(v->number);
}

struct Bad {
    std::string why;
};

// A pointer, not a reference: GCC takes a reference returned with temporary arguments for one into
// them (-Wdangling-reference).
const json::Value* Obj(const json::Value& parent, const std::string& key, const std::string& what) {
    const json::Value* v = parent.Get(key);
    if (!v || !v->IsObject()) throw Bad{what + " is missing"};
    return v;
}

int IntOf(const json::Value& parent, const std::string& key, const std::string& what) {
    const std::optional<int> n = Int(parent.Get(key));
    if (!n) throw Bad{what + "." + key + " is missing"};
    return *n;
}

std::map<std::string, int> Ints(const json::Value* v, const std::string& what) {
    if (!v || !v->IsObject()) throw Bad{what + " is missing"};
    std::map<std::string, int> out;
    for (const auto& [k, item] : v->object) {
        const std::optional<int> n = Int(&item);
        if (!n) throw Bad{what + "." + k + " isn't a number"};
        out[k] = *n;
    }
    return out;
}

Template TemplateOf(const json::Value& parent, const std::string& key, const std::string& what) {
    const json::Value* v = parent.Get(key);
    std::optional<Template> t = v && v->IsString() ? Template::Parse(v->string) : std::nullopt;
    if (!t) throw Bad{what + "." + key + " isn't a template"};
    return *t;
}

bool Known(const std::string& key) {
    const std::vector<std::string>& keys = Keys();
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

// A slug (`ikarosu`, `dmk-hhkb-hybrid`): the id names the key's file (§3).
bool Slug(const std::string& id) {
    if (id.empty() || id.front() == '-' || id.back() == '-') return false;
    for (size_t i = 0; i < id.size(); ++i) {
        const char c = id[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (c == '-' && id[i - 1] != '-');
        if (!ok) return false;
    }
    return true;
}

// What a field of a message must be: a number (`width` 0: any width), or `width` bytes as they are.
struct Rule {
    const char* name;
    bool raw = false;
    int width = 0;
    bool required = false;
};

// Checks a template's fields against its message's (§8, "Fields"). A send template may hold only
// fields bada fills; a reply may hold others, which are read and ignored.
void CheckFields(const Template& t, const std::string& what, const std::vector<Rule>& rules, bool send) {
    for (const Template::Token& token : t.tokens()) {
        if (!token.field) continue;
        const auto rule = std::find_if(rules.begin(), rules.end(), [&](const Rule& r) { return token.name == r.name; });
        if (rule == rules.end()) {
            if (send) throw Bad{what + " has {" + token.name + "}, which bada doesn't fill"};
            continue;
        }
        if (rule->raw != token.raw || (rule->width && rule->width != token.width)) {
            const std::string want = rule->raw ? std::to_string(rule->width) + " bytes"
                                     : rule->width ? "a number of " + std::to_string(rule->width) + " bytes"
                                                   : "a number";
            throw Bad{what + "'s {" + token.name + "} isn't " + want};
        }
    }
    for (const Rule& r : rules) {
        if (r.required && !t.Find(r.name)) throw Bad{what + " has no {" + std::string(r.name) + "}"};
    }
}

Bytes Le32(std::uint32_t v) {
    return {static_cast<std::uint8_t>(v), static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v >> 16),
            static_cast<std::uint8_t>(v >> 24)};
}

Bytes Text(const char* s) { return Bytes(s, s + std::char_traits<char>::length(s)); }

// The nonce of E_R and E_E (§4): 'R' or 'E', three zeros, the counter, four zeros.
Bytes Nonce(char dir, std::uint32_t n) {
    Bytes nonce(12, 0);
    nonce[0] = static_cast<std::uint8_t>(dir);
    const Bytes c = Le32(n);
    std::copy(c.begin(), c.end(), nonce.begin() + 4);
    return nonce;
}

Bytes Cut(const crypto::Digest& d, size_t n) { return Bytes(d.begin(), d.begin() + static_cast<std::ptrdiff_t>(n)); }

constexpr std::uint64_t kAnswerMs = 1000;    // a reply answers a request of the last second (§4)
constexpr std::uint64_t kQuietMs = 2000;     // a link that hears nothing for this long takes nothing (§5)
constexpr std::uint64_t kAgainMs = 60000;    // unsupported, silent, an error: tried again after a minute
constexpr std::uint64_t kPairEveryMs = 500;  // pair and unpair_all, again while presence is needed (§3)
constexpr std::uint64_t kPairForMs = 60000;  // and for this long

}  // namespace

const std::vector<std::string>& Keys() {
    static const std::vector<std::string> keys = {"Backquote", "NonConvert", "Convert", "KanaMode",
                                                  "Lang2",     "Lang1",      "CapsLock"};
    return keys;
}

std::uint32_t KeyBits(const std::set<std::string>& keys) {
    std::uint32_t bits = 0;
    const std::vector<std::string>& all = Keys();
    for (size_t i = 0; i < all.size(); ++i) {
        if (keys.count(all[i])) bits |= 1u << i;
    }
    return bits;
}

std::set<std::string> KeysOf(std::uint32_t bits) {
    std::set<std::string> out;
    const std::vector<std::string>& all = Keys();
    for (size_t i = 0; i < all.size(); ++i) {
        if (bits & (1u << i)) out.insert(all[i]);
    }
    return out;
}

// --- templates

std::optional<Template> Template::Parse(std::string_view text) {
    Template t;
    size_t i = 0;
    while (i < text.size()) {
        while (i < text.size() && text[i] == ' ') ++i;
        if (i >= text.size()) break;
        size_t end = text.find(' ', i);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view part = text.substr(i, end - i);
        i = end;
        Token token;
        if (part.size() >= 2 && part.front() == '{' && part.back() == '}') {
            const std::string_view inner = part.substr(1, part.size() - 2);
            const size_t colon = inner.find(':');
            const std::string_view name = inner.substr(0, colon);
            if (name.empty()) return std::nullopt;
            for (const char c : name) {
                if (!((c >= 'a' && c <= 'z') || c == '_')) return std::nullopt;
            }
            token.field = true;
            token.name = std::string(name);
            if (colon != std::string_view::npos) {
                const std::string_view w = inner.substr(colon + 1);
                if (w == "le16") token.width = 2;
                else if (w == "le32") token.width = 4;
                else if (w == "be16") token.width = 2, token.big_endian = true;
                else if (w == "be32") token.width = 4, token.big_endian = true;
                else if (!w.empty() && w.size() <= 2 && w[0] >= '1' && w[0] <= '9' &&
                         std::all_of(w.begin(), w.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                    // A byte count: that many bytes, as they are (§8).
                    token.raw = true;
                    token.width = std::stoi(std::string(w));
                } else {
                    return std::nullopt;
                }
            }
        } else {
            if (part.size() != 2 || !std::isxdigit(static_cast<unsigned char>(part[0])) ||
                !std::isxdigit(static_cast<unsigned char>(part[1]))) {
                return std::nullopt;
            }
            token.byte = static_cast<std::uint8_t>(std::stoi(std::string(part), nullptr, 16));
        }
        t.tokens_.push_back(std::move(token));
    }
    if (t.tokens_.empty()) return std::nullopt;
    return t;
}

std::string Template::LiteralPrefix() const {
    std::string out;
    for (const Token& t : tokens_) {
        if (t.field) break;
        char hex[4];
        std::snprintf(hex, sizeof(hex), "%02X", t.byte);
        if (!out.empty()) out += ' ';
        out += hex;
    }
    return out;
}

const Template::Token* Template::Find(const std::string& name) const {
    for (const Token& t : tokens_) {
        if (t.field && t.name == name) return &t;
    }
    return nullptr;
}

std::optional<Bytes> Template::Encode(const Fields& fields, size_t size) const {
    Bytes out;
    for (const Token& t : tokens_) {
        if (!t.field) {
            out.push_back(t.byte);
            continue;
        }
        if (t.raw) {
            const auto it = fields.raw.find(t.name);
            if (it == fields.raw.end() || it->second.size() != static_cast<size_t>(t.width)) return std::nullopt;
            out.insert(out.end(), it->second.begin(), it->second.end());
            continue;
        }
        const auto it = fields.n.find(t.name);
        if (it == fields.n.end()) return std::nullopt;
        Bytes bytes;
        for (int b = 0; b < t.width; ++b) bytes.push_back(static_cast<std::uint8_t>((it->second >> (8 * b)) & 0xFF));
        if (t.big_endian) std::reverse(bytes.begin(), bytes.end());
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    if (out.size() > size) return std::nullopt;
    out.resize(size, 0);
    return out;
}

std::optional<Bytes> Template::Encode(const std::map<std::string, int>& fields, size_t size) const {
    Fields f;
    for (const auto& [k, v] : fields) f.n[k] = static_cast<std::uint32_t>(v);
    return Encode(f, size);
}

std::optional<Fields> Template::Decode(const Bytes& report) const {
    Fields fields;
    size_t i = 0;
    for (const Token& t : tokens_) {
        if (!t.field) {
            if (i >= report.size() || report[i] != t.byte) return std::nullopt;
            ++i;
            continue;
        }
        if (i + static_cast<size_t>(t.width) > report.size()) return std::nullopt;
        Bytes bytes(report.begin() + static_cast<std::ptrdiff_t>(i),
                    report.begin() + static_cast<std::ptrdiff_t>(i) + t.width);
        i += static_cast<size_t>(t.width);
        if (t.raw) {
            fields.raw[t.name] = std::move(bytes);
            continue;
        }
        if (t.big_endian) std::reverse(bytes.begin(), bytes.end());
        std::uint32_t v = 0;
        for (size_t b = 0; b < bytes.size(); ++b) v |= static_cast<std::uint32_t>(bytes[b]) << (8 * b);
        fields.n[t.name] = v;
    }
    return fields;
}

// --- §10

std::string Refused(const std::vector<std::pair<std::string, const Template*>>& sends, int report_size) {
    static const std::vector<std::string> pfu = {"AA AA E0", "AA AA E1", "AA AA E2", "AA AA E3", "AA AA E4",
                                                 "AA AA E5", "AA AA E6", "AA AA E7", "AA AA 86", "AA AA 04",
                                                 "AA AA 07", "AA AA 08", "AA AA D0"};
    static const std::vector<std::string> via = {"05", "07", "0B", "0C", "12", "13"};
    for (const auto& [name, t] : sends) {
        if (!t) continue;
        const std::string prefix = t->LiteralPrefix();
        for (const std::string& p : pfu) {
            if (prefix.rfind(p, 0) == 0) return name;
        }
        if (report_size == 32) {
            const std::string first = prefix.substr(0, prefix.find(' '));
            if (std::find(via.begin(), via.end(), first) != via.end()) return name;
        }
    }
    return {};
}

// --- translators

bool Translator::Match::Accepts(int version) const {
    if (version_min && version < *version_min) return false;
    if (version_max && version > *version_max) return false;
    return true;
}

std::optional<Translator> Translator::Parse(std::string_view text, std::string* problem, bool* denied) {
    if (denied) *denied = false;
    const std::optional<json::Value> parsed = json::Parse(text);
    try {
        if (!parsed || !parsed->IsObject()) throw Bad{"not a JSON object"};
        const json::Value& o = *parsed;
        if (o.GetString("format") != kFormat) throw Bad{std::string("format isn't ") + kFormat};
        Translator t;
        t.id = o.GetString("id");
        if (t.id.empty()) throw Bad{"id is missing"};
        if (!Slug(t.id)) throw Bad{"id isn't a slug (a-z, 0-9 and single hyphens)"};
        t.name = o.GetString("name", t.id);
        const json::Value& m = *Obj(o, "match", "match");
        t.match.vendor_id = IntOf(m, "vendor_id", "match");
        t.match.product_id = IntOf(m, "product_id", "match");
        t.match.usage_page = IntOf(m, "usage_page", "match");
        t.match.usage = IntOf(m, "usage", "match");
        t.match.report_size = IntOf(m, "report_size", "match");
        if (t.match.report_size <= 0 || t.match.report_size > 1024) throw Bad{"match.report_size is out of range"};
        t.match.version_min = Int(m.Get("version_min"));
        t.match.version_max = Int(m.Get("version_max"));
        const json::Value& version = *Obj(o, "version", "version");
        const std::optional<int> major = Int(version.Get("major"));
        if (!major || *major < kMinMajor || *major > kMaxMajor) throw Bad{"version.major isn't 1 or 2"};
        t.major = *major;
        t.minor = std::clamp(Int(version.Get("minor")).value_or(0), 0, 255);
        const bool v2 = t.major == 2;
        for (const char* only : {"security", "pair", "unpair_all", "unpair", "auth"}) {
            if (!v2 && o.Get(only)) throw Bad{std::string(only) + " is major 2's, and version.major is 1"};
        }

        const json::Value& hello = *Obj(o, "hello", "hello");
        const json::Value& state = *Obj(o, "state", "state");
        const json::Value& key = *Obj(o, "key", "key");
        t.hello_send = TemplateOf(hello, "send", "hello");
        t.hello_reply = TemplateOf(hello, "reply", "hello");
        t.state_send = TemplateOf(state, "send", "state");
        t.state_reply = TemplateOf(state, "reply", "state");
        t.key_recv = TemplateOf(key, "recv", "key");
        const Rule status{"status", false, 1, true};
        if (v2) {
            const json::Value& security = *Obj(o, "security", "security");
            if (security.GetString("scheme") != "paired-hmac-sha256-chacha20") {
                throw Bad{"security.scheme isn't paired-hmac-sha256-chacha20"};
            }
            t.security.pairing = security.GetString("pairing");
            t.security.slots = Int(security.Get("slots")).value_or(4);
            if (t.security.slots < 1 || t.security.slots > 255) throw Bad{"security.slots is out of range"};
            const json::Value& pair = *Obj(o, "pair", "pair");
            const json::Value& unpair = *Obj(o, "unpair_all", "unpair_all");
            const json::Value& auth = *Obj(o, "auth", "auth");
            t.pair_send = TemplateOf(pair, "send", "pair");
            t.pair_reply = TemplateOf(pair, "reply", "pair");
            t.unpair_all_send = TemplateOf(unpair, "send", "unpair_all");
            t.unpair_all_reply = TemplateOf(unpair, "reply", "unpair_all");
            if (o.Get("unpair")) {
                const json::Value& one = *Obj(o, "unpair", "unpair");
                t.unpair_send = TemplateOf(one, "send", "unpair");
                t.unpair_reply = TemplateOf(one, "reply", "unpair");
            }
            t.auth_send = TemplateOf(auth, "send", "auth");
            t.auth_reply = TemplateOf(auth, "reply", "auth");
            CheckFields(t.hello_send, "hello.send", {{"major"}, {"minor"}, {"nh", true, 16, true}}, true);
            CheckFields(t.hello_reply, "hello.reply",
                        {status, {"major"}, {"minor"}, {"features"}, {"lease_ms"}, {"nk", true, 16, true},
                         {"nh_echo", true, 4, true}},
                        false);
            CheckFields(*t.auth_send, "auth.send", {{"slot", false, 1, true}, {"tag", true, 16, true}}, true);
            CheckFields(*t.auth_reply, "auth.reply", {status, {"remaining_ms"}}, false);
            CheckFields(t.state_send, "state.send",
                        {{"ctr", false, 4, true}, {"mode"}, {"profile"}, {"caps"}, {"take"}, {"tag", true, 12, true}},
                        true);
            CheckFields(t.state_reply, "state.reply", {status, {"enc", true, 6, true}}, false);
            CheckFields(t.key_recv, "key.recv", {{"seq", false, 4, true}, {"enc", true, 8, true}}, false);
            CheckFields(*t.pair_send, "pair.send", {{"key", true, 32, true}}, true);
            CheckFields(*t.pair_reply, "pair.reply", {status, {"slot", false, 1, true}}, false);
            CheckFields(*t.unpair_all_send, "unpair_all.send", {}, true);
            CheckFields(*t.unpair_all_reply, "unpair_all.reply", {status}, false);
            if (t.unpair_send) {
                CheckFields(*t.unpair_send, "unpair.send", {{"slot", false, 1, true}, {"tag", true, 16, true}}, true);
                CheckFields(*t.unpair_reply, "unpair.reply", {status}, false);
            }
        } else {
            CheckFields(t.hello_send, "hello.send", {{"major"}, {"minor"}}, true);
            CheckFields(t.hello_reply, "hello.reply", {status, {"major"}, {"minor"}, {"features"}, {"lease_ms"}}, false);
            CheckFields(t.state_send, "state.send", {{"mode"}, {"profile"}, {"caps"}, {"take"}}, true);
            CheckFields(t.state_reply, "state.reply", {status}, false);
            CheckFields(t.key_recv, "key.recv",
                        {{"usage", false, 0, true}, {"edge"}, {"mods"}, {"seq"}, {"time_ms"}, {"flags"}}, false);
        }

        const json::Value& values = *Obj(o, "values", "values");
        t.status = Ints(values.Get("status"), "values.status");
        // Major 1 calls no-session no-lease (§2): the link uses one word for both.
        std::vector<const char*> statuses = {"ok", "unsupported", "bad-value", "blocked"};
        if (v2) statuses.insert(statuses.end(), {"no-session", "presence-needed", "auth-failed"});
        else statuses.push_back("no-lease");
        for (const char* s : statuses) {
            if (!t.status.count(s)) throw Bad{std::string("values.status.") + s + " is missing"};
        }
        if (!v2) {
            t.status["no-session"] = t.status["no-lease"];
            t.status.erase("no-lease");
        }
        t.mode = Ints(values.Get("mode"), "values.mode");
        if (!t.mode.count("muhenkan") || !t.mode.count("henkan")) throw Bad{"values.mode needs muhenkan and henkan"};
        t.profile_none = IntOf(values, "profile_none", "values");
        t.features = Ints(values.Get("features"), "values.features");
        t.usage = Ints(values.Get("usage"), "values.usage");
        t.take = Ints(values.Get("take"), "values.take");
        t.edge = Ints(values.Get("edge"), "values.edge");
        if (!t.edge.count("up") || !t.edge.count("down")) throw Bad{"values.edge needs up and down"};
        if (values.GetString("mods") != "hid") throw Bad{"values.mods isn't \"hid\""};
        for (const auto& [k, v] : t.usage) {
            if (!Known(k)) throw Bad{"values.usage." + k + " is no language key"};
        }
        for (const auto& [k, v] : t.take) {
            if (!Known(k)) throw Bad{"values.take." + k + " is no language key"};
        }
        if (const json::Value* flags = values.Get("flags")) t.dropped = Int(flags->Get("dropped")).value_or(0);
        t.retry_ms = Int(o.Get("retry_ms")).value_or(10000);
        if (const json::Value* list = o.Get("conflicts"); list && list->IsArray()) {
            for (const json::Value& c : list->array) {
                Conflict conflict;
                conflict.id = c.GetString("id");
                if (conflict.id.empty()) continue;
                conflict.name = c.GetString("name", conflict.id);
                conflict.reason = c.GetString("reason");
                const json::Value* match = c.Get("match");
                const json::Value* linux = match ? match->Get("linux") : nullptr;
                const json::Value* process = linux ? linux->Get("process") : nullptr;
                if (process && process->IsArray()) {
                    for (const json::Value& p : process->array) {
                        if (p.IsString() && !p.string.empty()) conflict.processes.push_back(p.string);
                    }
                }
                t.conflicts.push_back(std::move(conflict));
            }
        }
        // §10: every send template, the ones of pairing too.
        const std::string refused =
            Refused({{"hello", &t.hello_send},
                     {"state", &t.state_send},
                     {"auth", t.auth_send ? &*t.auth_send : nullptr},
                     {"pair", t.pair_send ? &*t.pair_send : nullptr},
                     {"unpair_all", t.unpair_all_send ? &*t.unpair_all_send : nullptr},
                     {"unpair", t.unpair_send ? &*t.unpair_send : nullptr}},
                    t.match.report_size);
        if (!refused.empty()) {
            if (denied) *denied = true;
            throw Bad{refused};
        }
        return t;
    } catch (const Bad& bad) {
        if (problem) *problem = bad.why;
        return std::nullopt;
    }
}

std::string Translator::ShortName() const {
    const size_t cut = name.find(" (");
    return cut == std::string::npos || cut == 0 ? name : name.substr(0, cut);
}

Bytes Translator::Hello(const Bytes& nh) const {
    Fields f;
    f.n = {{"major", static_cast<std::uint32_t>(major)}, {"minor", static_cast<std::uint32_t>(minor)}};
    if (major == 2) f.raw["nh"] = nh;
    return hello_send.Encode(f, static_cast<size_t>(match.report_size)).value_or(Bytes{});
}

Bytes Translator::Plain(const Host& host, const std::set<std::string>& keys) const {
    int mask = 0;
    for (const std::string& k : keys) {
        const auto it = take.find(k);
        if (it != take.end()) mask |= it->second;
    }
    const auto m = mode.find(host.mode == Mode::kHenkan ? "henkan" : "muhenkan");
    const int profile = host.profile < 0 ? profile_none : std::min(host.profile, 254);
    return {static_cast<std::uint8_t>(m == mode.end() ? 0 : m->second), static_cast<std::uint8_t>(profile),
            static_cast<std::uint8_t>(host.caps ? 1 : 0), static_cast<std::uint8_t>(mask)};
}

Bytes Translator::State(const Host& host, const std::set<std::string>& keys) const {
    const Bytes p = Plain(host, keys);
    return state_send.Encode({{"mode", p[0]}, {"profile", p[1]}, {"caps", p[2]}, {"take", p[3]}},
                             static_cast<size_t>(match.report_size))
        .value_or(Bytes{});
}

Bytes Translator::State(const Bytes& plain, std::uint32_t ctr, const Bytes& tag) const {
    Fields f;
    f.n = {{"ctr", ctr}, {"mode", plain[0]}, {"profile", plain[1]}, {"caps", plain[2]}, {"take", plain[3]}};
    f.raw["tag"] = tag;
    return state_send.Encode(f, static_cast<size_t>(match.report_size)).value_or(Bytes{});
}

Bytes Translator::Auth(int slot, const Bytes& tag) const {
    if (!auth_send) return {};
    Fields f;
    f.n["slot"] = static_cast<std::uint32_t>(slot);
    f.raw["tag"] = tag;
    return auth_send->Encode(f, static_cast<size_t>(match.report_size)).value_or(Bytes{});
}

Bytes Translator::Pair(const Bytes& key) const {
    if (!pair_send) return {};
    Fields f;
    f.raw["key"] = key;
    return pair_send->Encode(f, static_cast<size_t>(match.report_size)).value_or(Bytes{});
}

Bytes Translator::UnpairAll() const {
    if (!unpair_all_send) return {};
    return unpair_all_send->Encode(Fields{}, static_cast<size_t>(match.report_size)).value_or(Bytes{});
}

Bytes Translator::Unpair(int slot, const Bytes& tag) const {
    if (!unpair_send) return {};
    Fields f;
    f.n["slot"] = static_cast<std::uint32_t>(slot);
    f.raw["tag"] = tag;
    return unpair_send->Encode(f, static_cast<size_t>(match.report_size)).value_or(Bytes{});
}

std::string Translator::StatusName(const Fields& f) const {
    const auto s = f.n.find("status");
    if (s == f.n.end()) return "unknown";
    for (const auto& [word, v] : status) {
        if (static_cast<std::uint32_t>(v) == s->second) return word;
    }
    return "unknown";
}

bool Translator::KeyFrom(int u, int e, int hid, int flags, Incoming* in) const {
    for (const auto& [code, value] : usage) {
        if (value != u) continue;
        if (e != edge.at("down") && e != edge.at("up")) return false;
        in->kind = Incoming::Kind::kKey;
        in->code = code;
        in->down = e == edge.at("down");
        in->mods.ctrl = (hid & 0x11) != 0;
        in->mods.shift = (hid & 0x22) != 0;
        in->mods.alt = (hid & 0x44) != 0;
        in->mods.meta = (hid & 0x88) != 0;
        in->dropped = dropped != 0 && (flags & dropped) != 0;
        return true;
    }
    return false;
}

bool Translator::KeyOf(const Bytes& plain, Incoming* in) const {
    if (plain.size() < 8) return false;
    return KeyFrom(plain[0], plain[1], plain[2], plain[7], in);
}

Incoming Translator::Read(const Bytes& report) const {
    Incoming in;
    const auto get = [](const Fields& f, const char* name, int fallback = 0) {
        const auto it = f.n.find(name);
        return it == f.n.end() ? fallback : static_cast<int>(it->second);
    };
    const auto raw = [](const Fields& f, const char* name) {
        const auto it = f.raw.find(name);
        return it == f.raw.end() ? Bytes{} : it->second;
    };
    if (const auto f = key_recv.Decode(report)) {
        in.seq = static_cast<std::uint32_t>(get(*f, "seq"));
        if (major == 2) {
            in.kind = Incoming::Kind::kKey;
            in.enc = raw(*f, "enc");
            return in;
        }
        Incoming key = in;
        if (KeyFrom(get(*f, "usage", -1), get(*f, "edge"), get(*f, "mods"), get(*f, "flags"), &key)) return key;
        return in;
    }
    if (const auto f = hello_reply.Decode(report)) {
        in.kind = Incoming::Kind::kHello;
        in.status = StatusName(*f);
        const int have = get(*f, "features");
        for (const auto& [feature, bit] : features) {
            if (have & bit) in.features.insert(feature);
        }
        in.lease_ms = get(*f, "lease_ms", 3000);
        in.major = get(*f, "major", major);
        in.minor = get(*f, "minor", minor);
        in.nk = raw(*f, "nk");
        in.nh_echo = raw(*f, "nh_echo");
        return in;
    }
    if (const auto f = state_reply.Decode(report)) {
        in.kind = Incoming::Kind::kState;
        in.status = StatusName(*f);
        in.enc = raw(*f, "enc");
        return in;
    }
    const std::pair<const std::optional<Template>*, Incoming::Kind> more[] = {
        {&auth_reply, Incoming::Kind::kAuth},
        {&pair_reply, Incoming::Kind::kPair},
        {&unpair_all_reply, Incoming::Kind::kUnpairAll},
        {&unpair_reply, Incoming::Kind::kUnpair}};
    for (const auto& [t, kind] : more) {
        if (!*t) continue;
        if (const auto f = (*t)->Decode(report)) {
            in.kind = kind;
            in.status = StatusName(*f);
            in.remaining_ms = get(*f, "remaining_ms");
            in.slot = get(*f, "slot", -1);
            return in;
        }
    }
    return in;
}

const Translator::Conflict* Translator::Running(const std::set<std::string>& running) const {
    for (const Conflict& c : conflicts) {
        for (const std::string& p : c.processes) {
            if (running.count(p)) return &c;
        }
    }
    return nullptr;
}

// --- the link

const char* Link::PhaseName(Phase phase) {
    switch (phase) {
        case Phase::kConnecting: return "connecting";
        case Phase::kHeld: return "held";
        case Phase::kConflict: return "conflict";
        case Phase::kBlocked: return "blocked";
        case Phase::kUnsupported: return "unsupported";
        case Phase::kSilent: return "silent";
        case Phase::kUnpaired: return "unpaired";
        case Phase::kPairing: return "pairing";
        case Phase::kError: return "error";
    }
    return "error";
}

Link::Link(Translator translator, Random random) : Link(std::vector<Translator>{std::move(translator)}, std::move(random)) {}

Link::Link(std::vector<Translator> group, Random random) : group_(std::move(group)), random_(std::move(random)) {
    // The highest major first (§5); among equals, the order they came in (the files' names).
    std::stable_sort(group_.begin(), group_.end(), [](const Translator& a, const Translator& b) { return a.major > b.major; });
    Begin();
}

void Link::Note(std::string line) {
    if (!note_.empty()) note_ += "; ";
    note_ += line;
}

std::string Link::TakeNote() {
    std::string out;
    out.swap(note_);
    return out;
}

const Translator* Link::Pairable() const {
    for (const Translator& t : group_) {
        if (t.major == 2) return &t;
    }
    return nullptr;
}

// The translators to try, in order: every major-1 one, and a major-2 one only with a key no slot
// refused (§5).
std::vector<size_t> Link::Candidates() const {
    std::vector<size_t> out;
    for (size_t i = 0; i < group_.size(); ++i) {
        const Translator& t = group_[i];
        if (t.major == 1 || (random_ && keys_.count(t.id) && !rejected_.count(t.id))) out.push_back(i);
    }
    return out;
}

void Link::LoseLease() {
    take_.clear();
    down_.clear();
    outstanding_.clear();
    step_ = Step::kHello;
    auth_sent_ = false;
    crypto::Wipe(kmac_.data(), kmac_.size());
    crypto::Wipe(kenc_.data(), kenc_.size());
    kmac_.clear();
    kenc_.clear();
    last_plain_.reset();
}

// Starts again from the first translator to try: hello at the next tick.
void Link::Begin() {
    LoseLease();
    const std::vector<size_t> c = Candidates();
    unanswered_ = 0;
    slot_try_ = 0;
    last_sent_at_.reset();
    if (c.empty()) {
        // §4: no key for a major-2 keyboard: nothing is sent until the user pairs.
        for (size_t i = 0; i < group_.size(); ++i) {
            if (group_[i].major == 2) current_ = i;
        }
        phase_ = Phase::kUnpaired;
        return;
    }
    current_ = c.front();
    // A pending forget tries its own translator first (§3).
    for (size_t i : c) {
        if (forget_ && group_[i].id == forget_->translator) current_ = i;
    }
    phase_ = Phase::kConnecting;
}

void Link::HelloNow() {
    LoseLease();
    phase_ = Phase::kConnecting;
    last_sent_at_.reset();
}

// The translator in use can't get a lease: the next one, if the group has one; otherwise a minute
// of rest, as `phase` (unpaired instead when a major-2 translator lacks a key the keyboard knows),
// then again from the top.
void Link::Fail(std::uint64_t now, Phase phase, const std::string& why) {
    // Why a pending forget's translator was left, while another of the group is tried (§3, §5).
    if (forget_ && translator().id == forget_->translator) forget_left_ = phase;
    LoseLease();
    const std::vector<size_t> c = Candidates();
    // The group's order is the order to try in: the next is the first after this one.
    const auto next = std::find_if(c.begin(), c.end(), [&](size_t i) { return i > current_; });
    if (next != c.end()) {
        Note(translator().id + ": " + why + "; trying " + group_[*next].id);
        current_ = *next;
        phase_ = Phase::kConnecting;
        unanswered_ = 0;
        slot_try_ = 0;
        last_sent_at_.reset();
        return;
    }
    const bool unpaired = std::any_of(group_.begin(), group_.end(), [&](const Translator& t) {
        return t.major == 2 && (!keys_.count(t.id) || rejected_.count(t.id));
    });
    if (!c.empty()) current_ = c.front();
    // §5: a major-2 translator was left out for want of a key the keyboard knows: unpaired.
    phase_ = unpaired ? Phase::kUnpaired : phase;
    retry_at_ = now + kAgainMs;
    unanswered_ = 0;
    slot_try_ = 0;
    Note(why + (c.empty() ? "" : "; trying again in a minute"));
}

void Link::Blocked(std::uint64_t now, const std::string& what) {
    LoseLease();
    phase_ = Phase::kBlocked;
    retry_at_ = now + static_cast<std::uint64_t>(translator().retry_ms);
    Note(what + " answered blocked (another program used the channel)");
}

void Link::Heard(std::uint64_t now) {
    last_heard_ = now;
    unanswered_ = 0;
}

void Link::Expire(std::uint64_t now) {
    outstanding_.erase(std::remove_if(outstanding_.begin(), outstanding_.end(),
                                      [&](const Request& r) { return now - r.at > kAnswerMs; }),
                       outstanding_.end());
}

// The oldest request of `kind` still waiting for its answer is answered. False: there is none.
bool Link::Consume(Incoming::Kind kind, std::uint64_t now) {
    Expire(now);
    for (auto it = outstanding_.begin(); it != outstanding_.end(); ++it) {
        if (it->kind == kind) {
            outstanding_.erase(it);
            return true;
        }
    }
    return false;
}

int Link::Slot() const {
    const Translator& t = translator();
    const auto k = keys_.find(t.id);
    const int stored = k == keys_.end() ? 0 : k->second.slot;
    if (slot_try_ == 0) return stored;
    // Then the others in order, one hello each (§4).
    size_t n = 0;
    for (int s = 0; s < t.security.slots; ++s) {
        if (s == stored) continue;
        if (++n == slot_try_) return s;
    }
    return stored;
}

std::set<std::string> Link::WantedTake(const Host& host) const {
    std::set<std::string> out;
    if (!features_.count("take")) return out;
    for (const std::string& k : host.take) {
        if (translator().take.count(k)) out.insert(k);
    }
    return out;
}

void Link::SetKey(const std::string& id, std::optional<PairKey> key) {
    if (forget_ && forget_->translator == id) {
        // The key went elsewhere (another keyboard of the model ended the forget, or the file was
        // removed): nothing is left to forget here.
        if (!key) forget_.reset();
        // A key that changed while it waits is the one to forget now; the same key changes nothing.
        else if (keys_.count(id) && keys_.at(id) == *key) return;
        else {
            keys_[id] = *key;
            rejected_.erase(id);
            return;
        }
    } else if (forget_) {
        // Another translator's key waits for the forget too.
        if (key) keys_[id] = *key;
        else keys_.erase(id);
        rejected_.erase(id);
        return;
    }
    const auto it = keys_.find(id);
    if (key ? it != keys_.end() && it->second == *key : it == keys_.end()) return;
    if (key) keys_[id] = *key;
    else keys_.erase(id);
    rejected_.erase(id);
    if (pair_) return;  // a pairing starts again by itself when it ends
    const bool on_it = translator().id == id && translator().major == 2;
    if (!key && on_it && phase_ != Phase::kConflict) {
        Note("no key for " + id + " any more: letting the lease run out");
        Begin();
    } else if (key && phase_ != Phase::kHeld && phase_ != Phase::kConflict) {
        Begin();
    }
}

bool Link::StartPair(std::uint64_t now, bool erase) {
    const Translator* t = Pairable();
    if (!t || !random_ || pair_ || phase_ == Phase::kConflict) return false;
    // Pairing waits for a pending forget (cancel it first); erasing may run, and ends it (§3).
    if (forget_ && !erase) return false;
    PairRun run;
    run.erase = erase;
    run.started = now;
    if (!erase) {
        // §3: a new K from the secure source; never all zeros (the keyboard refuses that).
        run.key.assign(32, 0);
        bool zero = true;
        for (int tries = 0; zero && tries < 4; ++tries) {
            if (!random_(run.key.data(), run.key.size())) return false;
            zero = std::all_of(run.key.begin(), run.key.end(), [](std::uint8_t b) { return b == 0; });
        }
        if (zero) return false;
    }
    LoseLease();
    current_ = static_cast<size_t>(t - group_.data());
    phase_ = Phase::kPairing;
    pair_ = std::move(run);
    Note(erase ? "erasing every pairing on the keyboard" : "pairing");
    return true;
}

void Link::FinishPair(PairResult::Outcome outcome, const std::string& status) {
    PairResult r;
    r.outcome = outcome;
    r.erase = pair_->erase;
    r.translator = translator().id;
    r.status = status;
    crypto::Wipe(pair_->key.data(), pair_->key.size());
    pair_.reset();
    pair_result_ = std::move(r);
}

std::optional<Link::PairResult> Link::TakePairResult() {
    std::optional<PairResult> out;
    out.swap(pair_result_);
    return out;
}

void Link::Forget(std::uint64_t, const std::string& id) {
    if (!keys_.count(id) || (forget_ && forget_->translator == id)) return;
    const auto t = std::find_if(group_.begin(), group_.end(), [&](const Translator& g) { return g.id == id && g.major == 2; });
    if (t == group_.end() || forget_) return;
    forget_ = ForgetRun{id};
    if (!t->unpair_send) {
        EndForget(Forgotten::How::kImpossible, "the translator has no unpair; the keyboard keeps the slot until Erase All Pairings");
        return;
    }
    if (rejected_.count(id)) {
        EndForget(Forgotten::How::kNotHeld, "no slot of the keyboard holds bada's key; nothing to free");
        return;
    }
    Note("freeing bada's slot on the keyboard");
    // A session of its own, whose auth is unpair (§3): the key stays until it ends. A pairing that
    // runs goes first; a conflict holds it (Tick).
    if (!pair_ && phase_ != Phase::kConflict) Begin();
}

void Link::CancelForget() {
    if (!forget_) return;
    forget_.reset();
    Note("forget cancelled: the key is used again");
    if (!pair_ && phase_ != Phase::kConflict) Begin();
}

// Forget this keyboard ends: the key goes, and the link starts again without it.
void Link::EndForget(Forgotten::How how, const std::string& why) {
    const std::string id = forget_->translator;
    forget_.reset();
    if (const auto k = keys_.find(id); k != keys_.end()) {
        crypto::Wipe(k->second.key.data(), k->second.key.size());
        keys_.erase(k);
    }
    rejected_.erase(id);
    forgotten_ = Forgotten{how, id};
    Note(why);
    if (!pair_ && phase_ != Phase::kConflict) Begin();
}

std::optional<Link::Forgotten> Link::TakeForgotten() {
    std::optional<Forgotten> out;
    out.swap(forgotten_);
    return out;
}

std::optional<Link::ForgetWait> Link::Waiting() const {
    using Kind = ForgetWait::Kind;
    if (!forget_) return std::nullopt;
    if (pair_) return ForgetWait{Kind::kPairing, {}};
    switch (phase_) {
        case Phase::kConflict: return ForgetWait{Kind::kConflict, conflict_name_};
        case Phase::kBlocked: return ForgetWait{Kind::kBlocked, {}};
        case Phase::kSilent: return ForgetWait{Kind::kSilent, {}};
        case Phase::kUnsupported: return ForgetWait{Kind::kOtherMajor, {}};
        case Phase::kError: return ForgetWait{Kind::kAnswered, error_status_};
        case Phase::kConnecting:
        case Phase::kHeld:
            if (translator().id == forget_->translator) return std::nullopt;
            if (forget_left_ == Phase::kSilent) return ForgetWait{Kind::kSilent, {}};
            if (forget_left_ == Phase::kError) return ForgetWait{Kind::kAnswered, error_status_};
            return ForgetWait{Kind::kOtherMajor, {}};
        case Phase::kUnpaired:
        case Phase::kPairing: return std::nullopt;
    }
    return std::nullopt;
}

std::optional<Bytes> Link::PairTick(std::uint64_t now) {
    if (now - pair_->started >= kPairForMs) {
        Note("not confirmed within 60 s");
        FinishPair(PairResult::Outcome::kTimeout);
        Begin();
        return std::nullopt;
    }
    if (pair_->last_sent && now - *pair_->last_sent < kPairEveryMs) return std::nullopt;
    const Translator& t = translator();
    Bytes r = pair_->erase ? t.UnpairAll() : t.Pair(pair_->key);
    if (r.empty()) return std::nullopt;
    pair_->last_sent = now;
    outstanding_.push_back({pair_->erase ? Incoming::Kind::kUnpairAll : Incoming::Kind::kPair, now, 0, {}});
    return r;
}

std::optional<Bytes> Link::Tick(std::uint64_t now, const Translator::Conflict* conflict, const Host& host) {
    Expire(now);
    // §7: a conflicting program runs: no hello, no renewal (the lease runs out by itself).
    if (conflict) {
        if (pair_) {
            FinishPair(PairResult::Outcome::kConflict);
            pair_result_->conflict = conflict->name;
        }
        if (phase_ != Phase::kConflict || conflict_ != conflict->id) {
            LoseLease();
            phase_ = Phase::kConflict;
            conflict_ = conflict->id;
            conflict_name_ = conflict->name;
            Note(conflict->name + " is running; link paused");
        }
        return std::nullopt;
    }
    if (phase_ == Phase::kConflict) {
        conflict_.clear();
        Begin();
        Note("the conflicting program quit; connecting again");
    }
    if (pair_) return PairTick(now);
    switch (phase_) {
        case Phase::kUnpaired:
            // Nothing is sent to a keyboard bada has no key for; a major-1 translator of the
            // group is tried again after a while.
            if (Candidates().empty() || now < retry_at_) return std::nullopt;
            Begin();
            return Connect(now, host);
        case Phase::kUnsupported:
        case Phase::kError:
            if (now < retry_at_) return std::nullopt;
            Begin();
            return Connect(now, host);
        case Phase::kBlocked:
        case Phase::kSilent:
            if (now < retry_at_) return std::nullopt;
            HelloNow();
            unanswered_ = 0;
            return Connect(now, host);
        case Phase::kConnecting:
            return Connect(now, host);
        case Phase::kHeld:
            return Renew(now, host);
        case Phase::kConflict:
        case Phase::kPairing:
            return std::nullopt;
    }
    return std::nullopt;
}

std::optional<Bytes> Link::Connect(std::uint64_t now, const Host& host) {
    const auto sent_since = [&](std::uint64_t ms) { return !last_sent_at_ || now - *last_sent_at_ >= ms; };
    if (V2() && step_ == Step::kSession) return Renew(now, host);
    if (V2() && step_ == Step::kAuth && forget_ && forget_->translator == translator().id) {
        // Forget this keyboard (§3): unpair instead of auth, with the slot being tried. An unpair
        // with no answer within a second: hello again.
        if (auth_sent_) {
            if (std::none_of(outstanding_.begin(), outstanding_.end(),
                             [](const Request& r) { return r.kind == Incoming::Kind::kUnpair; })) {
                step_ = Step::kHello;
            } else {
                return std::nullopt;
            }
        } else {
            if (!features_.count("unpair")) {
                EndForget(Forgotten::How::kImpossible, "the keyboard can't unpair one key; it keeps the slot until Erase All Pairings");
                return std::nullopt;
            }
            const Translator& t = translator();
            const PairKey& k = keys_.at(t.id);
            const crypto::Digest tag = crypto::Hmac(k.key, {Text("tide-unpair"), nk_, nh_});
            Bytes r = t.Unpair(Slot(), Cut(tag, 16));
            if (r.empty()) return std::nullopt;
            auth_sent_ = true;
            outstanding_.push_back({Incoming::Kind::kUnpair, now, 0, {}});
            last_sent_at_ = now;
            return r;
        }
    }
    if (V2() && step_ == Step::kAuth) {
        if (auth_sent_) {
            // An auth with no answer within a second: hello again.
            if (std::none_of(outstanding_.begin(), outstanding_.end(),
                             [](const Request& r) { return r.kind == Incoming::Kind::kAuth; })) {
                step_ = Step::kHello;
            } else {
                return std::nullopt;
            }
        } else {
            const Translator& t = translator();
            const PairKey& k = keys_.at(t.id);
            const crypto::Digest tag = crypto::Hmac(k.key, {Text("tide-auth"), nk_, nh_});
            Bytes r = t.Auth(Slot(), Cut(tag, 16));
            if (r.empty()) return std::nullopt;
            auth_sent_ = true;
            outstanding_.push_back({Incoming::Kind::kAuth, now, 0, {}});
            last_sent_at_ = now;
            return r;
        }
    }
    // hello, again every second until it is answered; a keyboard that never answers (a stock
    // firmware with the same ids) is left alone for a minute after five tries. A pending forget
    // waits through it too (§3).
    if (unanswered_ >= 5) {
        Fail(now, Phase::kSilent, "no answer to hello");
        if (phase_ != Phase::kConnecting) return std::nullopt;
    }
    if (!sent_since(1000)) return std::nullopt;
    Bytes r;
    if (V2()) {
        nh_.assign(16, 0);
        if (!random_ || !random_(nh_.data(), nh_.size())) {
            Note("no randomness for the challenge");
            return std::nullopt;
        }
        r = translator().Hello(nh_);
        foreign_hello_ = false;
        outstanding_.erase(std::remove_if(outstanding_.begin(), outstanding_.end(),
                                          [](const Request& q) { return q.kind == Incoming::Kind::kHello; }),
                           outstanding_.end());
        outstanding_.push_back({Incoming::Kind::kHello, now, 0, {}});
    } else {
        r = translator().Hello();
    }
    if (r.empty()) return std::nullopt;
    ++unanswered_;
    last_sent_at_ = now;
    return r;
}

std::optional<Bytes> Link::Renew(std::uint64_t now, const Host& host) {
    const auto sent_since = [&](std::uint64_t ms) { return !last_sent_at_ || now - *last_sent_at_ >= ms; };
    // §5: a link that hears nothing from the keyboard takes nothing. Its replies come every
    // renewal; two seconds of silence and the renewals stop, so the lease runs out and the
    // keyboard gives the keys back to the system.
    if (now - last_heard_ > kQuietMs) {
        Note("the keyboard went quiet; letting the lease run out");
        HelloNow();
        last_sent_at_ = now;  // the next hello after a second
        unanswered_ = 0;
        return std::nullopt;
    }
    // On major 2 nothing is taken before a state reply proved the keyboard holds K (§4): a key
    // taken before then would be lost.
    take_ = phase_ == Phase::kHeld ? WantedTake(host) : std::set<std::string>{};
    const Translator& t = translator();
    const Bytes plain = t.Plain(host, take_);
    // At least every third of the lease and every second, and at once when the state changed (§5).
    const std::uint64_t every = std::min<std::uint64_t>(static_cast<std::uint64_t>(lease_ms_ / 3), 1000);
    if (last_plain_ == plain && !sent_since(every)) return std::nullopt;
    Bytes r;
    if (V2()) {
        const std::uint32_t ctr = ctr_ + 1;
        Bytes body = {0x03};
        const Bytes c = Le32(ctr);
        body.insert(body.end(), c.begin(), c.end());
        body.insert(body.end(), plain.begin(), plain.end());
        r = t.State(plain, ctr, Cut(crypto::Hmac(kmac_, {body}), 12));
        if (r.empty()) return std::nullopt;
        ctr_ = ctr;
        outstanding_.push_back({Incoming::Kind::kState, now, ctr, plain});
    } else {
        r = t.State(host, take_);
        if (r.empty()) return std::nullopt;
    }
    last_plain_ = plain;
    last_sent_at_ = now;
    return r;
}

std::optional<Link::Key> Link::Received(std::uint64_t now, const Bytes& report) {
    Incoming in = translator().Read(report);
    if (V2() || pair_) return ReceivedV2(now, std::move(in));
    return ReceivedV1(now, in);
}

std::optional<Link::Key> Link::RunKey(const Incoming& in) {
    if (in.dropped) Note("events were dropped");
    // A key bada doesn't take reaches the system too, and is read there: only taken keys run.
    if (in.down) {
        if (phase_ != Phase::kHeld || !take_.count(in.code)) return std::nullopt;
        down_.insert(in.code);
        return Key{in.code, true, in.mods};
    }
    if (down_.erase(in.code)) return Key{in.code, false, in.mods};
    return std::nullopt;
}

std::optional<Link::Key> Link::ReceivedV1(std::uint64_t now, const Incoming& in) {
    if (in.kind != Incoming::Kind::kOther) Heard(now);
    switch (in.kind) {
        case Incoming::Kind::kHello:
            if (phase_ == Phase::kConflict) return std::nullopt;
            if (in.status == "ok") {
                if (phase_ != Phase::kHeld) {
                    std::string list;
                    for (const std::string& f : in.features) list += (list.empty() ? "" : ", ") + f;
                    Note("lease held (" + list + ", " + std::to_string(in.lease_ms) + " ms)");
                }
                phase_ = Phase::kHeld;
                features_ = in.features;
                version_ = std::to_string(in.major) + "." + std::to_string(in.minor);
                lease_ms_ = in.lease_ms > 0 ? in.lease_ms : 3000;
                last_plain_.reset();  // the state goes at the next tick
            } else if (in.status == "blocked") {
                Blocked(now, "hello");
            } else if (in.status == "unsupported") {
                Fail(now, Phase::kUnsupported, "the keyboard speaks another tide major");
            } else {
                Fail(now, Phase::kError, "hello answered " + in.status);
            }
            return std::nullopt;
        case Incoming::Kind::kState:
            if (in.status == "no-session" && phase_ == Phase::kHeld) {
                // The lease ran out (the keyboard was busy, or the PC slept): start again.
                HelloNow();
                Note("the lease ran out; connecting again");
            }
            return std::nullopt;
        case Incoming::Kind::kKey:
            return RunKey(in);
        default:
            return std::nullopt;
    }
}

std::optional<Link::Key> Link::ReceivedV2(std::uint64_t now, Incoming in) {
    if (phase_ == Phase::kConflict) return std::nullopt;
    const Translator& t = translator();
    switch (in.kind) {
        case Incoming::Kind::kHello: {
            if (pair_) return std::nullopt;
            const bool waiting = std::any_of(outstanding_.begin(), outstanding_.end(),
                                             [](const Request& r) { return r.kind == Incoming::Kind::kHello; });
            if (in.status == "ok") {
                const bool ours = in.nh_echo.size() == 4 && nh_.size() >= 4 &&
                                  crypto::Equal(in.nh_echo.data(), nh_.data(), 4);
                if (!ours) {
                    // §4: an answer to someone else's challenge, which replaced ours on the keyboard.
                    if (waiting || step_ == Step::kAuth) foreign_hello_ = true;
                    return std::nullopt;
                }
                if (step_ != Step::kHello || !Consume(Incoming::Kind::kHello, now)) return std::nullopt;
                Heard(now);
                features_ = in.features;
                version_ = std::to_string(in.major) + "." + std::to_string(in.minor);
                lease_ms_ = in.lease_ms > 0 ? in.lease_ms : 3000;
                nk_ = in.nk;
                step_ = Step::kAuth;
                auth_sent_ = false;
                last_sent_at_.reset();  // auth at the next tick
                return std::nullopt;
            }
            if (step_ != Step::kHello || !Consume(Incoming::Kind::kHello, now)) return std::nullopt;
            Heard(now);
            if (in.status == "blocked") Blocked(now, "hello");
            else if (in.status == "unsupported") Fail(now, Phase::kUnsupported, "the keyboard speaks another tide major");
            else {
                error_status_ = in.status;
                Fail(now, Phase::kError, "hello answered " + in.status);
            }
            return std::nullopt;
        }
        case Incoming::Kind::kAuth: {
            if (pair_ || step_ != Step::kAuth || !Consume(Incoming::Kind::kAuth, now)) return std::nullopt;
            Heard(now);
            if (in.status == "ok") {
                const PairKey& k = keys_.at(t.id);
                kmac_ = Cut(crypto::Hmac(k.key, {Text("tide-mac"), nk_, nh_}), 32);
                kenc_ = Cut(crypto::Hmac(k.key, {Text("tide-enc"), nk_, nh_}), 32);
                const int slot = Slot();
                if (slot != k.slot) {
                    Note("the key is in slot " + std::to_string(slot));
                    keys_[t.id].slot = slot;
                }
                slot_try_ = 0;
                ctr_ = 0;
                last_seq_ = -1;
                if (in.remaining_ms > 0) lease_ms_ = in.remaining_ms;
                step_ = Step::kSession;
                last_plain_.reset();
                last_sent_at_.reset();  // the first state at the next tick
                return std::nullopt;
            }
            if (in.status == "auth-failed") {
                if (foreign_hello_) {
                    // Someone else's hello replaced the challenge: start again (§4).
                    HelloNow();
                    return std::nullopt;
                }
                if (++slot_try_ >= static_cast<size_t>(t.security.slots)) {
                    rejected_.insert(t.id);
                    Fail(now, Phase::kUnpaired, "no slot of the keyboard knows bada's key (its pairings were erased?)");
                    return std::nullopt;
                }
                HelloNow();
                return std::nullopt;
            }
            if (in.status == "no-session") HelloNow();
            else if (in.status == "blocked") Blocked(now, "auth");
            else if (in.status == "unsupported") Fail(now, Phase::kUnsupported, "the keyboard doesn't know auth");
            else Fail(now, Phase::kError, "auth answered " + in.status);
            return std::nullopt;
        }
        case Incoming::Kind::kState: {
            if (pair_ || step_ != Step::kSession) return std::nullopt;
            Expire(now);
            if (in.status == "ok") {
                // §4: the reply must decrypt to a state this harness sent; another is someone else's.
                for (auto it = outstanding_.begin(); it != outstanding_.end(); ++it) {
                    if (it->kind != Incoming::Kind::kState || in.enc.size() < 6) continue;
                    const Bytes plain = crypto::ChaCha20(kenc_.data(), Nonce('R', it->ctr).data(), 0, in.enc);
                    if (!crypto::Equal(plain.data(), it->plain.data(), 4)) continue;
                    outstanding_.erase(it);
                    Heard(now);
                    if (phase_ != Phase::kHeld) {
                        std::string list;
                        for (const std::string& f : features_) list += (list.empty() ? "" : ", ") + f;
                        Note("lease held, paired (" + list + ", " + std::to_string(lease_ms_) + " ms)");
                        phase_ = Phase::kHeld;
                        last_plain_.reset();  // what to take goes at the next tick
                    }
                    return std::nullopt;
                }
                return std::nullopt;
            }
            if (!Consume(Incoming::Kind::kState, now)) return std::nullopt;
            Heard(now);
            if (in.status == "no-session") {
                Note("the lease ran out; connecting again");
                HelloNow();
            } else if (in.status == "auth-failed") {
                Note("another harness took the keyboard; connecting again");
                HelloNow();
            } else if (in.status == "blocked") {
                Blocked(now, "state");
            } else if (in.status == "unsupported") {
                Fail(now, Phase::kUnsupported, "the keyboard doesn't know state");
            } else {
                Fail(now, Phase::kError, "state answered " + in.status);
            }
            return std::nullopt;
        }
        case Incoming::Kind::kKey: {
            // §4: only while held, only a seq above the last one used, only what decrypts to a key.
            if (pair_ || phase_ != Phase::kHeld || kenc_.size() != 32 || in.enc.size() < 8) return std::nullopt;
            if (static_cast<std::int64_t>(in.seq) <= last_seq_) return std::nullopt;
            const Bytes plain = crypto::ChaCha20(kenc_.data(), Nonce('E', in.seq).data(), 0, in.enc);
            if (!t.KeyOf(plain, &in)) return std::nullopt;
            last_seq_ = in.seq;
            Heard(now);
            return RunKey(in);
        }
        case Incoming::Kind::kUnpair: {
            // Forget this keyboard (§3): the key goes only once the slot is free, or no slot holds it.
            if (!forget_ || step_ != Step::kAuth || !Consume(in.kind, now)) return std::nullopt;
            Heard(now);
            if (in.status == "ok") {
                EndForget(Forgotten::How::kFreed, "slot " + std::to_string(Slot()) + " freed on the keyboard");
            } else if (in.status == "auth-failed" && foreign_hello_) {
                HelloNow();  // someone else's hello replaced the challenge (§4)
            } else if (in.status == "auth-failed") {
                if (++slot_try_ >= static_cast<size_t>(t.security.slots)) {
                    EndForget(Forgotten::How::kNotHeld, "no slot of the keyboard holds bada's key; nothing to free");
                } else {
                    HelloNow();  // the next slot
                }
            } else if (in.status == "no-session") {
                HelloNow();
            } else if (in.status == "blocked") {
                Blocked(now, "unpair");
            } else {
                // The keyboard couldn't do it now: the forget waits, and tries again in a minute.
                LoseLease();
                phase_ = Phase::kError;
                error_status_ = in.status;
                retry_at_ = now + kAgainMs;
                Note("unpair answered " + in.status + "; trying again in a minute");
            }
            return std::nullopt;
        }
        case Incoming::Kind::kPair:
        case Incoming::Kind::kUnpairAll: {
            if (!pair_ || pair_->erase != (in.kind == Incoming::Kind::kUnpairAll) || !Consume(in.kind, now)) {
                return std::nullopt;
            }
            if (in.status == "presence-needed") return std::nullopt;  // asked again every 500 ms
            using Outcome = PairResult::Outcome;
            if (in.status == "ok") {
                const bool erase = pair_->erase;
                const PairKey key{in.slot, pair_->key};
                FinishPair(Outcome::kOk);
                if (erase) {
                    keys_.erase(t.id);
                    Note("every pairing on the keyboard is erased");
                    // Every slot is free: a pending forget is done too (§3).
                    if (forget_) {
                        forgotten_ = Forgotten{Forgotten::How::kFreed, forget_->translator};
                        forget_.reset();
                    }
                } else {
                    pair_result_->key = key;
                    keys_[t.id] = key;
                    Note("paired, slot " + std::to_string(in.slot));
                }
                rejected_.erase(t.id);
            } else if (in.status == "bad-value") {
                FinishPair(pair_->erase ? Outcome::kOther : Outcome::kFull, in.status);
            } else if (in.status == "blocked") {
                FinishPair(Outcome::kBlocked, in.status);
            } else {
                FinishPair(Outcome::kOther, in.status);
            }
            if (pair_result_->outcome != Outcome::kOk) Note("pairing ended: " + in.status);
            Begin();
            return std::nullopt;
        }
        case Incoming::Kind::kOther:
            return std::nullopt;
    }
    return std::nullopt;
}

json::Value Link::Published() const {
    const Translator& t = translator();
    json::Value v = json::Object();
    v.Set("translator", json::Str(t.id));
    v.Set("state", json::Str(PhaseName(phase_)));
    v.Set("version", json::Str(version_.empty() ? std::to_string(t.major) + "." + std::to_string(t.minor) : version_));
    json::Value features = json::Array();
    for (const std::string& f : features_) features.Push(json::Str(f));
    v.Set("features", std::move(features));
    json::Value take = json::Array();
    for (const std::string& k : take_) take.Push(json::Str(k));
    v.Set("take", std::move(take));
    const bool paired = std::any_of(group_.begin(), group_.end(),
                                    [&](const Translator& g) { return g.major == 2 && keys_.count(g.id); });
    v.Set("paired", json::Bool(paired));
    v.Set("conflict", conflict_.empty() ? json::Null() : json::Str(conflict_));
    return v;
}

bool EvdevOf(const std::string& code, unsigned* evdev, unsigned* sym) {
    struct Known {
        const char* code;
        unsigned evdev, sym;
    };
    // HID 0x35, 0x8B, 0x8A, 0x88, 0x91, 0x90, 0x39 as the kernel's hid-input maps them; the keysyms
    // the jp layout gives them (Zenkaku_Hankaku, Muhenkan, Henkan_Mode, Hiragana_Katakana, Hangul_Hanja,
    // Hangul, Caps_Lock).
    static constexpr Known kKeys[] = {{"Backquote", 41, 0xff2a}, {"NonConvert", 94, 0xff22},
                                      {"Convert", 92, 0xff23},   {"KanaMode", 93, 0xff27},
                                      {"Lang2", 123, 0xff34},    {"Lang1", 122, 0xff31},
                                      {"CapsLock", 58, 0xffe5}};
    for (const Known& k : kKeys) {
        if (code == k.code) {
            *evdev = k.evdev;
            *sym = k.sym;
            return true;
        }
    }
    return false;
}

// --- the report descriptor

std::optional<HidInfo> ParseDescriptor(const std::vector<std::uint8_t>& d) {
    HidInfo info;
    int usage_page = 0, report_size = 0, report_count = 0, report_id = 0;
    std::vector<int> usages;
    int depth = 0;
    bool top = false;   // the first top-level collection was seen
    bool done = false;  // and it ended
    std::map<int, size_t> in_bits, out_bits;
    size_t i = 0;
    while (i < d.size()) {
        const std::uint8_t prefix = d[i];
        if (prefix == 0xFE) {  // a long item: skipped
            if (i + 2 >= d.size()) return std::nullopt;
            i += 3 + d[i + 1];
            continue;
        }
        const size_t size = (prefix & 3) == 3 ? 4 : (prefix & 3);
        if (i + 1 + size > d.size()) return std::nullopt;
        std::uint32_t value = 0;
        for (size_t b = 0; b < size; ++b) value |= static_cast<std::uint32_t>(d[i + 1 + b]) << (8 * b);
        const int type = (prefix >> 2) & 3, tag = prefix >> 4;
        i += 1 + size;
        if (type == 1) {  // global
            if (tag == 0) usage_page = static_cast<int>(value);
            else if (tag == 7) report_size = static_cast<int>(value);
            else if (tag == 8) report_id = static_cast<int>(value), info.numbered = true;
            else if (tag == 9) report_count = static_cast<int>(value);
        } else if (type == 2) {  // local
            if (tag == 0) usages.push_back(size == 4 ? static_cast<int>(value & 0xFFFF) : static_cast<int>(value));
        } else if (type == 0) {  // main
            if (tag == 10) {  // collection
                if (depth == 0 && !top) {
                    top = true;
                    info.usage_page = usage_page;
                    info.usage = usages.empty() ? 0 : usages.front();
                }
                ++depth;
            } else if (tag == 12) {  // end collection
                if (depth > 0 && --depth == 0 && top) done = true;
            } else if (!done && (tag == 8 || tag == 9)) {  // input, output
                (tag == 8 ? in_bits : out_bits)[report_id] +=
                    static_cast<size_t>(report_size) * static_cast<size_t>(report_count);
            }
            usages.clear();
        }
    }
    if (!top) return std::nullopt;
    for (const auto& [id, bits] : in_bits) info.in_size = std::max(info.in_size, (bits + 7) / 8);
    for (const auto& [id, bits] : out_bits) info.out_size = std::max(info.out_size, (bits + 7) / 8);
    return info;
}

bool Matches(const Translator::Match& m, const HidDevice& device) {
    if (device.vendor_id != m.vendor_id || device.product_id != m.product_id) return false;
    if (device.info.usage_page != m.usage_page || device.info.usage != m.usage || device.info.numbered) return false;
    const size_t size = static_cast<size_t>(m.report_size);
    if (device.info.in_size != size || device.info.out_size != size) return false;
    if (m.version_min || m.version_max) return device.version && m.Accepts(*device.version);
    return true;
}

}  // namespace bada::tide
