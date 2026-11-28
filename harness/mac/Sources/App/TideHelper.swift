import Cocoa
import IOKit.hid
import Security

/// bada-tide's device side (docs/bada-tide-v2.md), in the helper process `Bada --tide-helper` (Tide
/// starts it). It reads the settings folder's `tide/*.json`, matches the keyboards and holds each
/// one's link (TideLink decides; this moves the reports and runs the clock), and passes key events up.
///
/// A separate process because an input method is an NSApplication, and in one macOS delivers the
/// keyboard's HID input reports unreliably (seen: mostly not at all, App Nap held off or not), while
/// sends still go out. A plain run loop gets every report.
///
/// Lines on stdin, from the input method (JSON): `{"state": {"mode", "profile", "caps", "take"}}`,
/// `{"reload": true}`, `{"pair": id}`, `{"erase": id}`, `{"forget": id}`, `{"cancel": true}`. Lines on
/// stdout: `{"key": {"code", "down", "mods"}}`, `{"status": {"links", "available", "problems",
/// "pairable"}}` and `{"pairing": {"translator", "outcome", "slot"}}`. stdin closing (the input method
/// quit) ends the helper, and with it every lease.
enum TideHelper {
    /// One matched keyboard.
    final class Device {
        let device: IOHIDDevice
        let link: TideLink
        /// The report being sent: it must outlive the asynchronous send.
        var out: UnsafeMutablePointer<UInt8>
        let size: Int
        var inFlightSince: Date?
        init(device: IOHIDDevice, link: TideLink) {
            self.device = device
            self.link = link
            size = link.candidates.map(\.match.reportSize).max() ?? 64
            out = UnsafeMutablePointer<UInt8>.allocate(capacity: size)
        }
        deinit { out.deallocate() }
        var name: String? {
            (IOHIDDeviceGetProperty(device, kIOHIDProductKey as CFString) as? String).flatMap { $0.isEmpty ? nil : $0 }
        }
    }

    /// `--tide-probe`: print what happens.
    static var verbose = false
    fileprivate static func note(_ line: String) {
        if verbose { FileHandle.standardError.write(Data((line + "\n").utf8)) }
    }

    /// The input method's state, as it last said (`{"state": ...}`).
    static var host = TideHost()

    private static var translators: [TideTranslator] = []
    private(set) static var problems: [Problem] = []
    private static var devices: [Device] = []
    private static var managers: [IOHIDManager] = []
    private static var timer: Timer?
    private static var observing = false
    private static let start = Date()
    private static var now: TimeInterval { Date().timeIntervalSince(start) }

    static var folder: URL { Bada.folder.appendingPathComponent("tide") }

    // MARK: Translators

    /// Reads `tide/*.json` again: called at start and whenever the settings folder changes.
    static func reload() {
        var found: [TideTranslator] = []
        var problems: [Problem] = []
        let files = (try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)) ?? []
        for url in files.sorted(by: { $0.lastPathComponent < $1.lastPathComponent }) where url.pathExtension == "json" {
            let file = "tide/" + url.lastPathComponent
            guard let data = try? Data(contentsOf: url) else { continue }
            do {
                let t = try TideTranslator(json: data)
                if found.contains(where: { $0.id == t.id }) {
                    problems.append(Problem(file: file, path: "id", code: "duplicate-translator", message: "another translator has the id \(t.id)", level: "error"))
                } else {
                    found.append(t)
                }
            } catch TideTranslator.Problem.denied(let message) {
                problems.append(Problem(file: file, path: message + ".send", code: "denied",
                                        message: "the \(message) template begins like a request bada-tide never sends (§10)", level: "error"))
            } catch TideTranslator.Problem.invalid(let why) {
                problems.append(Problem(file: file, path: "", code: "bad-value", message: why, level: "error"))
            } catch {}
        }
        let changed = found.map { "\($0.id)@\($0.major)" } != translators.map { "\($0.id)@\($0.major)" }
        translators = found
        self.problems = problems
        if changed { restart() }
        reportStatus()
    }

    /// The interface a translator names, without its version bounds: one HID manager for each, so a
    /// keyboard two translators match has one link (bada-tide §5) and its reports come once.
    private struct Interface: Hashable { var vendorID, productID, usagePage, usage: Int }

    /// Drops every link and opens the devices again for the translators there are now.
    private static func restart() {
        for m in managers { IOHIDManagerClose(m, IOOptionBits(kIOHIDOptionsTypeNone)) }
        managers = []
        devices = []
        timer?.invalidate()
        timer = nil
        guard !translators.isEmpty else { return }
        let interfaces = Set(translators.map { Interface(vendorID: $0.match.vendorID, productID: $0.match.productID,
                                                         usagePage: $0.match.usagePage, usage: $0.match.usage) })
        for i in interfaces {
            let m = IOHIDManagerCreate(kCFAllocatorDefault, IOOptionBits(kIOHIDOptionsTypeNone))
            IOHIDManagerSetDeviceMatching(m, [kIOHIDVendorIDKey: i.vendorID, kIOHIDProductIDKey: i.productID,
                                              kIOHIDPrimaryUsagePageKey: i.usagePage, kIOHIDPrimaryUsageKey: i.usage] as CFDictionary)
            IOHIDManagerRegisterDeviceMatchingCallback(m, { _, _, _, device in TideHelper.matched(device) }, nil)
            IOHIDManagerRegisterDeviceRemovalCallback(m, { _, _, _, device in TideHelper.removed(device) }, nil)
            // Reports from every matched keyboard, at the manager (as HIDKeys reads its values): a
            // device-level callback got nothing in the input method's process.
            IOHIDManagerRegisterInputReportCallback(m, { _, _, sender, _, _, report, length in
                guard let sender else { return }
                let device = Unmanaged<IOHIDDevice>.fromOpaque(sender).takeUnretainedValue()
                guard let d = TideHelper.device(for: device) else { return }
                TideHelper.received(d, Array(UnsafeBufferPointer(start: report, count: length)))
            }, nil)
            IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetMain(), CFRunLoopMode.commonModes.rawValue)
            // Not seized: other programs keep the interface (bada-tide §8).
            let r = IOHIDManagerOpen(m, IOOptionBits(kIOHIDOptionsTypeNone))
            TideHelper.note(String(format: "tide: %04x:%04x: ", i.vendorID, i.productID) + (r == kIOReturnSuccess ? "watching" : "couldn't open (\(r))"))
            managers.append(m)
        }
        if !observing {
            observing = true
            let center = NSWorkspace.shared.notificationCenter
            for name in [NSWorkspace.didLaunchApplicationNotification, NSWorkspace.didTerminateApplicationNotification] {
                center.addObserver(forName: name, object: nil, queue: .main) { _ in tick() }
            }
        }
        // On the main run loop, in every mode: a menu or a drag must not stop the renewals.
        let t = Timer(timeInterval: 0.25, repeats: true) { _ in tick() }
        RunLoop.main.add(t, forMode: .common)
        timer = t
    }

    // MARK: Devices

    private static func matched(_ device: IOHIDDevice) {
        guard !devices.contains(where: { $0.device === device }) else { return }
        func int(_ key: String) -> Int? { IOHIDDeviceGetProperty(device, key as CFString) as? Int }
        let version = int(kIOHIDVersionNumberKey) ?? 0
        let candidates = translators.filter { t in
            let m = t.match
            return int(kIOHIDVendorIDKey) == m.vendorID && int(kIOHIDProductIDKey) == m.productID
                && int(kIOHIDPrimaryUsagePageKey) == m.usagePage && int(kIOHIDPrimaryUsageKey) == m.usage
                && m.versionMin.map { version >= $0 } ?? true && m.versionMax.map { version <= $0 } ?? true
        }
        guard !candidates.isEmpty else { return }
        var keys: [String: TideKey] = [:]
        for t in candidates where t.isPaired { keys[t.id] = TideKeychain.read(t.id) }
        let d = Device(device: device, link: TideLink(candidates: candidates, keys: keys, random: TideKeychain.random))
        devices.append(d)
        IOHIDDeviceScheduleWithRunLoop(device, CFRunLoopGetMain(), CFRunLoopMode.commonModes.rawValue)
        note("tide: keyboard connected (\(candidates.map(\.id).joined(separator: ", ")))")
        tick()
    }

    fileprivate static func device(for device: IOHIDDevice) -> Device? { devices.first { $0.device === device } }

    private static func removed(_ device: IOHIDDevice) {
        guard let i = devices.firstIndex(where: { $0.device === device }) else { return }
        note("tide: \(devices[i].link.translator.id): keyboard gone")
        if devices[i].link.isPairing { emit(["pairing": ["translator": devices[i].link.translator.id, "outcome": "gone"]]) }
        devices.remove(at: i)   // a keyboard that comes back is a new one (§5)
        reportStatus()
    }

    /// Sends a report without waiting: the main thread must never block on a keyboard. One send at a
    /// time per keyboard, each given 250 ms; a renewal that can't go now goes at the next tick.
    private static func send(_ d: Device, _ report: [UInt8]) {
        let n = min(report.count, d.size)
        d.inFlightSince = Date()
        report.withUnsafeBufferPointer { d.out.update(from: $0.baseAddress!, count: n) }
        let r = IOHIDDeviceSetReportWithCallback(d.device, kIOHIDReportTypeOutput, 0, d.out, n, 0.25, { ctx, result, _, _, _, _, _ in
            guard let ctx else { return }
            let d = Unmanaged<Device>.fromOpaque(ctx).takeUnretainedValue()
            d.inFlightSince = nil
            if result != kIOReturnSuccess {
                d.link.sendFailed()
                TideHelper.note("tide: \(d.link.translator.id): send failed (\(result))")
            }
        }, Unmanaged.passUnretained(d).toOpaque())
        if r != kIOReturnSuccess {
            d.inFlightSince = nil
            d.link.sendFailed()
            note("tide: \(d.link.translator.id): couldn't send (\(r))")
        }
    }

    // MARK: The clock

    private static var running: Set<String> { Set(NSWorkspace.shared.runningApplications.compactMap(\.bundleIdentifier)) }

    private static func step(_ d: Device, running: Set<String>) {
        let canSend = d.inFlightSince.map { Date().timeIntervalSince($0) >= 1 } ?? true
        if let r = d.link.tick(now: now, running: running, host: host, canSend: canSend) { send(d, r) }
        drain(d)
    }

    /// Runs four times a second, and on app launch and quit.
    static func tick() {
        let running = running
        for d in devices { step(d, running: running) }
        reportStatus()   // only when it changed
    }

    private static func received(_ d: Device, _ report: [UInt8]) {
        d.link.receive(report, now: now)
        // Answer at once (auth after hello, the first state after auth), not at the next tick.
        step(d, running: running)
        reportStatus()
    }

    /// What the link decided: notes, keys to store, key events, a pairing's outcome.
    private static func drain(_ d: Device) {
        let link = d.link
        for n in link.notes { note("tide: " + n) }
        link.notes = []
        for (id, key) in link.stored {
            if let key { TideKeychain.write(id, key) } else { TideKeychain.delete(id) }
        }
        link.stored = []
        for e in link.events { emit(["key": ["code": e.code, "down": e.down, "mods": e.mods.names]]) }
        link.events = []
        if let (id, outcome) = link.outcome {
            link.outcome = nil
            var o: [String: Any] = ["translator": id]
            switch outcome {
            case .waiting: o["outcome"] = "waiting"
            case .paired(let slot): o["outcome"] = "paired"; o["slot"] = slot
            case .erased: o["outcome"] = "erased"
            case .timeout: o["outcome"] = "timeout"
            case .full: o["outcome"] = "full"
            case .blocked: o["outcome"] = "blocked"
            case .cancelled: o["outcome"] = "cancelled"
            case .failed(let status): o["outcome"] = "failed"; o["status"] = status
            }
            note("tide: \(id): pairing: \(o["outcome"] ?? "")")
            emit(["pairing": o])
        }
    }

    // MARK: The pipe to the input method

    private static var lastStatus: String?

    private static func emit(_ object: [String: Any]) {
        guard let line = JSON.text(object) else { return }
        FileHandle.standardOutput.write(Data((line + "\n").utf8))
    }

    /// Tells the input method what the links are now, when it changed.
    private static func reportStatus() {
        let pairable: [[String: Any]] = devices.flatMap { d in
            d.link.pairable.map { t in
                // The keyboard's own USB name (HHKB-Hybrid), short enough for a menu; the translator's
                // name says much more than a menu item can hold.
                ["translator": t.id, "name": d.name ?? t.id, "pairing": t.pairing, "paired": d.link.keys[t.id] != nil] as [String: Any]
            }
        }
        let status: [String: Any] = ["links": devices.map(\.link.published),
                                     "available": Set(devices.flatMap(\.link.availableKeys)).sorted(),
                                     "problems": problems.map(\.json), "pairable": pairable]
        guard let text = JSON.text(status), text != lastStatus else { return }
        lastStatus = text
        emit(["status": status])
    }

    /// One line from the input method.
    private static func command(_ line: String) {
        guard let data = line.data(using: .utf8), let o = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else { return }
        if o["reload"] as? Bool == true { reload() }
        // Pairing and erasing: only ever on the user's action in the input method (bada-tide §3).
        for (verb, erase) in [("pair", false), ("erase", true)] {
            guard let id = o[verb] as? String else { continue }
            if let d = devices.first(where: { $0.link.pairable.contains { $0.id == id } }) {
                d.link.startPairing(id, erase: erase, now: now)
                drain(d)
                step(d, running: running)
            } else {
                emit(["pairing": ["translator": id, "outcome": "gone"]])
            }
        }
        if o["cancel"] as? Bool == true {
            for d in devices where d.link.isPairing { d.link.cancelPairing(now: now); drain(d) }
        }
        if let id = o["forget"] as? String {
            TideKeychain.delete(id)
            for d in devices { d.link.forget(id, now: now); d.link.stored = [] }
        }
        if let s = o["state"] as? [String: Any] {
            var h = TideHost()
            h.mode = Mode(rawValue: s["mode"] as? String ?? "") ?? .muhenkan
            h.profile = s["profile"] as? Int
            h.caps = s["caps"] as? Bool ?? false
            h.take = Set(s["take"] as? [String] ?? [])
            if h != host {
                host = h
                tick()   // renew at once with the new state (§5)
            }
        }
        reportStatus()
    }

    /// `Bada --tide-helper`: runs until stdin closes.
    static func run() -> Never {
        let input = FileHandle.standardInput
        var pending = Data()
        input.readabilityHandler = { handle in
            let chunk = handle.availableData
            DispatchQueue.main.async {
                if chunk.isEmpty { exit(0) }   // the input method quit: every lease runs out by itself
                pending.append(chunk)
                while let nl = pending.firstIndex(of: 10) {
                    let line = String(decoding: pending[pending.startIndex..<nl], as: UTF8.self)
                    pending.removeSubrange(pending.startIndex...nl)
                    command(line)
                }
            }
        }
        reload()
        RunLoop.main.run()
        exit(0)
    }
}

/// The pairing keys (bada-tide §3), in the login Keychain: one generic password per translator id, the
/// slot's byte then K. macOS lets the program that made an item read it, as its code signature
/// identifies it; any other program has to ask the user. A Bada signed by another identity (or ad hoc,
/// rebuilt) asks once for the key it stored before.
enum TideKeychain {
    private static let service = "com.teammirae.bada.tide"

    static func random(_ n: Int) -> [UInt8] {
        var out = [UInt8](repeating: 0, count: n)
        guard SecRandomCopyBytes(kSecRandomDefault, n, &out) == errSecSuccess else { fatalError("no secure random bytes") }
        return out
    }

    private static func query(_ id: String) -> [String: Any] {
        [kSecClass as String: kSecClassGenericPassword, kSecAttrService as String: service, kSecAttrAccount as String: id]
    }

    static func read(_ id: String) -> TideKey? {
        var q = query(id)
        q[kSecReturnData as String] = true
        q[kSecMatchLimit as String] = kSecMatchLimitOne
        var out: CFTypeRef?
        let r = SecItemCopyMatching(q as CFDictionary, &out)
        guard r == errSecSuccess, let data = out as? Data, data.count == 33 else {
            if r != errSecItemNotFound { TideHelper.note("tide: keychain: couldn't read the key of \(id) (\(r))") }
            return nil
        }
        let bytes = [UInt8](data)
        return TideKey(slot: Int(bytes[0]), key: Array(bytes[1...]))
    }

    static func write(_ id: String, _ key: TideKey) {
        let data = Data([UInt8(truncatingIfNeeded: key.slot)] + key.key)
        let r = SecItemUpdate(query(id) as CFDictionary, [kSecValueData as String: data] as CFDictionary)
        if r == errSecItemNotFound {
            var q = query(id)
            q[kSecValueData as String] = data
            q[kSecAttrLabel as String] = "bada-tide pairing key (\(id))"
            q[kSecAttrDescription as String] = "bada keyboard pairing key"
            let a = SecItemAdd(q as CFDictionary, nil)
            if a != errSecSuccess { TideHelper.note("tide: keychain: couldn't store the key of \(id) (\(a))") }
        } else if r != errSecSuccess {
            TideHelper.note("tide: keychain: couldn't store the key of \(id) (\(r))")
        }
    }

    static func delete(_ id: String) {
        let r = SecItemDelete(query(id) as CFDictionary)
        if r != errSecSuccess && r != errSecItemNotFound { TideHelper.note("tide: keychain: couldn't delete the key of \(id) (\(r))") }
    }
}
