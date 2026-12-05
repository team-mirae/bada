#include "tide.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace bada::tide {
namespace {

std::string Lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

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

const json::Value& Obj(const json::Value& parent, const std::string& key, const std::string& what) {
    const json::Value* v = parent.Get(key);
    if (!v || !v->IsObject()) throw Bad{what + " is missing"};
    return *v;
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

// A slug: lower-case letters and digits, in words joined by single hyphens (it names a file).
bool Slug(const std::string& s) {
    if (s.empty() || s.front() == '-' || s.back() == '-') return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '-' ? s[i - 1] == '-' : !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return false;
    }
    return true;
}

Bytes Cat(std::initializer_list<const Bytes*> parts) {
    Bytes out;
    for (const Bytes* p : parts) out.insert(out.end(), p->begin(), p->end());
    return out;
}

Bytes Label(const char* text) { return Bytes(text, text + std::char_traits<char>::length(text)); }

// §4: `E_R` and `E_E`, both ways: x XOR ChaCha20 with Kenc, block counter 0, and the nonce
// <'R' or 'E'> 00 00 00 <n, LE32> 00 00 00 00.
Bytes Crypt(const crypto::Digest& kenc, char dir, std::uint32_t n, Bytes data) {
    std::uint8_t nonce[12] = {static_cast<std::uint8_t>(dir)};
    for (int b = 0; b < 4; ++b) nonce[4 + b] = static_cast<std::uint8_t>(n >> (8 * b));
    crypto::ChaCha20(kenc.data(), nonce, 0, data.data(), data.size());
    return data;
}

std::string Join(const std::set<std::string>& items) {
    std::string out;
    for (const std::string& f : items) out += (out.empty() ? "" : ", ") + f;
    return out;
}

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
            if (name.empty() || name.find(':') != std::string_view::npos) return std::nullopt;
            token.field = true;
            token.name = std::string(name);
            if (colon != std::string_view::npos) {
                const std::string_view w = inner.substr(colon + 1);
                if (w == "le16") token.width = 2;
                else if (w == "le32") token.width = 4;
                else if (w == "be16") token.width = 2, token.big_endian = true;
                else if (w == "be32") token.width = 4, token.big_endian = true;
                else {
                    // A byte count, 1 to 99 (the schema's).
                    if (w.empty() || w.size() > 2 || w[0] == '0' ||
                        !std::all_of(w.begin(), w.end(), [](char c) { return c >= '0' && c <= '9'; })) {
                        return std::nullopt;
                    }
                    token.raw = true;
                    token.width = std::stoi(std::string(w));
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

int Template::Width(const std::string& name) const {
    for (const Token& t : tokens_) {
        if (t.field && t.name == name) return t.width;
    }
    return 0;
}

std::optional<Bytes> Template::Encode(const std::map<std::string, int>& fields, const std::map<std::string, Bytes>& bytes,
                                      size_t size) const {
    Bytes out;
    for (const Token& t : tokens_) {
        if (!t.field) {
            out.push_back(t.byte);
            continue;
        }
        if (t.raw) {
            const auto it = bytes.find(t.name);
            if (it == bytes.end() || it->second.size() != static_cast<size_t>(t.width)) return std::nullopt;
            out.insert(out.end(), it->second.begin(), it->second.end());
            continue;
        }
        const auto it = fields.find(t.name);
        if (it == fields.end()) return std::nullopt;
        const auto v = static_cast<std::uint32_t>(it->second);
        Bytes b;
        for (int i = 0; i < t.width; ++i) b.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
        if (t.big_endian) std::reverse(b.begin(), b.end());
        out.insert(out.end(), b.begin(), b.end());
    }
    if (out.size() > size) return std::nullopt;
    out.resize(size, 0);
    return out;
}

std::optional<std::map<std::string, int>> Template::Decode(const Bytes& report, std::map<std::string, Bytes>* bytes) const {
    std::map<std::string, int> fields;
    std::map<std::string, Bytes> raw;
    size_t i = 0;
    for (const Token& t : tokens_) {
        if (!t.field) {
            if (i >= report.size() || report[i] != t.byte) return std::nullopt;
            ++i;
            continue;
        }
        if (i + static_cast<size_t>(t.width) > report.size()) return std::nullopt;
        Bytes b(report.begin() + static_cast<std::ptrdiff_t>(i), report.begin() + static_cast<std::ptrdiff_t>(i) + t.width);
        i += static_cast<size_t>(t.width);
        if (t.raw) {
            raw[t.name] = std::move(b);
            continue;
        }
        if (t.big_endian) std::reverse(b.begin(), b.end());
        std::uint32_t v = 0;
        for (size_t k = 0; k < b.size(); ++k) v |= static_cast<std::uint32_t>(b[k]) << (8 * k);
        fields[t.name] = static_cast<int>(v);
    }
    if (bytes) *bytes = std::move(raw);
    return fields;
}

// --- §10

std::string Refused(const std::vector<std::pair<std::string, const Template*>>& sends, int report_size) {
    static const std::vector<std::string> pfu = {"AA AA E0", "AA AA E1", "AA AA E2", "AA AA E3", "AA AA E4",
                                                 "AA AA E5", "AA AA E6", "AA AA E7", "AA AA 86", "AA AA 04",
                                                 "AA AA 07", "AA AA 08", "AA AA D0"};
    static const std::vector<std::string> via = {"05", "07", "0B", "0C", "12", "13"};
    for (const auto& [name, t] : sends) {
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

std::vector<std::pair<std::string, const Template*>> Translator::Sends() const {
    std::vector<std::pair<std::string, const Template*>> out;
    if (major == 2) out.push_back({"pair", &pair_send});
    if (major == 2) out.push_back({"unpair_all", &unpair_all_send});
    if (major == 2 && unpair_send) out.push_back({"unpair", &*unpair_send});
    out.push_back({"hello", &hello_send});
    if (major == 2) out.push_back({"auth", &auth_send});
    out.push_back({"state", &state_send});
    return out;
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
        if (!Slug(t.id)) throw Bad{"id isn't a slug"};
        t.name = o.GetString("name", t.id);
        const json::Value& m = Obj(o, "match", "match");
        t.match.vendor_id = IntOf(m, "vendor_id", "match");
        t.match.product_id = IntOf(m, "product_id", "match");
        t.match.usage_page = IntOf(m, "usage_page", "match");
        t.match.usage = IntOf(m, "usage", "match");
        t.match.report_size = IntOf(m, "report_size", "match");
        if (t.match.report_size <= 0 || t.match.report_size > 1024) throw Bad{"match.report_size is out of range"};
        t.match.version_min = Int(m.Get("version_min"));
        t.match.version_max = Int(m.Get("version_max"));
        const json::Value& version = Obj(o, "version", "version");
        const std::optional<int> major = Int(version.Get("major"));
        if (major != 1 && major != 2) throw Bad{"version.major isn't 1 or 2"};
        t.major = *major;
        t.minor = Int(version.Get("minor")).value_or(0);
        const json::Value& hello = Obj(o, "hello", "hello");
        const json::Value& state = Obj(o, "state", "state");
        const json::Value& key = Obj(o, "key", "key");
        t.hello_send = TemplateOf(hello, "send", "hello");
        t.hello_reply = TemplateOf(hello, "reply", "hello");
        t.state_send = TemplateOf(state, "send", "state");
        t.state_reply = TemplateOf(state, "reply", "state");
        t.key_recv = TemplateOf(key, "recv", "key");
        std::vector<const char*> statuses;
        if (t.major == 2) {
            const json::Value& security = Obj(o, "security", "security");
            if (security.GetString("scheme") != kScheme) throw Bad{std::string("security.scheme isn't ") + kScheme};
            t.pairing = security.GetString("pairing");
            t.slots = Int(security.Get("slots")).value_or(4);
            if (t.slots < 1 || t.slots > 255) throw Bad{"security.slots is out of range"};
            const json::Value& pair = Obj(o, "pair", "pair");
            const json::Value& unpair = Obj(o, "unpair_all", "unpair_all");
            const json::Value& auth = Obj(o, "auth", "auth");
            t.pair_send = TemplateOf(pair, "send", "pair");
            t.pair_reply = TemplateOf(pair, "reply", "pair");
            t.unpair_all_send = TemplateOf(unpair, "send", "unpair_all");
            t.unpair_all_reply = TemplateOf(unpair, "reply", "unpair_all");
            if (o.Get("unpair")) {
                const json::Value& one = Obj(o, "unpair", "unpair");
                t.unpair_send = TemplateOf(one, "send", "unpair");
                t.unpair_reply = TemplateOf(one, "reply", "unpair");
            }
            t.auth_send = TemplateOf(auth, "send", "auth");
            t.auth_reply = TemplateOf(auth, "reply", "auth");
            statuses = {"ok", "unsupported", "no-session", "bad-value", "blocked", "presence-needed", "auth-failed"};
        } else {
            for (const char* k : {"security", "pair", "unpair_all", "unpair", "auth"}) {
                if (o.Get(k)) throw Bad{std::string(k) + " is only for tide major 2"};
            }
            statuses = {"ok", "unsupported", "no-lease", "bad-value", "blocked"};
        }
        const json::Value& values = Obj(o, "values", "values");
        t.status = Ints(values.Get("status"), "values.status");
        for (const char* s : statuses) {
            if (!t.status.count(s)) throw Bad{std::string("values.status.") + s + " is missing"};
        }
        // Major 1 calls no-session no-lease (§2): one word inside.
        if (const auto it = t.status.find("no-lease"); it != t.status.end()) {
            t.status.emplace("no-session", it->second);
            t.status.erase(it);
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
                const json::Value* windows = match ? match->Get("windows") : nullptr;
                const json::Value* process = windows ? windows->Get("process") : nullptr;
                if (process && process->IsArray()) {
                    for (const json::Value& p : process->array) {
                        if (p.IsString() && !p.string.empty()) conflict.processes.push_back(Lower(p.string));
                    }
                }
                t.conflicts.push_back(std::move(conflict));
            }
        }
        if (t.major == 2) {
            // The fields major 2's cryptography needs, each of its width (§8, "Fields"; §4).
            const struct {
                const char* what;
                const Template* t;
                const char* field;
                int width;
            } need[] = {
                {"pair.send", &t.pair_send, "key", 32},       {"pair.reply", &t.pair_reply, "slot", 1},
                {"hello.send", &t.hello_send, "nh", 16},      {"hello.reply", &t.hello_reply, "nk", 16},
                {"hello.reply", &t.hello_reply, "nh_echo", 4}, {"auth.send", &t.auth_send, "slot", 1},
                {"auth.send", &t.auth_send, "tag", 16},       {"state.send", &t.state_send, "ctr", 4},
                {"state.send", &t.state_send, "tag", 12},     {"state.reply", &t.state_reply, "enc", 6},
                {"key.recv", &t.key_recv, "seq", 4},          {"key.recv", &t.key_recv, "enc", 8},
                {"hello.reply", &t.hello_reply, "status", 1}, {"auth.reply", &t.auth_reply, "status", 1},
                {"state.reply", &t.state_reply, "status", 1}, {"pair.reply", &t.pair_reply, "status", 1},
                {"unpair_all.reply", &t.unpair_all_reply, "status", 1},
            };
            const auto check = [](const char* what, const Template* tpl, const char* field, int width) {
                if (tpl->Width(field) != width) {
                    throw Bad{std::string(what) + " needs {" + field + "} of " + std::to_string(width) +
                              (width == 1 ? " byte" : " bytes")};
                }
            };
            for (const auto& n : need) check(n.what, n.t, n.field, n.width);
            // unpair is optional; where it is, its fields too.
            if (t.unpair_send) {
                check("unpair.send", &*t.unpair_send, "slot", 1);
                check("unpair.send", &*t.unpair_send, "tag", 16);
                check("unpair.reply", &*t.unpair_reply, "status", 1);
            }
        }
        // Every send template is one bada can fill, in one report: a field it doesn't know can't
        // be sent.
        const Bytes b16(16), b12(12), b32(32);
        const std::map<std::string, int> ints = {{"major", 0}, {"minor", 0}, {"mode", 0}, {"profile", 0},
                                                 {"caps", 0},  {"take", 0},  {"ctr", 0},  {"slot", 0}};
        const std::map<std::string, std::map<std::string, Bytes>> fill = {
            {"pair", {{"key", b32}}}, {"unpair_all", {}},          {"unpair", {{"tag", b16}}},
            {"hello", {{"nh", b16}}}, {"auth", {{"tag", b16}}}, {"state", {{"tag", b12}}}};
        const auto sends = t.Sends();
        for (const auto& [name, send] : sends) {
            if (!send->Encode(ints, fill.at(name), static_cast<size_t>(t.match.report_size))) {
                throw Bad{name + ".send has a field bada doesn't fill, or is longer than the report"};
            }
        }
        const std::string refused = Refused(sends, t.match.report_size);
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

Bytes Translator::Hello(const Bytes& nh) const {
    std::map<std::string, Bytes> bytes;
    if (!nh.empty()) bytes["nh"] = nh;
    return hello_send.Encode({{"major", major}, {"minor", kMinor}}, bytes, static_cast<size_t>(match.report_size))
        .value_or(Bytes{});
}

Bytes Translator::StateBody(const Host& host, const std::set<std::string>& keys) const {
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

namespace {
std::map<std::string, int> StateFields(const Bytes& body) {
    return {{"mode", body[0]}, {"profile", body[1]}, {"caps", body[2]}, {"take", body[3]}};
}
}  // namespace

Bytes Translator::State(const Host& host, const std::set<std::string>& keys) const {
    return state_send.Encode(StateFields(StateBody(host, keys)), static_cast<size_t>(match.report_size))
        .value_or(Bytes{});
}

Bytes Translator::State(const Bytes& body, std::uint32_t ctr, const crypto::Digest& kmac) const {
    // tag = HMAC(Kmac, 03 ‖ ctr ‖ mode ‖ profile ‖ caps ‖ take)[0..12]
    Bytes msg = {0x03};
    for (int b = 0; b < 4; ++b) msg.push_back(static_cast<std::uint8_t>(ctr >> (8 * b)));
    msg.insert(msg.end(), body.begin(), body.end());
    const crypto::Digest tag = crypto::Hmac(kmac.data(), kmac.size(), msg.data(), msg.size());
    std::map<std::string, int> fields = StateFields(body);
    fields["ctr"] = static_cast<int>(ctr);
    return state_send.Encode(fields, {{"tag", Bytes(tag.begin(), tag.begin() + 12)}}, static_cast<size_t>(match.report_size))
        .value_or(Bytes{});
}

Bytes Translator::Auth(int slot, const Bytes& tag) const {
    return auth_send.Encode({{"slot", slot}}, {{"tag", tag}}, static_cast<size_t>(match.report_size)).value_or(Bytes{});
}

Bytes Translator::Pair(const Bytes& key) const {
    return pair_send.Encode({}, {{"key", key}}, static_cast<size_t>(match.report_size)).value_or(Bytes{});
}

Bytes Translator::UnpairAll() const {
    return unpair_all_send.Encode({}, static_cast<size_t>(match.report_size)).value_or(Bytes{});
}

Bytes Translator::Unpair(int slot, const Bytes& tag) const {
    if (!unpair_send) return {};
    return unpair_send->Encode({{"slot", slot}}, {{"tag", tag}}, static_cast<size_t>(match.report_size))
        .value_or(Bytes{});
}

std::string Translator::StatusName(std::optional<int> value) const {
    for (const auto& [word, v] : status) {
        if (value == v) return word;
    }
    return "unknown";
}

bool Translator::KeyOf(int u, int e, int hid, int flags, Incoming* in) const {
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

Incoming Translator::Read(const Bytes& report) const {
    Incoming in;
    std::map<std::string, Bytes> bytes;
    const auto get = [](const std::map<std::string, int>& f, const char* name, int fallback = 0) {
        const auto it = f.find(name);
        return it == f.end() ? fallback : it->second;
    };
    const auto status_of = [&](const std::map<std::string, int>& f) {
        const auto s = f.find("status");
        return StatusName(s == f.end() ? std::nullopt : std::optional<int>(s->second));
    };
    if (const auto f = key_recv.Decode(report, &bytes)) {
        in.seq = static_cast<std::uint32_t>(get(*f, "seq"));
        if (const auto e = bytes.find("enc"); e != bytes.end()) {
            in.kind = Incoming::Kind::kSealedKey;
            in.enc = e->second;
            return in;
        }
        const auto u = f->find("usage");
        if (u == f->end() || !KeyOf(u->second, get(*f, "edge"), get(*f, "mods"), get(*f, "flags"), &in)) {
            in.kind = Incoming::Kind::kOther;
        }
        return in;
    }
    if (const auto f = hello_reply.Decode(report, &bytes)) {
        in.kind = Incoming::Kind::kHello;
        in.status = status_of(*f);
        in.major = get(*f, "major", -1);
        in.minor = get(*f, "minor", -1);
        const auto have = f->find("features");
        for (const auto& [feature, bit] : features) {
            if (have != f->end() && (have->second & bit)) in.features.insert(feature);
        }
        in.lease_ms = get(*f, "lease_ms", 3000);
        in.nk = bytes["nk"];
        in.echo = bytes["nh_echo"];
        return in;
    }
    if (major == 2) {
        if (const auto f = auth_reply.Decode(report, &bytes)) {
            in.kind = Incoming::Kind::kAuth;
            in.status = status_of(*f);
            in.lease_ms = get(*f, "remaining_ms", 0);
            return in;
        }
        if (const auto f = pair_reply.Decode(report, &bytes)) {
            in.kind = Incoming::Kind::kPair;
            in.status = status_of(*f);
            in.slot = get(*f, "slot", -1);
            return in;
        }
        if (const auto f = unpair_all_reply.Decode(report, &bytes)) {
            in.kind = Incoming::Kind::kUnpairAll;
            in.status = status_of(*f);
            return in;
        }
        if (const auto f = unpair_reply ? unpair_reply->Decode(report, &bytes) : std::nullopt) {
            in.kind = Incoming::Kind::kUnpair;
            in.status = status_of(*f);
            return in;
        }
    }
    if (const auto f = state_reply.Decode(report, &bytes)) {
        in.kind = Incoming::Kind::kState;
        in.status = status_of(*f);
        in.enc = bytes["enc"];
        return in;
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

Link::Link(std::vector<Translator> translators, Random random)
    : translators_(std::move(translators)), random_(std::move(random)) {
    // §5: the highest major first.
    std::stable_sort(translators_.begin(), translators_.end(),
                     [](const Translator& a, const Translator& b) { return a.major > b.major; });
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

std::optional<Link::Outcome> Link::TakeOutcome() {
    std::optional<Outcome> out;
    out.swap(outcome_);
    return out;
}

std::vector<Link::KeyChange> Link::TakeKeyChanges() {
    std::vector<KeyChange> out;
    out.swap(changes_);
    return out;
}

void Link::SetPairing(const std::string& translator, std::optional<Pairing> pairing) {
    if (std::none_of(translators_.begin(), translators_.end(), [&](const Translator& t) { return t.id == translator; })) {
        return;
    }
    if (forget_ && forget_->translator == translator) {
        // The key went elsewhere (another keyboard of the model ended the forget): nothing is left
        // to forget here. A key that changed while it waits is the one to forget now.
        if (!pairing) {
            forget_.reset();
            unpair_.open = false;
        } else {
            keys_[translator] = *pairing;
            rejected_.erase(translator);
            return;
        }
    } else if (forget_) {
        // Another translator's key waits for the forget too.
        if (pairing) keys_[translator] = *pairing;
        else keys_.erase(translator);
        rejected_.erase(translator);
        return;
    }
    if (pairing) {
        keys_[translator] = *pairing;
    } else {
        keys_.erase(translator);
    }
    rejected_.erase(translator);
    if (!op_) begin_ = true;
}

void Link::Forget(const std::string& translator, std::uint64_t) {
    if (!keys_.count(translator) || forget_) return;
    size_t i = 0;
    while (i < translators_.size() && !(translators_[i].id == translator && translators_[i].major == 2)) ++i;
    if (i == translators_.size()) return;
    forget_ = ForgetRun{translator};
    if (!translators_[i].unpair_send) {
        EndForget(Forgotten::How::kImpossible, "the translator has no unpair; the keyboard keeps the slot until Erase All Pairings");
        return;
    }
    if (rejected_.count(translator)) {
        EndForget(Forgotten::How::kNotHeld, "no slot of the keyboard holds bada's key; nothing to free");
        return;
    }
    unpair_.open = false;
    Note("freeing bada's slot on the keyboard");
    // A session of its own, whose auth is unpair (§3): the key stays until it ends. A pairing that
    // runs goes first; a conflict holds it (Tick).
    if (!op_ && phase_ != Phase::kConflict) begin_ = true;
}

void Link::CancelForget() {
    if (!forget_) return;
    forget_.reset();
    unpair_.open = false;
    Note("forget cancelled: the key is used again");
    if (!op_ && phase_ != Phase::kConflict) begin_ = true;
}

// Forget this keyboard ends: the key goes, and the link starts again without it.
void Link::EndForget(Forgotten::How how, const std::string& why) {
    const std::string id = forget_->translator;
    forget_.reset();
    unpair_.open = false;
    if (const auto k = keys_.find(id); k != keys_.end()) {
        crypto::Wipe(k->second.key.data(), k->second.key.size());
        keys_.erase(k);
    }
    rejected_.erase(id);
    forgotten_ = Forgotten{how, id};
    Note(why);
    if (!op_ && phase_ != Phase::kConflict) {
        EndSession();
        phase_ = Phase::kConnecting;
        begin_ = true;
    }
}

std::optional<Link::Forgotten> Link::TakeForgotten() {
    std::optional<Forgotten> out;
    out.swap(forgotten_);
    return out;
}

std::optional<Link::ForgetWait> Link::Waiting() const {
    using Kind = ForgetWait::Kind;
    if (!forget_) return std::nullopt;
    if (op_) return ForgetWait{Kind::kPairing, {}};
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

const Translator::Conflict* Link::Conflicting(const std::set<std::string>& running) const {
    for (const Translator& t : translators_) {
        if (const Translator::Conflict* c = t.Running(running)) return c;
    }
    return nullptr;
}

std::set<std::string> Link::WantedTake(const Host& host) const {
    std::set<std::string> out;
    if (!features_.count("take")) return out;
    for (const std::string& k : host.take) {
        if (translator().take.count(k)) out.insert(k);
    }
    return out;
}

// A major-1 translator always; a major-2 one with its key, while no slot has refused it (§5).
bool Link::Usable(size_t i) const {
    const Translator& t = translators_[i];
    return t.major == 1 || (random_ && keys_.count(t.id) && !rejected_.count(t.id));
}

void Link::EndSession() {
    take_.clear();
    down_.clear();
    states_.clear();
    step_ = Step::kHello;
    hello_.open = auth_.open = false;
    crypto::Wipe(kmac_.data(), kmac_.size());
    crypto::Wipe(kenc_.data(), kenc_.size());
    ctr_ = 0;
    last_seq_.reset();
    last_body_.reset();
    nk_.clear();
}

void Link::Select(size_t i) {
    current_ = i;
    EndSession();
    phase_ = Phase::kConnecting;
    unpaired_retry_ = false;
    features_.clear();
    version_.clear();
    unanswered_ = 0;
    last_sent_at_.reset();
    foreign_hello_ = false;
    slot_order_.clear();
    slot_try_ = 0;
    const Translator& t = translators_[i];
    if (const auto k = keys_.find(t.id); t.major == 2 && k != keys_.end()) {
        // The stored slot first, then the others (§4).
        slot_order_.push_back(k->second.slot);
        for (int s = 0; s < t.slots; ++s) {
            if (s != k->second.slot) slot_order_.push_back(s);
        }
    }
}

void Link::Begin(std::uint64_t) {
    begin_ = false;
    // A pending forget tries its own translator first (§3).
    for (size_t i = 0; forget_ && i < translators_.size(); ++i) {
        if (translators_[i].id == forget_->translator && Usable(i)) {
            Select(i);
            return;
        }
    }
    for (size_t i = 0; i < translators_.size(); ++i) {
        if (Usable(i)) {
            Select(i);
            return;
        }
    }
    // §4: a major-2 keyboard and no key it knows: nothing is sent until the user pairs.
    if (phase_ != Phase::kUnpaired) Note("no key for " + translator().id + ": pair the keyboard");
    EndSession();
    phase_ = Phase::kUnpaired;
    unpaired_retry_ = false;
}

bool Link::LeftOut() const {
    for (size_t i = 0; i < translators_.size(); ++i) {
        if (translators_[i].major == 2 && !Usable(i)) return true;
    }
    return false;
}

void Link::Advance(Phase reason, std::uint64_t now) {
    // Why a pending forget's translator was left, while another of the group is tried (§3, §5).
    if (forget_ && translator().id == forget_->translator) forget_left_ = reason;
    for (size_t i = current_ + 1; i < translators_.size(); ++i) {
        if (Usable(i)) {
            Select(i);
            Note("trying " + translator().id);
            return;
        }
    }
    bool any = false;
    for (size_t i = 0; i < translators_.size(); ++i) any = any || Usable(i);
    EndSession();
    if (!any) {
        phase_ = Phase::kUnpaired;
        unpaired_retry_ = false;
        return;
    }
    // §5: never given up: every translator again in a minute. A major-2 translator left out for
    // want of a usable key makes the link unpaired, still retried (its major-1 translators).
    phase_ = LeftOut() ? Phase::kUnpaired : reason;
    unpaired_retry_ = phase_ == Phase::kUnpaired;
    retry_at_ = now + 60000;
    Note("trying again in a minute");
}

void Link::Blocked(std::uint64_t now) {
    EndSession();
    phase_ = Phase::kBlocked;
    retry_at_ = now + static_cast<std::uint64_t>(translator().retry_ms);
    Note("blocked (another program used the channel, or the keyboard refuses tide now)");
}

void Link::Failed(const std::string& what, std::uint64_t now) {
    EndSession();
    phase_ = Phase::kError;
    retry_at_ = now + 60000;
    Note(what + "; trying again in a minute");
}

void Link::Finish(Outcome::Kind kind, int slot, std::string detail) {
    if (!op_) return;
    outcome_ = Outcome{kind, translators_[op_->index].id, op_->erase, slot, std::move(detail)};
    crypto::Wipe(op_->key.data(), op_->key.size());
    op_.reset();
    op_reply_.open = false;
    phase_ = Phase::kConnecting;
    begin_ = true;
}

bool Link::Pair(const std::string& translator, std::uint64_t now) {
    // Pairing waits for a pending forget: the user cancels it first (§3).
    if (op_ || !random_ || forget_) return false;
    for (size_t i = 0; i < translators_.size(); ++i) {
        if (translators_[i].id != translator || translators_[i].major != 2) continue;
        Bytes key(32);
        do random_(key.data(), key.size());
        while (std::all_of(key.begin(), key.end(), [](std::uint8_t b) { return b == 0; }));
        Select(i);
        phase_ = Phase::kPairing;
        op_ = Op{false, i, std::move(key), now, std::nullopt};
        Note("pairing: waiting for the confirmation on the keyboard");
        return true;
    }
    return false;
}

bool Link::UnpairAll(const std::string& translator, std::uint64_t now) {
    if (op_) return false;  // a pending forget waits for it, and its ok ends the forget (§3)
    for (size_t i = 0; i < translators_.size(); ++i) {
        if (translators_[i].id != translator || translators_[i].major != 2) continue;
        Select(i);
        phase_ = Phase::kPairing;
        op_ = Op{true, i, {}, now, std::nullopt};
        Note("erasing every pairing: waiting for the confirmation on the keyboard");
        return true;
    }
    return false;
}

void Link::Cancel() { Finish(Outcome::Kind::kCancelled); }

// §3: the request again every 500 ms, for up to 60 s, while the keyboard waits for the user.
std::optional<Bytes> Link::TickOp(std::uint64_t now) {
    Op& op = *op_;
    if (now - op.started >= 60000) {
        Note("not confirmed within 60 s");
        Finish(Outcome::Kind::kTimeout);
        return std::nullopt;
    }
    if (op.last_at && now - *op.last_at < 500) return std::nullopt;
    const Translator& t = translators_[op.index];
    Bytes r = op.erase ? t.UnpairAll() : t.Pair(op.key);
    if (r.empty()) {
        Finish(Outcome::Kind::kOther, -1, "no request");
        return std::nullopt;
    }
    op.last_at = now;
    op_reply_ = {true, now};
    return r;
}

std::optional<Bytes> Link::Tick(std::uint64_t now, const Translator::Conflict* conflict, const Host& host) {
    if (translators_.empty()) return std::nullopt;
    const auto sent_since = [&](std::uint64_t ms) { return !last_sent_at_ || now - *last_sent_at_ >= ms; };
    // Requests with no answer within a second are no longer answered (§4).
    while (!states_.empty() && now - states_.front().at > 1000) states_.pop_front();
    if (step_ == Step::kAuth && auth_.open && !auth_.Fresh(now)) {
        auth_.open = false;
        step_ = Step::kHello;
        last_sent_at_.reset();
        ++unanswered_;
    }
    // An unpair with no answer within a second: hello again (§3, §5).
    if (step_ == Step::kAuth && unpair_.open && !unpair_.Fresh(now)) {
        unpair_.open = false;
        step_ = Step::kHello;
        last_sent_at_.reset();
        ++unanswered_;
    }
    // §7: a conflicting program runs: no hello, no renewal (the lease runs out by itself).
    if (conflict) {
        if (op_) Finish(Outcome::Kind::kConflict, -1, conflict->name);
        if (phase_ != Phase::kConflict || conflict_ != conflict->id) {
            EndSession();
            phase_ = Phase::kConflict;
            conflict_ = conflict->id;
            conflict_name_ = conflict->name;
            Note(conflict->name + " is running; link paused");
        }
        return std::nullopt;
    }
    if (phase_ == Phase::kConflict) {
        conflict_.clear();
        begin_ = true;
        Note("the conflicting program quit; connecting again");
    }
    if (op_) return TickOp(now);
    if (begin_) Begin(now);
    switch (phase_) {
        case Phase::kUnpaired:
            // Only a group with a major-1 translator is tried again; one with major 2 alone waits
            // for the user to pair.
            if (!unpaired_retry_ || now < retry_at_) return std::nullopt;
            Begin(now);
            if (phase_ == Phase::kUnpaired) return std::nullopt;
            break;
        case Phase::kPairing:
        case Phase::kConflict:
            return std::nullopt;
        case Phase::kBlocked:
            if (now < retry_at_) return std::nullopt;
            phase_ = Phase::kConnecting;
            step_ = Step::kHello;
            unanswered_ = 0;
            last_sent_at_.reset();
            break;
        case Phase::kUnsupported:
        case Phase::kSilent:
        case Phase::kError:
            if (now < retry_at_) return std::nullopt;
            Begin(now);
            if (phase_ == Phase::kUnpaired) return std::nullopt;
            break;
        case Phase::kConnecting:
        case Phase::kHeld:
            break;
    }
    const Translator& t = translator();
    switch (step_) {
        case Step::kHello: {
            // hello, again every second until it is answered; a keyboard that never answers (a
            // stock firmware with the same ids) is tried a few times, then the next translator,
            // then a minute's rest.
            // A pending forget waits through it too (§3).
            if (unanswered_ >= 5) {
                Note("no answer to hello");
                Advance(Phase::kSilent, now);
                return std::nullopt;
            }
            if (!sent_since(1000)) return std::nullopt;
            Bytes nh;
            if (t.major == 2) {
                nh.resize(16);
                random_(nh.data(), nh.size());
                nh_ = nh;
                foreign_hello_ = false;
            }
            Bytes r = t.Hello(nh);
            if (r.empty()) return std::nullopt;
            ++unanswered_;
            hello_ = {true, now};
            last_sent_at_ = now;
            return r;
        }
        case Step::kAuth: {
            if (forget_ && forget_->translator == t.id) {
                // Forget this keyboard (§3): unpair instead of auth, with the slot being tried; one
                // try per challenge.
                if (unpair_.open) return std::nullopt;
                if (!features_.count("unpair")) {
                    EndForget(Forgotten::How::kImpossible,
                              "the keyboard can't unpair one key; it keeps the slot until Erase All Pairings");
                    return std::nullopt;
                }
                const Pairing& p = keys_.at(t.id);
                const Bytes label = Label("tide-unpair");
                const Bytes msg = Cat({&label, &nk_, &nh_});
                const crypto::Digest tag = crypto::Hmac(p.key.data(), p.key.size(), msg.data(), msg.size());
                Bytes r = t.Unpair(slot_order_[slot_try_], Bytes(tag.begin(), tag.begin() + 16));
                if (r.empty()) return std::nullopt;
                unpair_ = {true, now};
                last_sent_at_ = now;
                return r;
            }
            // One try per challenge (§4).
            if (auth_.open) return std::nullopt;
            const Pairing& p = keys_.at(t.id);
            const Bytes label = Label("tide-auth");
            const Bytes msg = Cat({&label, &nk_, &nh_});
            const crypto::Digest tag = crypto::Hmac(p.key.data(), p.key.size(), msg.data(), msg.size());
            Bytes r = t.Auth(slot_order_[slot_try_], Bytes(tag.begin(), tag.begin() + 16));
            if (r.empty()) return std::nullopt;
            auth_ = {true, now};
            last_sent_at_ = now;
            return r;
        }
        case Step::kSession: {
            // §5: a link that hears nothing from the keyboard takes nothing. Its replies come every
            // renewal; two seconds of silence and the renewals stop, so the lease runs out and the
            // keyboard gives the keys back to Windows.
            if (now - last_heard_ > 2000) {
                Note("the keyboard went quiet; letting the lease run out");
                EndSession();
                phase_ = Phase::kConnecting;
                last_sent_at_ = now;  // the next hello after a second
                unanswered_ = 0;
                return std::nullopt;
            }
            take_ = WantedTake(host);
            const Bytes body = t.StateBody(host, take_);
            // At least every third of the lease and once a second, and at once when the state
            // changed (§5).
            const std::uint64_t every = static_cast<std::uint64_t>(std::min(lease_ms_ / 3, 1000));
            if (last_body_ == body && !sent_since(every)) return std::nullopt;
            Bytes r;
            if (t.major == 2) {
                r = t.State(body, ctr_ + 1, kmac_);
                if (r.empty()) return std::nullopt;
                ++ctr_;
            } else {
                r = t.State(host, take_);
                if (r.empty()) return std::nullopt;
            }
            states_.push_back({now, ctr_, body});
            last_body_ = body;
            last_sent_at_ = now;
            return r;
        }
    }
    return std::nullopt;
}

std::optional<Link::Key> Link::Run(const Incoming& in) {
    if (in.dropped) Note("events were dropped");
    // A key bada doesn't take reaches Windows too, and is read there: only taken keys run.
    if (in.down) {
        if (phase_ != Phase::kHeld || !take_.count(in.code)) return std::nullopt;
        down_.insert(in.code);
        return Key{in.code, true, in.mods};
    }
    if (down_.erase(in.code)) return Key{in.code, false, in.mods};
    return std::nullopt;
}

std::optional<Link::Key> Link::Received(std::uint64_t now, const Bytes& report) {
    if (translators_.empty()) return std::nullopt;
    const Translator& t = translator();
    const Incoming in = t.Read(report);
    const std::string& id = t.id;
    switch (in.kind) {
        case Incoming::Kind::kOther:
            return std::nullopt;
        case Incoming::Kind::kKey:
            // Major 1: anything the keyboard sends is heard.
            if (t.major != 1) return std::nullopt;
            last_heard_ = now;
            unanswered_ = 0;
            return Run(in);
        case Incoming::Kind::kSealedKey: {
            // §4: only while held, only a seq above the last one used.
            if (t.major != 2 || phase_ != Phase::kHeld || in.enc.size() != 8) return std::nullopt;
            if (last_seq_ && in.seq <= *last_seq_) return std::nullopt;
            const Bytes p = Crypt(kenc_, 'E', in.seq, in.enc);
            Incoming key;
            if (!t.KeyOf(p[0], p[1], p[2], p[7], &key)) return std::nullopt;
            last_seq_ = in.seq;
            key.seq = in.seq;
            return Run(key);
        }
        case Incoming::Kind::kHello: {
            if (phase_ == Phase::kConflict || op_) return std::nullopt;
            const bool asked = hello_.Fresh(now);
            if (t.major == 2 && in.status == "ok") {
                const bool ours = asked && in.echo.size() == 4 && nh_.size() == 16 &&
                                  crypto::Equal(in.echo.data(), nh_.data(), 4);
                if (!ours) {
                    // Someone else's challenge, which replaced ours on the keyboard.
                    foreign_hello_ = true;
                    return std::nullopt;
                }
            }
            if (!asked || step_ != Step::kHello) return std::nullopt;
            hello_.open = false;
            last_heard_ = now;
            unanswered_ = 0;
            if (in.major >= 0 && in.minor >= 0) version_ = std::to_string(in.major) + "." + std::to_string(in.minor);
            if (in.status == "ok") {
                features_ = in.features;
                lease_ms_ = in.lease_ms > 0 ? in.lease_ms : 3000;
                if (t.major == 1) {
                    if (phase_ != Phase::kHeld) {
                        Note("lease held (" + Join(in.features) + ", " + std::to_string(in.lease_ms) + " ms)");
                    }
                    phase_ = Phase::kHeld;
                    step_ = Step::kSession;
                    last_body_.reset();  // the state goes at the next tick
                    states_.clear();
                } else {
                    nk_ = in.nk;
                    step_ = Step::kAuth;  // auth goes at the next tick
                    auth_.open = false;
                }
            } else if (in.status == "blocked") {
                Blocked(now);
            } else if (in.status == "unsupported") {
                Note("the keyboard doesn't speak tide " + std::to_string(t.major) + " (" + id + ")");
                Advance(Phase::kUnsupported, now);
            } else {
                error_status_ = in.status;
                Failed("hello answered " + in.status, now);
            }
            return std::nullopt;
        }
        case Incoming::Kind::kAuth: {
            if (t.major != 2 || step_ != Step::kAuth || !auth_.Fresh(now)) return std::nullopt;
            auth_.open = false;
            last_heard_ = now;
            if (in.status == "ok") {
                const Pairing& p = keys_.at(id);
                const Bytes mac_label = Label("tide-mac"), enc_label = Label("tide-enc");
                const Bytes mac = Cat({&mac_label, &nk_, &nh_});
                const Bytes enc = Cat({&enc_label, &nk_, &nh_});
                kmac_ = crypto::Hmac(p.key.data(), p.key.size(), mac.data(), mac.size());
                kenc_ = crypto::Hmac(p.key.data(), p.key.size(), enc.data(), enc.size());
                ctr_ = 0;  // the first state carries 1
                last_seq_.reset();
                if (in.lease_ms > 0) lease_ms_ = in.lease_ms;
                step_ = Step::kSession;
                last_body_.reset();
                states_.clear();
                const int slot = slot_order_[slot_try_];
                if (slot != p.slot) {
                    keys_[id].slot = slot;
                    changes_.push_back({id, keys_[id]});
                    Note("the key is in slot " + std::to_string(slot));
                }
                slot_order_.erase(slot_order_.begin() + static_cast<std::ptrdiff_t>(slot_try_));
                slot_order_.insert(slot_order_.begin(), slot);
                slot_try_ = 0;
            } else if (in.status == "no-session") {
                step_ = Step::kHello;
                last_sent_at_.reset();
            } else if (in.status == "auth-failed") {
                if (foreign_hello_) {
                    Note("another program's hello replaced the challenge; again");
                } else if (++slot_try_ < slot_order_.size()) {
                    Note("slot " + std::to_string(slot_order_[slot_try_ - 1]) + " doesn't hold the key; trying slot " +
                         std::to_string(slot_order_[slot_try_]));
                } else {
                    // Every slot refused it: the keyboard's pairings were erased (§4).
                    rejected_.insert(id);
                    Note("no slot of the keyboard holds bada's key: pair it again");
                    Advance(Phase::kUnpaired, now);
                    return std::nullopt;
                }
                step_ = Step::kHello;
                last_sent_at_.reset();
            } else if (in.status == "blocked") {
                Blocked(now);
            } else {
                Failed("auth answered " + in.status, now);
            }
            return std::nullopt;
        }
        case Incoming::Kind::kState: {
            if (step_ != Step::kSession || states_.empty()) return std::nullopt;
            if (t.major == 2 && in.status == "ok") {
                // It must decrypt to a state this harness sent and has no answer for (§4).
                if (in.enc.size() != 6) return std::nullopt;
                auto it = states_.begin();
                Bytes p;
                for (; it != states_.end(); ++it) {
                    p = Crypt(kenc_, 'R', it->ctr, in.enc);
                    if (std::equal(it->body.begin(), it->body.end(), p.begin())) break;
                }
                if (it == states_.end()) return std::nullopt;
                states_.erase(states_.begin(), it + 1);
                last_heard_ = now;
                unanswered_ = 0;
                const int remaining = p[4] | (p[5] << 8);
                if (remaining > 0) lease_ms_ = remaining;
                if (phase_ != Phase::kHeld) {
                    phase_ = Phase::kHeld;
                    Note("lease held (" + Join(features_) + ", " + std::to_string(lease_ms_) + " ms)");
                }
                return std::nullopt;
            }
            states_.pop_front();
            last_heard_ = now;
            unanswered_ = 0;
            if (in.status == "ok") return std::nullopt;
            if (in.status == "no-session" || in.status == "auth-failed") {
                // The lease ran out (the keyboard was busy, or the PC slept), or another harness
                // authenticated: start again.
                Note(in.status == "no-session" ? "the lease ran out; connecting again"
                                               : "another session replaced this one; connecting again");
                EndSession();
                phase_ = Phase::kConnecting;
                last_sent_at_.reset();
            } else if (in.status == "blocked") {
                Blocked(now);
            } else {
                Failed("state answered " + in.status, now);
            }
            return std::nullopt;
        }
        case Incoming::Kind::kUnpair: {
            // Forget this keyboard (§3): the key goes only once the slot is free, or no slot holds it.
            if (!forget_ || step_ != Step::kAuth || !unpair_.Fresh(now)) return std::nullopt;
            unpair_.open = false;
            last_heard_ = now;
            unanswered_ = 0;
            if (in.status == "ok") {
                EndForget(Forgotten::How::kFreed, "slot " + std::to_string(slot_order_[slot_try_]) + " freed on the keyboard");
            } else if (in.status == "auth-failed" && foreign_hello_) {
                Note("another program's hello replaced the challenge; again");
                step_ = Step::kHello;
                last_sent_at_.reset();
            } else if (in.status == "auth-failed") {
                if (++slot_try_ < slot_order_.size()) {
                    step_ = Step::kHello;  // the next slot
                    last_sent_at_.reset();
                } else {
                    EndForget(Forgotten::How::kNotHeld, "no slot of the keyboard holds bada's key; nothing to free");
                }
            } else if (in.status == "no-session") {
                step_ = Step::kHello;
                last_sent_at_.reset();
            } else if (in.status == "blocked") {
                Blocked(now);
            } else {
                // The keyboard couldn't do it now: the forget waits, and tries again in a minute.
                error_status_ = in.status;
                Failed("unpair answered " + in.status, now);
            }
            return std::nullopt;
        }
        case Incoming::Kind::kPair:
        case Incoming::Kind::kUnpairAll: {
            const bool erase = in.kind == Incoming::Kind::kUnpairAll;
            if (!op_ || op_->erase != erase || !op_reply_.Fresh(now)) return std::nullopt;
            op_reply_.open = false;
            last_heard_ = now;
            if (in.status == "presence-needed") return std::nullopt;  // sent again in 500 ms
            if (in.status == "ok" && erase) {
                keys_.erase(id);
                rejected_.erase(id);
                changes_.push_back({id, std::nullopt});
                Note("every pairing on the keyboard is erased");
                // Every slot is free: a pending forget is done too (§3).
                if (forget_) {
                    forgotten_ = Forgotten{Forgotten::How::kFreed, forget_->translator};
                    forget_.reset();
                    unpair_.open = false;
                }
                Finish(Outcome::Kind::kErased);
            } else if (in.status == "ok") {
                if (in.slot < 0 || in.slot >= 255) {
                    Finish(Outcome::Kind::kOther, -1, "no slot");
                    return std::nullopt;
                }
                Pairing p;
                p.slot = in.slot;
                std::copy(op_->key.begin(), op_->key.end(), p.key.begin());
                keys_[id] = p;
                rejected_.erase(id);
                changes_.push_back({id, p});
                Note("paired, in slot " + std::to_string(in.slot));
                Finish(Outcome::Kind::kPaired, in.slot);
            } else if (in.status == "bad-value" && !erase) {
                Note("every slot on the keyboard is used");
                Finish(Outcome::Kind::kFull);
            } else if (in.status == "blocked") {
                Note("blocked");
                Finish(Outcome::Kind::kBlocked);
            } else {
                Note((erase ? "unpair_all answered " : "pair answered ") + in.status);
                Finish(Outcome::Kind::kOther, -1, in.status);
            }
            return std::nullopt;
        }
    }
    return std::nullopt;
}

json::Value Link::Published() const {
    json::Value v = json::Object();
    const Translator& t = translator();
    v.Set("translator", json::Str(t.id));
    v.Set("state", json::Str(PhaseName(phase_)));
    v.Set("version", json::Str(!version_.empty() ? version_ : std::to_string(t.major) + "." + std::to_string(t.minor)));
    json::Value features = json::Array();
    for (const std::string& f : features_) features.Push(json::Str(f));
    v.Set("features", std::move(features));
    json::Value take = json::Array();
    for (const std::string& k : take_) take.Push(json::Str(k));
    v.Set("take", std::move(take));
    bool paired = false;
    // A key every slot refused isn't one the keyboard knows.
    for (const Translator& other : translators_) {
        paired = paired || (other.major == 2 && keys_.count(other.id) && !rejected_.count(other.id));
    }
    v.Set("paired", json::Bool(paired));
    v.Set("conflict", conflict_.empty() ? json::Null() : json::Str(conflict_));
    return v;
}

}  // namespace bada::tide
