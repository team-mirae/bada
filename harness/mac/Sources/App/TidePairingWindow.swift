import Cocoa

/// Pairing with a bada-tide keyboard (docs/bada-tide-v2.md §3), from the input menu. The window says
/// what to do on the keyboard before anything is sent, then the helper sends `pair` (every 500 ms, up
/// to 60 s) and the window shows how it went. **Erase All Pairings** works the same way.
final class TidePairingWindow: NSObject, NSWindowDelegate {
    static let shared = TidePairingWindow()

    private var window: NSWindow?
    private let heading = NSTextField(labelWithString: "")
    private let text = NSTextField(wrappingLabelWithString: "")
    private var cancel = NSButton()
    private var erase = NSButton()
    private var keyboard: Tide.Pairable?
    /// A pairing or an erase is running in the helper.
    private var running = false

    func show(_ t: Tide.Pairable) {
        if window == nil { build() }
        keyboard = t
        start(erase: false)
        // bada is background-only: while the window is open it is an accessory app (as OnboardingWindow).
        NSApp.setActivationPolicy(.accessory)
        NSApp.activate(ignoringOtherApps: true)
        window?.center()
        window?.makeKeyAndOrderFront(nil)
    }

    private func start(erase: Bool) {
        guard let t = keyboard else { return }
        running = true
        heading.stringValue = erase ? "Erase all pairings on \(t.name)" : "Pair \(t.name)"
        let how = "Hold A S D F (and nothing else) on the keyboard for 2 seconds."
            + (t.pairing.isEmpty ? "" : " (\(t.pairing))")
        text.stringValue = erase
            ? how + "\n\nThis removes every program's pairing from the keyboard, bada's too. Pair again afterwards."
            : how + "\n\nThe keys still type while you hold them. Waiting up to 60 seconds."
        cancel.title = "Cancel"
        self.erase.isHidden = true
        if erase { Tide.erase(t.id) } else { Tide.pair(t.id) }
    }

    /// The helper's word on the pairing (`{"pairing": ...}`).
    func outcome(_ id: String, _ outcome: String, slot: Int?, status: String?) {
        guard let t = keyboard, t.id == id, window?.isVisible == true else { return }
        if outcome == "waiting" { return }
        running = false
        cancel.title = "Close"
        switch outcome {
        case "paired":
            heading.stringValue = "Paired"
            text.stringValue = "\(t.name) is paired with bada (slot \(slot ?? 0)). Its language keys now come to bada directly."
        case "erased":
            heading.stringValue = "Pairings erased"
            text.stringValue = "Every pairing on \(t.name) is gone. Pair it again to use bada-tide."
            erase.title = "Pair Again"
            erase.isHidden = false
        case "timeout":
            heading.stringValue = "Not confirmed"
            text.stringValue = "The keyboard didn't see A S D F held for 2 seconds within 60 seconds. Nothing was changed. Hold only those four keys, and try again."
        case "full":
            heading.stringValue = "No free pairing slot"
            text.stringValue = "Every pairing slot on \(t.name) is used. Erase All Pairings frees them (it needs A S D F too), then pair again."
            erase.title = "Erase All Pairings…"
            erase.isHidden = false
        case "blocked":
            heading.stringValue = "The keyboard refused"
            text.stringValue = "\(t.name) refuses bada-tide right now: another program used its channel a moment ago, or it is in a mode where tide is off (ANSI mode, or typing over Bluetooth). Try again in a few seconds."
        case "gone":
            heading.stringValue = "Keyboard gone"
            text.stringValue = "\(t.name) isn't connected. Connect it over USB and try again."
        case "cancelled":
            window?.orderOut(nil)
        case "forgetting":
            heading.stringValue = "Forget is pending"
            text.stringValue = "bada is forgetting \(t.name). Cancel Forgetting in the input menu first, then pair."
        default:
            heading.stringValue = "Pairing failed"
            text.stringValue = "\(t.name) answered \(status ?? outcome). Nothing was stored."
        }
    }

    private func build() {
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 440, height: 190), styleMask: [.titled, .closable],
                              backing: .buffered, defer: false)
        window.title = "bada-tide"
        window.isReleasedWhenClosed = false
        window.delegate = self
        heading.font = .boldSystemFont(ofSize: NSFont.systemFontSize + 2)
        text.preferredMaxLayoutWidth = 400
        cancel = NSButton(title: "Cancel", target: self, action: #selector(close(_:)))
        cancel.keyEquivalent = "\u{1b}"
        erase = NSButton(title: "Erase All Pairings…", target: self, action: #selector(eraseOrPair(_:)))
        erase.isHidden = true
        let buttons = NSStackView(views: [NSView(), erase, cancel])
        buttons.orientation = .horizontal
        let stack = NSStackView(views: [heading, text, buttons])
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 12
        stack.edgeInsets = NSEdgeInsets(top: 20, left: 20, bottom: 20, right: 20)
        stack.translatesAutoresizingMaskIntoConstraints = false
        buttons.widthAnchor.constraint(equalTo: stack.widthAnchor, constant: -40).isActive = true
        window.contentView = stack
        self.window = window
    }

    @objc private func eraseOrPair(_ sender: Any?) {
        start(erase: erase.title != "Pair Again")
    }

    @objc private func close(_ sender: Any?) {
        window?.close()
    }

    func windowWillClose(_ notification: Notification) {
        if running { Tide.cancelPairing() }
        running = false
        if !TideForgetWindow.shared.isOpen { NSApp.setActivationPolicy(.prohibited) }
    }

    var isOpen: Bool { window?.isVisible == true }
}

/// Forget this keyboard (docs/bada-tide-v2.md §3), from the input menu. The helper frees bada's slot
/// on the keyboard, then drops the key; until then the forget is pending, and this window says why it
/// waits (once for each reason) and how it ended. **Keep Pairing** cancels it. The window opens on
/// the user's command; later news shows it again without taking the focus.
final class TideForgetWindow: NSObject, NSWindowDelegate {
    static let shared = TideForgetWindow()

    private var window: NSWindow?
    private let heading = NSTextField(labelWithString: "")
    private let text = NSTextField(wrappingLabelWithString: "")
    private var keep = NSButton()
    private var close = NSButton()
    private var id: String?

    /// The helper's word on a forget: `done` false while it is pending.
    func say(_ id: String, name: String, _ message: String, done: Bool) {
        if window == nil { build() }
        let first = window?.isVisible != true
        self.id = id
        heading.stringValue = done ? "Forget \(name)" : "Forgetting \(name)"
        text.stringValue = message
        keep.isHidden = done
        NSApp.setActivationPolicy(.accessory)   // bada is background-only (as TidePairingWindow)
        if first { window?.center() }
        window?.orderFrontRegardless()
    }

    private func build() {
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 440, height: 170), styleMask: [.titled, .closable],
                              backing: .buffered, defer: false)
        window.title = "bada-tide"
        window.isReleasedWhenClosed = false
        window.delegate = self
        heading.font = .boldSystemFont(ofSize: NSFont.systemFontSize + 2)
        text.preferredMaxLayoutWidth = 400
        close = NSButton(title: "Close", target: self, action: #selector(closeWindow(_:)))
        close.keyEquivalent = "\u{1b}"
        keep = NSButton(title: "Keep Pairing", target: self, action: #selector(keepPairing(_:)))
        let buttons = NSStackView(views: [NSView(), keep, close])
        buttons.orientation = .horizontal
        let stack = NSStackView(views: [heading, text, buttons])
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 12
        stack.edgeInsets = NSEdgeInsets(top: 20, left: 20, bottom: 20, right: 20)
        stack.translatesAutoresizingMaskIntoConstraints = false
        buttons.widthAnchor.constraint(equalTo: stack.widthAnchor, constant: -40).isActive = true
        window.contentView = stack
        self.window = window
    }

    /// Cancels the pending forget: the helper answers, and the window says so.
    @objc private func keepPairing(_ sender: Any?) {
        if let id { Tide.keep(id) }
    }

    /// Closing doesn't stop a pending forget: the input menu can still cancel it.
    @objc private func closeWindow(_ sender: Any?) {
        window?.close()
    }

    func windowWillClose(_ notification: Notification) {
        if TidePairingWindow.shared.isOpen { return }
        NSApp.setActivationPolicy(.prohibited)
    }

    var isOpen: Bool { window?.isVisible == true }
}
