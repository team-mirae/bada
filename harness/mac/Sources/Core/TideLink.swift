import Foundation

// bada-tide's link to one keyboard (docs/bada-tide-v2.md §3–§7), as a state machine with no device:
// the helper (TideHelper) moves reports in and out and runs the clock; everything it decides is here,
// so the tests can drive it with a keyboard of their own.

/// The input method's state, as `state` carries it (§2).
struct TideHost: Equatable {
    var mode = Mode.muhenkan
    var profile: Int?
    var caps = false
    /// The keys the input method asks to take (§6).
    var take: Set<String> = []
}

/// A pairing key (§3): the slot the keyboard keeps it in, and K.
struct TideKey: Equatable {
    var slot: Int
    var key: [UInt8]
}

final class TideLink {
    enum Phase: String { case connecting, held, conflict, blocked, unsupported, silent, unpaired, pairing, error }

    /// What a pairing or an erase came to (§3).
    enum Outcome: Equatable {
        case waiting, paired(slot: Int), erased, timeout, full, blocked, cancelled
        case failed(String)
    }

    /// Why a pending forget waits (§3): it goes on by itself once the reason is gone.
    enum ForgetWait: Equatable {
        case conflict(String)   // the program's name (§7)
        case blocked, silent, pairing
        case otherMajor         // the keyboard answered `unsupported` to tide 2's hello
        case answered(String)   // the keyboard answered unpair (or hello) with this status
    }

    /// How a forget ended (§3): the key goes in each case.
    enum Forgot: Equatable {
        case freed        // unpair ok (or every pairing erased)
        case notHeld      // no slot holds the key: nothing to free
        case impossible   // no `unpair` in the translator or the keyboard: it keeps the slot
    }

    struct KeyEvent: Equatable {
        var code: String
        var down: Bool
        var mods: Mods
    }

    /// The translators that match this keyboard, the highest major first (§5, "One keyboard, two majors").
    let candidates: [TideTranslator]
    /// The stored keys, by translator id (the helper reads them from the Keychain).
    private(set) var keys: [String: TideKey]
    private let random: (Int) -> [UInt8]

    private(set) var phase = Phase.connecting
    private(set) var index = 0
    var translator: TideTranslator { candidates[index] }
    private(set) var features: Set<String> = []
    /// The keyboard's tide version, from its last `hello` reply.
    private(set) var version: String?
    private(set) var conflict: String?
    private var conflictName = ""
    private var forgetLeft = Phase.unsupported
    /// The status of the last answer that put the link in `error`.
    private var lastStatus = ""
    /// The keys taken now (§6).
    private(set) var take: Set<String> = []

    // What the helper takes out after each call.
    var events: [KeyEvent] = []
    var notes: [String] = []
    /// Keys to store (or, nil, to delete), by translator id.
    var stored: [(id: String, key: TideKey?)] = []
    /// The latest pairing outcome, by translator id.
    var outcome: (id: String, outcome: Outcome)?
    /// A forget that ended, by translator id.
    var forgot: (id: String, how: Forgot)?

    // The lease and its retries.
    private var leaseMs = 3000
    private var retryAt: TimeInterval = 0
    private var lastSentAt: TimeInterval = -.infinity
    private var lastSent: [UInt8]?
    private var lastHeard: TimeInterval = -.infinity
    private var unanswered = 0
    /// The request waiting for its reply (§4: only a reply to one counts), and when it went.
    private var outstanding: (kind: String, at: TimeInterval)?

    // Major 2's session (§4).
    private var nh: [UInt8] = []
    private var nk: [UInt8]?
    private var authPending = false
    private var foreignHello = false
    private var slot = 0
    private var triedSlots: Set<Int> = []
    private var kmac, kenc: [UInt8]?
    private var ctr: UInt32 = 0
    /// The states sent in the last second: counter → body, to match their encrypted replies.
    private var sentStates: [(ctr: UInt32, body: [UInt8], at: TimeInterval)] = []
    private var lastBody: [UInt8]?
    private var verified = false
    private var lastSeq: Int64 = -1
    /// Translators whose key no slot accepted: the keyboard's pairings were erased.
    private var rejected: Set<String> = []
    /// Taken keys whose press ran here: their release runs here too, whatever take is by then.
    private var down: Set<String> = []

    private struct Pairing {
        var erase: Bool
        var id: String
        var key: [UInt8]
        var started: TimeInterval
        var lastSent: TimeInterval
    }
    private var pairing: Pairing?
    /// Forget this keyboard (§3): the translator whose key is being forgotten. While set, the key is
    /// used for nothing else: its session's `auth` is `unpair`, and nothing is taken.
    private(set) var forgetting: String?

    init(candidates: [TideTranslator], keys: [String: TideKey], random: @escaping (Int) -> [UInt8]) {
        precondition(!candidates.isEmpty)
        self.candidates = candidates.enumerated().sorted { ($0.element.major, -$0.offset) > ($1.element.major, -$1.offset) }.map(\.element)
        self.keys = keys
        self.random = random
        restart(from: 0, now: 0)
    }

    /// Whether the harness has a key for one of this keyboard's major-2 translators.
    var paired: Bool { candidates.contains { $0.isPaired && keys[$0.id] != nil && !rejected.contains($0.id) } }
    /// The major-2 translators, for the input menu's pairing commands.
    var pairable: [TideTranslator] { candidates.filter(\.isPaired) }
    var isPairing: Bool { pairing != nil }

    /// What `harness.tide` publishes for this keyboard (§9).
    var published: [String: Any] {
        ["translator": translator.id, "state": phase.rawValue, "version": version ?? "\(translator.major).\(translator.minor)",
         "features": features.sorted(), "take": take.sorted(), "paired": paired, "conflict": conflict ?? NSNull()]
    }

    /// The keys tide reads now (for `harness.keys.available`).
    var availableKeys: Set<String> {
        phase == .held && features.contains("keys") ? Set(translator.usage.keys) : []
    }

    // MARK: Choosing the translator

    private func usable(_ t: TideTranslator) -> Bool { !t.isPaired || (keys[t.id] != nil && !rejected.contains(t.id)) }

    /// Starts again with the first usable translator from `from` on. False if there is none.
    @discardableResult
    private func restart(from: Int, now: TimeInterval) -> Bool {
        endSession()
        unanswered = 0
        lastSentAt = -.infinity
        // A pending forget tries its own translator first (§3).
        let forgetIndex = from == 0 ? forgetting.flatMap { f in candidates.firstIndex { $0.id == f && usable($0) } } : nil
        guard let i = forgetIndex ?? candidates.indices.first(where: { $0 >= from && usable(candidates[$0]) }) else {
            if from == 0 || !candidates.contains(where: usable) {
                phase = .unpaired   // only major-2 translators, and no key the keyboard knows
                index = candidates.firstIndex(where: \.isPaired) ?? 0
            }
            return false
        }
        index = i
        phase = .connecting
        slot = keys[translator.id]?.slot ?? 0
        triedSlots = []
        return true
    }

    /// This translator doesn't get a lease: try the next, else wait a minute and start over.
    /// When a major-2 translator is left out for want of a key, the link is unpaired: the user is
    /// told to pair, and a major-1 translator is still tried again a minute later.
    private func next(_ why: Phase, now: TimeInterval) {
        // Why a pending forget's translator was left, while another is tried (§3).
        if forgetting == translator.id { forgetLeft = why }
        if !restart(from: index + 1, now: now) {
            if phase != .unpaired { phase = candidates.contains(where: { $0.isPaired && !usable($0) }) ? .unpaired : why }
            retryAt = now + 60
        }
    }

    /// Forgets the session: the lease runs out by itself.
    private func endSession() {
        nk = nil
        authPending = false
        foreignHello = false
        kmac = nil
        kenc = nil
        ctr = 0
        sentStates = []
        lastBody = nil
        lastSent = nil
        verified = false
        lastSeq = -1
        outstanding = nil
        unanswered = 0
        take = []
        down = []
        features = []
    }

    private func lost(_ why: String, now: TimeInterval) {
        notes.append("\(translator.id): \(why)")
        endSession()
        phase = .connecting
        lastSentAt = now   // the next hello after a second
    }

    private func answered(_ kind: String, now: TimeInterval) -> Bool {
        guard let o = outstanding, o.kind == kind, now - o.at <= 1 else { return false }
        return true
    }

    // MARK: Keys and pairing (§3)

    /// The user asked to pair (or, `erase`, to erase every pairing on the keyboard). Pairing waits
    /// for a pending forget to end or be cancelled (§3); erasing may run, and its `ok` ends it.
    func startPairing(_ id: String, erase: Bool, now: TimeInterval) {
        guard let t = candidates.first(where: { $0.id == id && $0.isPaired }), erase || forgetting == nil else { return }
        endSession()
        index = candidates.firstIndex { $0.id == t.id }!
        phase = .pairing
        pairing = Pairing(erase: erase, id: id, key: erase ? [] : random(32), started: now, lastSent: -.infinity)
        outcome = (id, .waiting)
    }

    func cancelPairing(now: TimeInterval) {
        guard let p = pairing else { return }
        finish(p.id, .cancelled, now: now)
    }

    /// Forget this keyboard (§3): frees the harness's slot with `unpair`, then drops the key. Until
    /// then the forget is pending, and the key is used for nothing else. The key is dropped without
    /// freeing only where that is impossible: no `unpair` in the translator, or in the keyboard's
    /// features. A pairing that runs goes first; the forget starts when it ends.
    func forget(_ id: String, now: TimeInterval) {
        guard keys[id] != nil, forgetting != id, let t = candidates.first(where: { $0.id == id && $0.isPaired }) else { return }
        guard t.unpair != nil else {
            end(id, .impossible, note: "the translator has no unpair; the keyboard keeps the slot until Erase all pairings", now: now)
            return
        }
        guard !rejected.contains(id) else {
            end(id, .notHeld, note: "no slot on the keyboard holds bada's key; nothing to free", now: now)
            return
        }
        forgetting = id
        notes.append("\(id): freeing bada's slot on the keyboard")
        if pairing == nil { restart(from: 0, now: now) }
    }

    /// The user cancelled a pending forget: the key is used again as before.
    func cancelForget(now: TimeInterval) {
        guard forgetting != nil else { return }
        forgetting = nil
        if pairing == nil { restart(from: 0, now: now) }
    }

    /// The key went elsewhere (a forget that another keyboard of the same model ended).
    func keyGone(_ id: String, now: TimeInterval) {
        guard keys[id] != nil else { return }
        keys[id] = nil
        rejected.remove(id)
        if forgetting == id { forgetting = nil }
        if pairing == nil { restart(from: 0, now: now) }
    }

    /// Why the pending forget waits now; nil while it goes on (or there is none).
    var forgetWait: ForgetWait? {
        guard let f = forgetting else { return nil }
        if pairing != nil { return .pairing }
        switch phase {
        case .conflict: return .conflict(conflictName)
        case .blocked: return .blocked
        case .silent: return .silent
        case .unsupported: return .otherMajor
        case .error: return .answered(lastStatus)
        case .connecting, .held:
            guard translator.id != f else { return nil }
            return forgetLeft == .silent ? .silent : forgetLeft == .error ? .answered(lastStatus) : .otherMajor
        case .unpaired, .pairing: return nil
        }
    }

    /// A forget ends: the key goes, and the link starts again without it.
    private func end(_ id: String, _ how: Forgot, note: String, now: TimeInterval) {
        notes.append("\(id): \(note)")
        if forgetting == id { forgetting = nil }
        keys[id] = nil
        rejected.remove(id)
        stored.append((id, nil))
        forgot = (id, how)
        if pairing == nil { restart(from: 0, now: now) }
    }

    private func finish(_ id: String, _ result: Outcome, now: TimeInterval) {
        pairing = nil
        outcome = (id, result)
        restart(from: 0, now: now)
    }

    // MARK: The clock

    /// Runs four times a second and when something changed: at most one report to send now.
    /// `canSend`: the device has no send in flight. `running`: the running apps' bundle ids.
    func tick(now: TimeInterval, running: Set<String>, host: TideHost, canSend: Bool) -> [UInt8]? {
        if let p = pairing {
            if now - p.started > 60 {
                finish(p.id, .timeout, now: now)
                return nil
            }
            guard canSend, now - p.lastSent >= 0.5 else { return nil }
            let t = translator
            guard let r = p.erase ? t.unpairAllReport() : t.pairReport(key: p.key) else { return nil }
            pairing?.lastSent = now
            outstanding = (p.erase ? "unpair" : "pair", now)
            return r
        }
        // §7: a conflicting program runs: no hello, no renewal (the lease runs out by itself).
        if let c = candidates.lazy.flatMap(\.conflicts).first(where: { !running.isDisjoint(with: $0.bundleIDs) }) {
            if phase != .conflict || conflict != c.id {
                notes.append("\(translator.id): \(c.name) is running; link paused")
                endSession()
                phase = .conflict
                conflict = c.id
                conflictName = c.name
            }
            return nil
        }
        if phase == .conflict {
            conflict = nil
            restart(from: 0, now: now)
        }
        switch phase {
        case .unpaired:
            guard candidates.contains(where: { !$0.isPaired }), now >= retryAt else { return nil }
            restart(from: 0, now: now)
            return phase == .connecting ? tick(now: now, running: running, host: host, canSend: canSend) : nil
        case .pairing, .conflict:
            return nil
        case .blocked, .unsupported, .silent, .error:
            guard now >= retryAt else { return nil }
            if phase == .blocked { phase = .connecting; lastSentAt = -.infinity } else { restart(from: 0, now: now) }
            return tick(now: now, running: running, host: host, canSend: canSend)
        case .connecting:
            return connecting(now: now, host: host, canSend: canSend)
        case .held:
            // §5: a link that hears nothing from the keyboard takes nothing.
            if now - lastHeard > 2 {
                lost("the keyboard went quiet; letting the lease run out", now: now)
                return nil
            }
            return renew(now: now, host: host, canSend: canSend)
        }
    }

    private func connecting(now: TimeInterval, host: TideHost, canSend: Bool) -> [UInt8]? {
        let t = translator
        if t.isPaired, kmac != nil {
            // Authenticated, not yet verified: a state reply that decrypts right makes it held (§4).
            if now - lastHeard > 2 {
                lost("no state reply after auth; starting again", now: now)
                return nil
            }
            return renew(now: now, host: host, canSend: canSend)
        }
        guard canSend else { return nil }
        if let f = forgetting, t.id == f, authPending, let nk, let key = keys[f] {
            // Forget this keyboard (§3): unpair instead of auth, with the slot being tried.
            authPending = false
            guard features.contains("unpair") else {
                end(f, .impossible, note: "the keyboard can't unpair one key; it keeps the slot until Erase all pairings", now: now)
                return nil
            }
            outstanding = ("unpair-one", now)
            lastSentAt = now
            return t.unpairReport(slot: slot, tag: TideCrypto.unpairTag(key: key.key, nk: nk, nh: nh))
        }
        if t.isPaired, authPending, let nk, let key = keys[t.id] {
            authPending = false
            outstanding = ("auth", now)
            lastSentAt = now
            return t.authReport(slot: slot, tag: TideCrypto.authTag(key: key.key, nk: nk, nh: nh))
        }
        // hello, again every second until it is answered; after five tries the next translator, or a
        // minute's wait (another firmware with the same ids, §5).
        guard now - lastSentAt >= 1 else { return nil }
        if unanswered >= 5 {
            notes.append("\(t.id): no answer to hello")
            next(.silent, now: now)
            return nil
        }
        if t.isPaired {
            nh = random(16)
            nk = nil
            foreignHello = false
        }
        guard let r = t.helloReport(nh: nh) else { return nil }
        unanswered += 1
        lastSentAt = now
        outstanding = ("hello", now)
        return r
    }

    /// `state`: every third of the lease (at least once a second), and at once when it changed (§5).
    private func renew(now: TimeInterval, host: TideHost, canSend: Bool) -> [UInt8]? {
        guard canSend else { return nil }
        let t = translator
        // Nothing is taken before the keyboard proved it holds the key (§4).
        let wanted: Set<String> = features.contains("take") && (verified || !t.isPaired) ? host.take.intersection(t.take.keys) : []
        let body = t.stateBody(mode: host.mode, profile: host.profile, caps: host.caps, take: wanted)
        let due = (now - lastSentAt) * 1000 >= min(Double(leaseMs) / 3, 1000)
        guard body != lastBody || due else { return nil }
        let report: [UInt8]?
        if t.isPaired, let kmac {
            ctr &+= 1
            report = t.stateReport(body, ctr: ctr, kmac: kmac)
            sentStates = sentStates.filter { now - $0.at <= 1 } + [(ctr, body, now)]
        } else {
            report = t.stateReport(body)
            outstanding = ("state", now)
        }
        guard let report else { return nil }
        take = wanted
        lastBody = body
        lastSent = report
        lastSentAt = now
        return report
    }

    /// The send didn't go: try again at the next tick.
    func sendFailed() {
        lastSentAt = -.infinity
        if let p = pairing { pairing?.lastSent = p.started - 1 }
    }

    // MARK: Reports from the keyboard

    func receive(_ report: [UInt8], now: TimeInterval) {
        let t = translator
        switch t.read(report) {
        case .hello(let status, let major, let minor, let features, let leaseMs, let nk, let echo):
            guard answered("hello", now: now) else { return }
            // §4: a hello reply that doesn't echo this challenge is someone else's.
            if t.isPaired, status == "ok", !TideCrypto.equal(echo, Array(nh.prefix(4))) {
                foreignHello = true
                return
            }
            outstanding = nil
            unanswered = 0
            lastHeard = now
            version = "\(major).\(minor)"
            switch status {
            case "ok":
                self.features = features
                self.leaseMs = leaseMs
                if t.isPaired {
                    self.nk = nk
                    authPending = true
                } else {
                    if phase != .held { notes.append("\(t.id): lease held (\(features.sorted().joined(separator: ", ")), \(leaseMs) ms)") }
                    phase = .held
                    lastBody = nil   // the state goes now
                }
            case "blocked":
                notes.append("\(t.id): blocked (another program used the channel, or tide is off on the keyboard)")
                endSession()
                phase = .blocked
                retryAt = now + Double(t.retryMs) / 1000
            case "unsupported":
                notes.append("\(t.id): the keyboard speaks tide \(major), not \(t.major)")
                next(.unsupported, now: now)
            default:
                notes.append("\(t.id): hello answered \(status)")
                endSession()
                phase = .error
                lastStatus = status
                retryAt = now + Double(t.retryMs) / 1000
            }
        case .auth(let status, let leaseMs):
            guard answered("auth", now: now), let nk else { return }
            outstanding = nil
            lastHeard = now
            switch status {
            case "ok":
                guard let key = keys[t.id] else { return }
                (kmac, kenc) = TideCrypto.sessionKeys(key: key.key, nk: nk, nh: nh)
                ctr = 0
                self.leaseMs = leaseMs
                lastBody = nil
                lastSentAt = -.infinity
                if key.slot != slot {   // the key was in another slot
                    keys[t.id] = TideKey(slot: slot, key: key.key)
                    stored.append((t.id, keys[t.id]))
                }
                triedSlots = []
            case "auth-failed" where foreignHello:
                lost("someone else's hello replaced the challenge; starting again", now: now)
                lastSentAt = -.infinity
            case "auth-failed":
                triedSlots.insert(slot)
                let start = keys[t.id]?.slot ?? 0
                if let s = (0..<t.slots).map({ (start + $0) % t.slots }).first(where: { !triedSlots.contains($0) }) {
                    slot = s
                    lost("the key isn't in that slot; trying slot \(s)", now: now)
                    lastSentAt = -.infinity
                } else {
                    notes.append("\(t.id): no slot on the keyboard holds bada's key; pair it again")
                    rejected.insert(t.id)
                    next(.unsupported, now: now)
                }
            case "no-session":
                lost("the challenge was gone; starting again", now: now)
                lastSentAt = -.infinity
            case "blocked":
                endSession()
                phase = .blocked
                retryAt = now + Double(t.retryMs) / 1000
            default:
                endSession()
                phase = .error
                lastStatus = status
                retryAt = now + Double(t.retryMs) / 1000
            }
        case .state(let status, let enc):
            if t.isPaired {
                sentStates = sentStates.filter { now - $0.at <= 1 }
                guard !sentStates.isEmpty, let kenc else { return }
                switch status {
                case "ok":
                    // §4: the reply must decrypt to a state this harness sent; another is someone else's.
                    guard let i = sentStates.firstIndex(where: { s in
                        TideCrypto.equal(Array(TideCrypto.chacha20(key: kenc, nonce: TideCrypto.nonce("R", s.ctr), enc).prefix(4)), s.body)
                    }) else { return }
                    sentStates.removeFirst(i + 1)
                    lastHeard = now
                    if !verified {
                        verified = true
                        phase = .held
                        lastBody = nil   // now the keys to take go
                        notes.append("\(t.id): session held (\(features.sorted().joined(separator: ", ")), \(leaseMs) ms)")
                    }
                case "no-session", "auth-failed":
                    lost("the session ended (\(status)); starting again", now: now)
                    lastSentAt = -.infinity
                case "blocked":
                    endSession()
                    phase = .blocked
                    retryAt = now + Double(t.retryMs) / 1000
                default:
                    lost("state answered \(status)", now: now)
                }
            } else {
                guard answered("state", now: now) else { return }
                outstanding = nil
                lastHeard = now
                if status == "no-session" {
                    // The lease ran out (the keyboard was busy, or the Mac slept): start again.
                    lost("the lease ran out; starting again", now: now)
                    lastSentAt = -.infinity
                }
            }
        case .sealedKey(let seq, let enc):
            // §4: only while held, and only an event newer than the last one used.
            guard phase == .held, verified, let kenc, Int64(seq) > lastSeq else { return }
            let p = TideCrypto.chacha20(key: kenc, nonce: TideCrypto.nonce("E", seq), enc)
            // Events carry no tag: one that doesn't decrypt to a language key and an edge isn't the
            // keyboard's, and doesn't move the counter (a forged high seq can't hide later events).
            let event = t.key(usage: Int(p[0]), edge: Int(p[1]), mods: Int(p[2]), seq: Int(seq), flags: Int(p[7]))
            guard event != .other, p[1] <= 1 else { return }
            lastSeq = Int64(seq)
            key(event)
        case .key(let code, let down, let mods, let seq, let dropped):
            guard phase == .held else { return }
            key(.key(code: code, down: down, mods: mods, seq: seq, dropped: dropped))
        case .pair(let status, let slot):
            guard let p = pairing, !p.erase, answered("pair", now: now) else { return }
            outstanding = nil
            switch status {
            case "ok":
                keys[p.id] = TideKey(slot: slot, key: p.key)
                stored.append((p.id, keys[p.id]))
                rejected.remove(p.id)
                finish(p.id, .paired(slot: slot), now: now)
            case "presence-needed":
                break   // sent again every 500 ms until confirmed (§3)
            case "bad-value": finish(p.id, .full, now: now)
            case "blocked": finish(p.id, .blocked, now: now)
            default: finish(p.id, .failed(status), now: now)
            }
        case .unpairAll(let status):
            guard let p = pairing, p.erase, answered("unpair", now: now) else { return }
            outstanding = nil
            switch status {
            case "ok":
                for c in candidates where c.isPaired && keys[c.id] != nil {
                    keys[c.id] = nil
                    stored.append((c.id, nil))
                }
                // Every slot is free: a pending forget is done too (§3).
                if let f = forgetting {
                    forgetting = nil
                    forgot = (f, .freed)
                }
                finish(p.id, .erased, now: now)
            case "presence-needed": break
            case "blocked": finish(p.id, .blocked, now: now)
            default: finish(p.id, .failed(status), now: now)
            }
        case .unpair(let status):
            // Forget this keyboard (§3): the key goes only once the slot is free, or no slot holds it.
            guard let f = forgetting, answered("unpair-one", now: now) else { return }
            outstanding = nil
            lastHeard = now
            switch status {
            case "ok":
                end(f, .freed, note: "slot \(slot) freed on the keyboard", now: now)
            case "auth-failed" where foreignHello:
                lost("someone else's hello replaced the challenge; starting again", now: now)
                lastSentAt = -.infinity
            case "auth-failed":
                triedSlots.insert(slot)
                let start = keys[f]?.slot ?? 0
                if let s = (0..<t.slots).map({ (start + $0) % t.slots }).first(where: { !triedSlots.contains($0) }) {
                    slot = s
                    lost("the key isn't in that slot; trying slot \(s)", now: now)
                    lastSentAt = -.infinity
                } else {
                    end(f, .notHeld, note: "no slot on the keyboard holds bada's key; nothing to free", now: now)
                }
            case "no-session":
                lost("the challenge was gone; starting again", now: now)
                lastSentAt = -.infinity
            case "blocked":
                notes.append("\(t.id): unpair answered blocked; trying again later")
                endSession()
                phase = .blocked
                retryAt = now + Double(t.retryMs) / 1000
            default:
                // The keyboard couldn't do it now: the forget waits, and tries again a minute later.
                notes.append("\(t.id): unpair answered \(status); trying again in a minute")
                endSession()
                phase = .error
                lastStatus = status
                retryAt = now + 60
            }
        case .other:
            break
        }
    }

    /// A key event in the clear. A key bada doesn't take reaches macOS too, and is read there: only
    /// taken keys run here.
    private func key(_ incoming: TideTranslator.Incoming) {
        guard case .key(let code, let isDown, let mods, _, let dropped) = incoming else { return }
        if dropped { notes.append("\(translator.id): events were dropped") }
        if isDown {
            guard take.contains(code) else { return }
            down.insert(code)
            events.append(KeyEvent(code: code, down: true, mods: mods))
        } else if down.remove(code) != nil {
            events.append(KeyEvent(code: code, down: false, mods: mods))
        }
    }
}
