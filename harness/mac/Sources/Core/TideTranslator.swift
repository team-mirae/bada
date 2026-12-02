import Foundation

// bada-tide (docs/bada-tide-v2.md): a translator file, its report templates and the deny list. Pure:
// no device access, so the tests can run it.

/// One template: a report's bytes, space-separated: a hex byte or a field (`{mode}`, `{lease_ms:le16}`,
/// `{nk:16}`).
struct TideTemplate: Equatable {
    enum Token: Equatable {
        case byte(UInt8)
        /// A number of 1, 2 or 4 bytes.
        case field(String, width: Int, bigEndian: Bool)
        /// `count` bytes, as they are.
        case bytes(String, count: Int)
    }
    let tokens: [Token]

    init?(_ text: String) {
        var tokens: [Token] = []
        for part in text.split(separator: " ") {
            if part.hasPrefix("{") && part.hasSuffix("}") {
                let inner = part.dropFirst().dropLast().split(separator: ":", omittingEmptySubsequences: false)
                guard let name = inner.first, !name.isEmpty, inner.count <= 2 else { return nil }
                var width = 1, big = false
                if inner.count == 2 {
                    switch inner[1] {
                    case "le16": width = 2
                    case "le32": width = 4
                    case "be16": width = 2; big = true
                    case "be32": width = 4; big = true
                    default:
                        guard let n = Int(inner[1]), (1...99).contains(n), !inner[1].hasPrefix("0") else { return nil }
                        tokens.append(.bytes(String(name), count: n))
                        continue
                    }
                }
                tokens.append(.field(String(name), width: width, bigEndian: big))
            } else {
                guard part.count == 2, let b = UInt8(part, radix: 16) else { return nil }
                tokens.append(.byte(b))
            }
        }
        guard !tokens.isEmpty else { return nil }
        self.tokens = tokens
    }

    /// The template's bytes, before any field, as upper-case hex ("AA AA F1"): for the deny list.
    var literalPrefix: String {
        var out: [String] = []
        for t in tokens {
            guard case .byte(let b) = t else { break }
            out.append(String(format: "%02X", b))
        }
        return out.joined(separator: " ")
    }

    /// The width of a field, in bytes; nil if the template has no field of that name.
    func width(of name: String) -> Int? {
        for t in tokens {
            switch t {
            case .field(let n, let w, _) where n == name: return w
            case .bytes(let n, let c) where n == name: return c
            default: continue
            }
        }
        return nil
    }

    /// A report of `size` bytes with the fields filled in; nil if a field is missing (or a byte field
    /// has another length) or the report is too long.
    func encode(_ fields: [String: Int], bytes: [String: [UInt8]] = [:], size: Int) -> [UInt8]? {
        var out: [UInt8] = []
        for t in tokens {
            switch t {
            case .byte(let b): out.append(b)
            case .field(let name, let width, let big):
                guard let v = fields[name] else { return nil }
                var bs = (0..<width).map { UInt8((v >> (8 * $0)) & 0xFF) }
                if big { bs.reverse() }
                out += bs
            case .bytes(let name, let count):
                guard let v = bytes[name], v.count == count else { return nil }
                out += v
            }
        }
        guard out.count <= size else { return nil }
        return out + [UInt8](repeating: 0, count: size - out.count)
    }

    /// What a matching report holds: its number fields and its byte fields.
    struct Fields: Equatable {
        var ints: [String: Int] = [:]
        var bytes: [String: [UInt8]] = [:]
        subscript(_ name: String) -> Int? { ints[name] }
    }

    /// The fields of a report that matches the template (every literal byte equal); nil if it doesn't.
    func decode(_ report: [UInt8]) -> Fields? {
        var fields = Fields()
        var i = 0
        for t in tokens {
            switch t {
            case .byte(let b):
                guard i < report.count, report[i] == b else { return nil }
                i += 1
            case .field(let name, let width, let big):
                guard i + width <= report.count else { return nil }
                var bs = Array(report[i..<(i + width)])
                if big { bs.reverse() }
                fields.ints[name] = bs.enumerated().reduce(0) { $0 | Int($1.element) << (8 * $1.offset) }
                i += width
            case .bytes(let name, let count):
                guard i + count <= report.count else { return nil }
                fields.bytes[name] = Array(report[i..<(i + count)])
                i += count
            }
        }
        return fields
    }
}

/// A `bada-tide-translator/1` file (bada-tide §8), as a harness uses it: tide major 1 or 2.
struct TideTranslator {
    struct Match: Equatable { var vendorID, productID, usagePage, usage, reportSize: Int; var versionMin, versionMax: Int? }
    struct Conflict: Equatable { var id, name, reason: String; var bundleIDs: [String] }
    struct Message { var send, reply: TideTemplate }

    static let format = "bada-tide-translator/1"
    /// The tide majors this harness speaks, with the minor of each.
    static let speaks = [1: 0, 2: 0]
    /// The one security scheme of major 2 (bada-tide §4).
    static let scheme = "paired-hmac-sha256-chacha20"
    /// The seven keys tide knows (the standard, §4).
    static let keys = ["Backquote", "NonConvert", "Convert", "KanaMode", "Lang2", "Lang1", "CapsLock"]

    var id: String
    var name: String
    var match: Match
    /// The keyboard's tide major and minor.
    var major: Int
    var minor: Int
    var hello, state: Message
    var keyRecv: TideTemplate
    /// Major 2 only; `unpair` is optional.
    var pair, unpairAll, auth, unpair: Message?
    /// Major 2: what the user does to confirm a pairing, and how many keys the keyboard keeps.
    var pairing: String
    var slots: Int
    /// Status names by number; major 1's `no-lease` is read as `no-session`.
    var status: [String: Int]
    var modeValue: [String: Int]
    var profileNone: Int
    var features: [String: Int]
    var usage: [String: Int]
    var take: [String: Int]
    var edge: [String: Int]
    var dropped: Int
    var retryMs: Int
    var conflicts: [Conflict]

    var isPaired: Bool { major == 2 }

    enum Problem: Error, Equatable { case invalid(String), denied(String) }

    /// Reads a translator; throws `invalid` (with what's wrong) or `denied` (bada-tide §10).
    init(json: Data) throws {
        guard let o = (try? JSONSerialization.jsonObject(with: json)) as? [String: Any] else { throw Problem.invalid("not a JSON object") }
        guard o["format"] as? String == Self.format else { throw Problem.invalid("format isn't \(Self.format)") }
        func obj(_ v: Any?, _ what: String) throws -> [String: Any] {
            guard let d = v as? [String: Any] else { throw Problem.invalid("\(what) is missing") }
            return d
        }
        func int(_ d: [String: Any], _ k: String, _ what: String) throws -> Int {
            guard let n = d[k] as? Int else { throw Problem.invalid("\(what).\(k) is missing") }
            return n
        }
        func ints(_ v: Any?, _ what: String) throws -> [String: Int] {
            guard let d = v as? [String: Any] else { throw Problem.invalid("\(what) is missing") }
            var out: [String: Int] = [:]
            for (k, v) in d {
                guard let n = v as? Int else { throw Problem.invalid("\(what).\(k) isn't a number") }
                out[k] = n
            }
            return out
        }
        func template(_ d: [String: Any], _ k: String, _ what: String) throws -> TideTemplate {
            guard let s = d[k] as? String, let t = TideTemplate(s) else { throw Problem.invalid("\(what).\(k) isn't a template") }
            return t
        }
        func message(_ k: String) throws -> Message {
            let d = try obj(o[k], k)
            return Message(send: try template(d, "send", k), reply: try template(d, "reply", k))
        }
        guard let id = o["id"] as? String, !id.isEmpty else { throw Problem.invalid("id is missing") }
        self.id = id
        name = o["name"] as? String ?? id
        let m = try obj(o["match"], "match")
        match = Match(vendorID: try int(m, "vendor_id", "match"), productID: try int(m, "product_id", "match"),
                      usagePage: try int(m, "usage_page", "match"), usage: try int(m, "usage", "match"),
                      reportSize: try int(m, "report_size", "match"),
                      versionMin: m["version_min"] as? Int, versionMax: m["version_max"] as? Int)
        let version = try obj(o["version"], "version")
        guard let major = version["major"] as? Int, Self.speaks[major] != nil else {
            throw Problem.invalid("version.major isn't one of \(Self.speaks.keys.sorted().map(String.init).joined(separator: ", "))")
        }
        self.major = major
        minor = version["minor"] as? Int ?? 0
        hello = try message("hello")
        state = try message("state")
        keyRecv = try template(try obj(o["key"], "key"), "recv", "key")
        let values = try obj(o["values"], "values")
        var status = try ints(values["status"], "values.status")
        let needed: [String]
        if major == 2 {
            let security = try obj(o["security"], "security")
            guard security["scheme"] as? String == Self.scheme else { throw Problem.invalid("security.scheme isn't \(Self.scheme)") }
            pairing = security["pairing"] as? String ?? ""
            slots = security["slots"] as? Int ?? 4
            guard (1...255).contains(slots) else { throw Problem.invalid("security.slots is out of range") }
            pair = try message("pair")
            unpairAll = try message("unpair_all")
            auth = try message("auth")
            unpair = o["unpair"] == nil ? nil : try message("unpair")
            needed = ["ok", "unsupported", "no-session", "bad-value", "blocked", "presence-needed", "auth-failed"]
        } else {
            for k in ["security", "pair", "unpair_all", "unpair", "auth"] where o[k] != nil { throw Problem.invalid("\(k) is only for tide major 2") }
            pairing = ""
            slots = 0
            needed = ["ok", "unsupported", "no-lease", "bad-value", "blocked"]
        }
        for s in needed where status[s] == nil { throw Problem.invalid("values.status.\(s) is missing") }
        if let n = status.removeValue(forKey: "no-lease") { status["no-session"] = n }
        self.status = status
        modeValue = try ints(values["mode"], "values.mode")
        guard modeValue["muhenkan"] != nil, modeValue["henkan"] != nil else { throw Problem.invalid("values.mode needs muhenkan and henkan") }
        profileNone = try int(values, "profile_none", "values")
        features = try ints(values["features"], "values.features")
        usage = try ints(values["usage"], "values.usage")
        take = try ints(values["take"], "values.take")
        edge = try ints(values["edge"], "values.edge")
        guard edge["up"] != nil, edge["down"] != nil else { throw Problem.invalid("values.edge needs up and down") }
        guard values["mods"] as? String == "hid" else { throw Problem.invalid("values.mods isn't \"hid\"") }
        for k in usage.keys where !Self.keys.contains(k) { throw Problem.invalid("values.usage.\(k) is no language key") }
        for k in take.keys where !Self.keys.contains(k) { throw Problem.invalid("values.take.\(k) is no language key") }
        dropped = (values["flags"] as? [String: Any])?["dropped"] as? Int ?? 0
        retryMs = o["retry_ms"] as? Int ?? 10000
        conflicts = ((o["conflicts"] as? [[String: Any]]) ?? []).compactMap { c in
            guard let id = c["id"] as? String else { return nil }
            let bundles = ((c["match"] as? [String: Any])?["macos"] as? [String: Any])?["bundle_id"] as? [String] ?? []
            return Conflict(id: id, name: c["name"] as? String ?? id, reason: c["reason"] as? String ?? "", bundleIDs: bundles)
        }
        if major == 2 { try checkFields() }
        if let refused = Self.refused(sends: sends, reportSize: match.reportSize) {
            throw Problem.denied(refused)
        }
    }

    /// The fields major 2's cryptography needs, each of its width (bada-tide §8, "Fields").
    private func checkFields() throws {
        let need: [(String, TideTemplate?, String, Int)] = [
            ("pair.send", pair?.send, "key", 32), ("pair.reply", pair?.reply, "slot", 1),
            ("hello.send", hello.send, "nh", 16), ("hello.reply", hello.reply, "nk", 16), ("hello.reply", hello.reply, "nh_echo", 4),
            ("auth.send", auth?.send, "slot", 1), ("auth.send", auth?.send, "tag", 16),
            ("state.send", state.send, "ctr", 4), ("state.send", state.send, "tag", 12), ("state.reply", state.reply, "enc", 6),
            ("key.recv", keyRecv, "seq", 4), ("key.recv", keyRecv, "enc", 8),
        ]
        let optional: [(String, TideTemplate?, String, Int)] = unpair == nil ? [] :
            [("unpair.send", unpair?.send, "slot", 1), ("unpair.send", unpair?.send, "tag", 16), ("unpair.reply", unpair?.reply, "status", 1)]
        for (what, t, field, width) in need + optional where t?.width(of: field) != width {
            throw Problem.invalid("\(what) needs {\(field)} of \(width) byte\(width == 1 ? "" : "s")")
        }
        for (what, t) in [("hello.reply", hello.reply), ("state.reply", state.reply), ("auth.reply", auth!.reply),
                          ("pair.reply", pair!.reply), ("unpair_all.reply", unpairAll!.reply)] where t.width(of: "status") != 1 {
            throw Problem.invalid("\(what) needs {status}")
        }
    }

    /// Every send template, by message name.
    var sends: [(String, TideTemplate)] {
        [("pair", pair?.send), ("unpair_all", unpairAll?.send), ("unpair", unpair?.send), ("hello", hello.send), ("auth", auth?.send), ("state", state.send)]
            .compactMap { name, t in t.map { (name, $0) } }
    }

    // MARK: bada-tide §10

    static let deniedPFU = (0..<8).map { String(format: "AA AA E%X", $0) } + ["AA AA 86", "AA AA 04", "AA AA 07", "AA AA 08", "AA AA D0"]
    static let deniedVIA = ["05", "07", "0B", "0C", "12", "13"]

    /// The message whose send template begins like a known dangerous request, or nil.
    static func refused(sends: [(String, TideTemplate)], reportSize: Int) -> String? {
        for (name, t) in sends {
            let prefix = t.literalPrefix
            if deniedPFU.contains(where: { prefix.hasPrefix($0) }) { return name }
            if reportSize == 32, let first = prefix.split(separator: " ").first, deniedVIA.contains(String(first)) { return name }
        }
        return nil
    }

    // MARK: Messages

    var size: Int { match.reportSize }

    /// `nh`: major 2's challenge, 16 bytes.
    func helloReport(nh: [UInt8] = []) -> [UInt8]? {
        hello.send.encode(["major": major, "minor": Self.speaks[major] ?? 0], bytes: ["nh": nh], size: size)
    }

    /// The state's four bytes: mode, profile, caps, take mask. `profile`: index in the key table's
    /// cycle, or nil. `take`: codes of §6.
    func stateBody(mode: Mode, profile: Int?, caps: Bool, take keys: Set<String>) -> [UInt8] {
        let mask = keys.reduce(0) { $0 | (take[$1] ?? 0) }
        return [modeValue[mode.rawValue] ?? 0, profile.map { min($0, 254) } ?? profileNone, caps ? 1 : 0, mask].map { UInt8(truncatingIfNeeded: $0) }
    }

    private func stateFields(_ body: [UInt8]) -> [String: Int] {
        ["mode": Int(body[0]), "profile": Int(body[1]), "caps": Int(body[2]), "take": Int(body[3])]
    }

    /// Major 1's state report.
    func stateReport(_ body: [UInt8]) -> [UInt8]? {
        state.send.encode(stateFields(body), size: size)
    }

    /// Major 2's state report: with the counter and its tag.
    func stateReport(_ body: [UInt8], ctr: UInt32, kmac: [UInt8]) -> [UInt8]? {
        var fields = stateFields(body)
        fields["ctr"] = Int(ctr)
        return state.send.encode(fields, bytes: ["tag": TideCrypto.stateTag(kmac: kmac, ctr: ctr, body: body)], size: size)
    }

    func authReport(slot: Int, tag: [UInt8]) -> [UInt8]? {
        auth?.send.encode(["slot": slot], bytes: ["tag": tag], size: size)
    }

    func pairReport(key: [UInt8]) -> [UInt8]? { pair?.send.encode([:], bytes: ["key": key], size: size) }
    func unpairAllReport() -> [UInt8]? { unpairAll?.send.encode([:], size: size) }
    func unpairReport(slot: Int, tag: [UInt8]) -> [UInt8]? {
        unpair?.send.encode(["slot": slot], bytes: ["tag": tag], size: size)
    }

    /// What a report from the keyboard is, before any cryptography.
    enum Incoming: Equatable {
        case hello(status: String, major: Int, minor: Int, features: Set<String>, leaseMs: Int, nk: [UInt8], echo: [UInt8])
        case auth(status: String, leaseMs: Int)
        case state(status: String, enc: [UInt8])
        case pair(status: String, slot: Int)
        case unpairAll(status: String)
        case unpair(status: String)
        /// A key event in the clear: major 1's, or major 2's once decrypted (TideLink).
        case key(code: String, down: Bool, mods: Mods, seq: Int, dropped: Bool)
        /// Major 2's key event as it comes: the counter and the encrypted fields.
        case sealedKey(seq: UInt32, enc: [UInt8])
        case other
    }

    func read(_ report: [UInt8]) -> Incoming {
        if let f = keyRecv.decode(report) {
            if isPaired {
                guard let seq = f["seq"], let enc = f.bytes["enc"] else { return .other }
                return .sealedKey(seq: UInt32(truncatingIfNeeded: seq), enc: enc)
            }
            return key(usage: f["usage"], edge: f["edge"], mods: f["mods"], seq: f["seq"] ?? 0, flags: f["flags"])
        }
        if let f = hello.reply.decode(report) {
            let have = f["features"] ?? 0
            return .hello(status: statusName(f["status"]), major: f["major"] ?? major, minor: f["minor"] ?? 0,
                          features: Set(features.filter { have & $0.value != 0 }.keys),
                          leaseMs: f["lease_ms"] ?? 3000, nk: f.bytes["nk"] ?? [], echo: f.bytes["nh_echo"] ?? [])
        }
        if let f = state.reply.decode(report) { return .state(status: statusName(f["status"]), enc: f.bytes["enc"] ?? []) }
        if let f = auth?.reply.decode(report) { return .auth(status: statusName(f["status"]), leaseMs: f["remaining_ms"] ?? 3000) }
        if let f = pair?.reply.decode(report) { return .pair(status: statusName(f["status"]), slot: f["slot"] ?? 0) }
        if let f = unpairAll?.reply.decode(report) { return .unpairAll(status: statusName(f["status"])) }
        if let f = unpair?.reply.decode(report) { return .unpair(status: statusName(f["status"])) }
        return .other
    }

    /// A key event's fields, as numbers: the language key, or .other for a key that is none.
    func key(usage u: Int?, edge e: Int?, mods m: Int?, seq: Int, flags: Int?) -> Incoming {
        guard let u, let code = usage.first(where: { $0.value == u })?.key else { return .other }
        let hid = m ?? 0
        var mods: Mods = []
        if hid & 0x11 != 0 { mods.insert(.ctrl) }
        if hid & 0x22 != 0 { mods.insert(.shift) }
        if hid & 0x44 != 0 { mods.insert(.alt) }
        if hid & 0x88 != 0 { mods.insert(.meta) }
        return .key(code: code, down: e == edge["down"], mods: mods, seq: seq,
                    dropped: dropped != 0 && (flags ?? 0) & dropped != 0)
    }

    private func statusName(_ v: Int?) -> String { status.first(where: { $0.value == v })?.key ?? "unknown" }
}

extension Mods {
    /// The modifiers' names, for the helper's pipe (`ctrl`, `alt`, `shift`, `meta`).
    var names: [String] { Mods.named.filter { contains($0.mod) }.map(\.name) }
    init(names: [String]) {
        self = []
        for (name, mod) in Mods.named where names.contains(name) { insert(mod) }
    }
}

// MARK: Shipped translators (bada-tide v2 §11)

/// What the platform lists about one connected HID interface: no report is read or sent.
struct TideDevice: Equatable {
    var vendorID, productID, usagePage, usage, version: Int
}

extension TideTranslator.Match {
    /// Whether a connected interface is the one this match names (its version within the bounds).
    func matches(_ d: TideDevice) -> Bool {
        d.vendorID == vendorID && d.productID == productID && d.usagePage == usagePage && d.usage == usage
            && versionMin.map { d.version >= $0 } ?? true && versionMax.map { d.version <= $0 } ?? true
    }
}

extension TideTranslator {
    /// The shipped translators to offer (bada-tide v2 §11), one group for each connected keyboard:
    /// those that match it and that the settings folder has no translator with the id of, the
    /// highest major first. Turning a keyboard on turns on its whole group.
    static func offers(shipped: [TideTranslator], on ids: Set<String>, connected: [TideDevice]) -> [[TideTranslator]] {
        var groups: [[TideTranslator]] = []
        for d in connected {
            let group = shipped.filter { !ids.contains($0.id) && $0.match.matches(d) }.sorted { $0.major > $1.major }
            if !group.isEmpty && !groups.contains(where: { $0.map(\.id) == group.map(\.id) }) { groups.append(group) }
        }
        return groups
    }
}
