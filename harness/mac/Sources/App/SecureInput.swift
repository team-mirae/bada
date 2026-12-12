import Carbon
import Cocoa

/// Secure input left on by another app.
///
/// An app turns secure input on for a password field, and it holds for every app until that app
/// turns it off. Some apps leave it on (Chrome, with its address bar or a password field focused
/// when it lost focus). While it is on, macOS hands no key to bada in any other app: it types the
/// keys with the mode's keyboard (Keyboards), one jamo or one kana for each key, with nothing
/// composed and no menu, or selects a plain keyboard. The key tap and the HID reader see nothing. bada can't turn it off,
/// so it says which app holds it: a notice when an app comes to the front while another holds it,
/// and the first item of the input menu.
enum SecureInput {
    /// The app that holds secure input when it isn't the app in front, nor bada: nil when secure
    /// input is off, or held by the app in use (a password field there, which is as it should be).
    static func heldElsewhere() -> NSRunningApplication? {
        guard IsSecureEventInputEnabled(), let pid = holder() else { return nil }
        if pid == ProcessInfo.processInfo.processIdentifier { return nil }
        if pid == NSWorkspace.shared.frontmostApplication?.processIdentifier { return nil }
        return NSRunningApplication(processIdentifier: pid)
    }

    /// The process that turned secure input on: the console user's entry in the I/O Registry's
    /// `IOConsoleUsers`. Not CGSessionCopyCurrentDictionary: that names the app in front instead.
    private static func holder() -> pid_t? {
        let root = IORegistryGetRootEntry(kIOMainPortDefault)
        guard root != 0 else { return nil }
        defer { IOObjectRelease(root) }
        guard let users = IORegistryEntryCreateCFProperty(root, "IOConsoleUsers" as CFString, kCFAllocatorDefault, 0)?
            .takeRetainedValue() as? [[String: Any]] else { return nil }
        let uid = getuid()
        let user = users.first { ($0["kCGSSessionUserIDKey"] as? NSNumber)?.uint32Value == uid && ($0["kCGSSessionOnConsoleKey"] as? Bool ?? false) }
            ?? users.first { ($0["kCGSSessionUserIDKey"] as? NSNumber)?.uint32Value == uid }
        guard let pid = (user?["kCGSSessionSecureInputPID"] as? NSNumber)?.int32Value, pid > 0 else { return nil }
        return pid
    }

    /// The app's name, for the notice and the menu.
    static func name(_ app: NSRunningApplication) -> String {
        app.localizedName ?? app.bundleIdentifier ?? "Another app"
    }

    /// The menu item's and the notice's words.
    static func message(_ app: NSRunningApplication) -> String {
        "\(name(app)) has secure input on: bada can't compose until it lets go."
    }

    /// Brings the app that holds secure input to the front: a click into one of its text fields, or
    /// quitting it, ends secure input.
    static func show(_ app: NSRunningApplication) {
        SecureInputNotice.shared.hide()
        app.activate()
    }

    /// The pair (holder, app in front) the notice was last shown for: once for each.
    private static var shown: (holder: pid_t, front: pid_t)?

    /// Watches for an app coming to the front while another holds secure input.
    static func watch() {
        NSWorkspace.shared.notificationCenter.addObserver(forName: NSWorkspace.didActivateApplicationNotification, object: nil, queue: .main) { _ in
            // An app that behaves turns secure input off as it loses focus, and for a moment after a
            // switch macOS names the app in front as the holder: asked again once that has settled.
            for delay in [0.5, 2.0] {
                DispatchQueue.main.asyncAfter(deadline: .now() + delay) { check() }
            }
        }
    }

    /// Shows the notice if another app holds secure input, bada is among the input sources and
    /// the notice wasn't shown for this pair yet. Not "bada is selected": macOS may select a plain
    /// keyboard while secure input is on, and select bada again once it is off. Hides it once secure input is off or held where it belongs.
    static func check() {
        guard let app = heldElsewhere(), Modes.isAdded, let front = NSWorkspace.shared.frontmostApplication else {
            SecureInputNotice.shared.hide()
            if !IsSecureEventInputEnabled() { shown = nil }
            return
        }
        if let shown, shown.holder == app.processIdentifier, shown.front == front.processIdentifier { return }
        shown = (app.processIdentifier, front.processIdentifier)
        DiagnosticLog.note("secure input: held by \(app.bundleIdentifier ?? "pid \(app.processIdentifier)")")
        SecureInputNotice.shared.show(app)
    }
}

/// The notice: a small panel at the top of the screen, gone after a while. A click brings the app
/// that holds secure input to the front.
final class SecureInputNotice {
    static let shared = SecureInputNotice()

    private let panel: NSPanel
    private let label = NSTextField(wrappingLabelWithString: "")
    private var holder: NSRunningApplication?
    private var hideAt: DispatchWorkItem?

    private static let inset: CGFloat = 14
    private static let width: CGFloat = 360
    private static let seconds = 10.0

    private init() {
        panel = NSPanel(contentRect: .zero, styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: true)
        panel.level = .popUpMenu
        panel.isOpaque = false
        panel.backgroundColor = .clear
        panel.hasShadow = true
        panel.hidesOnDeactivate = false
        panel.becomesKeyOnlyIfNeeded = true
        panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary]

        label.font = .systemFont(ofSize: NSFont.systemFontSize)
        label.textColor = .labelColor
        label.isSelectable = false

        let content = ClickView()
        content.onClick = { [weak self] in
            guard let holder = self?.holder else { return }
            SecureInput.show(holder)
        }
        content.addSubview(label)
        let glass: NSView
        if #available(macOS 26.0, *) {
            let view = NSGlassEffectView()
            view.cornerRadius = 12
            view.contentView = content
            glass = view
        } else {
            let view = NSVisualEffectView()
            view.material = .menu
            view.blendingMode = .behindWindow
            view.state = .active
            view.wantsLayer = true
            view.layer?.cornerRadius = 12
            view.layer?.masksToBounds = true
            content.frame = view.bounds
            content.autoresizingMask = [.width, .height]
            view.addSubview(content)
            glass = view
        }
        panel.contentView = glass
    }

    func show(_ app: NSRunningApplication) {
        holder = app
        label.stringValue = SecureInput.message(app) + " Click here to go to \(SecureInput.name(app)), then click into one of its text fields or quit it."
        let textWidth = Self.width - 2 * Self.inset
        label.preferredMaxLayoutWidth = textWidth
        let height = ceil(label.sizeThatFits(NSSize(width: textWidth, height: .greatestFiniteMagnitude)).height)
        label.frame = NSRect(x: Self.inset, y: Self.inset, width: textWidth, height: height)
        let size = NSSize(width: Self.width, height: height + 2 * Self.inset)
        let screen = NSScreen.screens.first { $0.frame.contains(NSEvent.mouseLocation) } ?? NSScreen.main
        guard let visible = screen?.visibleFrame else { return }
        let origin = NSPoint(x: visible.midX - size.width / 2, y: visible.maxY - size.height - 12)
        panel.setFrame(NSRect(origin: origin, size: size), display: true)
        panel.orderFrontRegardless()

        hideAt?.cancel()
        let work = DispatchWorkItem { [weak self] in self?.hide() }
        hideAt = work
        DispatchQueue.main.asyncAfter(deadline: .now() + Self.seconds, execute: work)
    }

    func hide() {
        hideAt?.cancel()
        hideAt = nil
        panel.orderOut(nil)
    }

    private final class ClickView: NSView {
        var onClick: (() -> Void)?
        override func mouseDown(with event: NSEvent) { onClick?() }
        override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
        /// The label takes no click of its own: the whole notice is one button.
        override func hitTest(_ point: NSPoint) -> NSView? { frame.contains(point) ? self : nil }
    }
}
