import Cocoa
import WebKit

/// The settings window's program, as the input method sees it.
///
/// The window is never in the input method's own process. Typed into there, bada would be its own
/// client: each call from a key's handler to the text field (marked text, inserted text) waits for
/// an answer that only the same thread could give, three seconds each, and nothing is typed. So
/// **Settings…** starts this program again as `Bada --settings --input-method <pid>`: a client like
/// any other app, which leaves when the input method does.
enum SettingsProgram {
    /// To the window's process: come to the front.
    static let show = Notification.Name(Bada.bundleID + ".settings.show")
    /// To the input method: the page asks for a permission (the notification's object names it).
    static let ask = Notification.Name(Bada.bundleID + ".settings.ask")

    private static var program: Process?

    /// The input menu's "Settings…": the window, started or brought to the front.
    static func open() {
        if program?.isRunning == true {
            DistributedNotificationCenter.default().postNotificationName(show, object: nil, userInfo: nil, deliverImmediately: true)
            return
        }
        guard let executable = Bundle.main.executableURL else { return }
        let started = Process()
        started.executableURL = executable
        started.arguments = ["--settings", "--input-method", String(ProcessInfo.processInfo.processIdentifier)]
        started.standardOutput = FileHandle.nullDevice
        started.standardError = FileHandle.nullDevice
        do {
            try started.run()
            program = started
        } catch {
            DiagnosticLog.note("the settings window didn't start: \(error.localizedDescription)")
        }
    }

    /// In the input method: what the page asks of it (the tab of the Mac's own settings).
    static func listen() {
        DistributedNotificationCenter.default().addObserver(forName: ask, object: nil, queue: .main) { note in
            switch note.object as? String {
            case "accessibility": LanguageKeyTap.start(ask: true)
            case "input-monitoring": HIDKeys.start(ask: true)
            default: break
            }
        }
    }
}

/// The settings window (the standard, §10.1): the shared settings page (settings/), in a web view.
/// It is a process of its own (SettingsProgram), and the process ends when the window closes.
///
/// The page reads and writes nothing itself: a host does. Here the host is the command line inside
/// the bundle (Contents/Helpers), `bada settings --no-open --embedded`, which serves the page on 127.0.0.1 and reads
/// and writes the settings folder (settings/README.md). It runs while the window is open.
final class SettingsWindow: NSObject, NSWindowDelegate, WKNavigationDelegate, WKUIDelegate {
    static let shared = SettingsWindow()

    private var window: NSWindow?
    private var web: WKWebView?
    private var host: Process?
    /// The page's address from the running host.
    private var address: URL?
    /// When the host or the page was last started again on its own: not more than once in a while.
    private var restarts: [Date] = []
    private var watch: DispatchSourceProcess?

    /// Runs the window as this process's whole job (`Bada --settings`), until it closes.
    /// `inputMethod`: the input method's process, which started this one; nil from a terminal.
    func run(inputMethod: pid_t?) -> Never {
        _ = NSApplication.shared
        if let inputMethod {
            // The window is the input method's: it leaves with it, so a new one never finds an old window.
            let watch = DispatchSource.makeProcessSource(identifier: inputMethod, eventMask: .exit, queue: .main)
            watch.setEventHandler { [weak self] in
                self?.stop()
                exit(0)
            }
            watch.resume()
            self.watch = watch
            if kill(inputMethod, 0) != 0 { exit(0) }
            DistributedNotificationCenter.default().addObserver(forName: SettingsProgram.show, object: nil, queue: .main) { [weak self] _ in self?.show() }
        }
        show()
        NSApp.run()
        exit(0)
    }

    private func show() {
        if window == nil { build() }
        if host?.isRunning != true { start() }
        // bada is background-only: with a window open the process is an accessory app, so the
        // window can be key (OnboardingWindow has the same).
        NSApp.setActivationPolicy(.accessory)
        NSApp.activate(ignoringOtherApps: true)
        window?.makeKeyAndOrderFront(nil)
    }

    private func build() {
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 1040, height: 760),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable], backing: .buffered, defer: false)
        window.title = "bada settings"
        window.isReleasedWhenClosed = false
        window.minSize = NSSize(width: 520, height: 420)
        window.delegate = self
        window.center()
        window.setFrameAutosaveName("BadaSettings")
        let web = WKWebView(frame: window.contentLayoutRect, configuration: WKWebViewConfiguration())
        web.navigationDelegate = self
        web.uiDelegate = self
        web.autoresizingMask = [.width, .height]
        window.contentView = web
        self.window = window
        self.web = web
    }

    /// Starts the host and loads the address it prints: the first line of its output.
    private func start() {
        // In Contents/Helpers, apart from the app's own program: a Mac's disk doesn't tell bada from Bada.
        let tool = Bundle.main.bundleURL.appendingPathComponent("Contents/Helpers/bada")
        guard FileManager.default.isExecutableFile(atPath: tool.path),
              let page = Bundle.main.resourceURL?.appendingPathComponent("settings", isDirectory: true) else {
            return say("The command line isn't in this copy of bada, so the settings page can't be shown. The settings are the files in the settings folder.")
        }
        let host = Process()
        host.executableURL = tool
        host.arguments = ["settings", "--no-open", "--embedded", "--page", page.path]
        // The same folder the input method reads, wherever a test run has put it.
        var environment = ProcessInfo.processInfo.environment
        environment["BADA_CONFIG_DIR"] = Bada.folder.path
        host.environment = environment
        let out = Pipe()
        host.standardOutput = out
        host.standardError = FileHandle.nullDevice
        var seen = Data()
        out.fileHandleForReading.readabilityHandler = { [weak self] handle in
            seen.append(handle.availableData)
            guard let end = seen.firstIndex(of: 0x0A) else { return }
            handle.readabilityHandler = nil
            let line = String(decoding: seen[..<end], as: UTF8.self).trimmingCharacters(in: .whitespaces)
            DispatchQueue.main.async {
                guard let url = URL(string: line), url.host == "127.0.0.1" else {
                    self?.say("The settings host didn't start.")
                    return
                }
                self?.address = url
                self?.web?.load(URLRequest(url: url))
            }
        }
        // The host stopped while the window is open (it was never meant to: it stops on the page's
        // goodbye, or when the page has been silent): a new one, and the page from it.
        host.terminationHandler = { [weak self] ended in
            DispatchQueue.main.async {
                guard let self, self.host === ended, self.window?.isVisible == true else { return }
                self.host = nil
                self.address = nil
                DiagnosticLog.note("the settings host stopped (\(ended.terminationStatus)) with the window open")
                guard self.mayRestart() else {
                    return self.say("The settings host stopped. Close this window and open Settings again.")
                }
                self.start()
            }
        }
        do {
            try host.run()
            self.host = host
        } catch {
            say("The settings host didn't start: \(error.localizedDescription)")
        }
    }

    /// At most three times a minute: a host or a page that stops at once again is shown as stopped.
    private func mayRestart() -> Bool {
        let now = Date()
        restarts = restarts.filter { now.timeIntervalSince($0) < 60 } + [now]
        return restarts.count <= 3
    }

    /// The page's process ended (it crashed, or macOS took it back): the page again, from the same host.
    func webViewWebContentProcessDidTerminate(_ webView: WKWebView) {
        DiagnosticLog.note("the settings page's process ended")
        guard window?.isVisible == true else { return }
        guard mayRestart() else {
            return say("The settings page stopped. Close this window and open Settings again.")
        }
        if host?.isRunning == true, let address {
            webView.load(URLRequest(url: address))
        } else {
            stop()
            start()
        }
    }

    private func say(_ text: String) {
        let safe = text.replacingOccurrences(of: "&", with: "&amp;").replacingOccurrences(of: "<", with: "&lt;")
        web?.loadHTMLString("<body style=\"font: 14px -apple-system; margin: 40px; color: #5d6b78\">\(safe)</body>", baseURL: nil)
    }

    private func stop() {
        let ended = host
        host = nil
        address = nil
        ended?.terminate()
    }

    /// The process is only this window: closing it ends both, and the host.
    func windowWillClose(_ notification: Notification) {
        stop()
        exit(0)
    }

    // MARK: What the page asks of the app

    /// The page's own address stays in the view. `bada-app:` is the page asking for what only the
    /// input method can do, which is told (SettingsProgram.listen); any other link opens in the browser.
    func webView(_ webView: WKWebView, decidePolicyFor action: WKNavigationAction, decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        guard let url = action.request.url else { return decisionHandler(.cancel) }
        if url.scheme == "bada-app" {
            let asked = url.absoluteString
            if asked.hasPrefix("bada-app:ask/") {
                DistributedNotificationCenter.default().postNotificationName(SettingsProgram.ask, object: String(asked.dropFirst("bada-app:ask/".count)),
                                                                             userInfo: nil, deliverImmediately: true)
            }
            return decisionHandler(.cancel)
        }
        if url.host == "127.0.0.1" || url.scheme == "about" { return decisionHandler(.allow) }
        if url.scheme == "https" || url.scheme == "http" { NSWorkspace.shared.open(url) }
        decisionHandler(.cancel)
    }

    /// A link that asks for a new window: the browser has it.
    func webView(_ webView: WKWebView, createWebViewWith configuration: WKWebViewConfiguration, for action: WKNavigationAction,
                 windowFeatures: WKWindowFeatures) -> WKWebView? {
        if let url = action.request.url, url.scheme == "https" || url.scheme == "http" { NSWorkspace.shared.open(url) }
        return nil
    }

    /// The page's Import: a file the user picks.
    func webView(_ webView: WKWebView, runOpenPanelWith parameters: WKOpenPanelParameters, initiatedByFrame frame: WKFrameInfo,
                 completionHandler: @escaping ([URL]?) -> Void) {
        let panel = NSOpenPanel()
        panel.allowsMultipleSelection = false
        panel.canChooseDirectories = false
        panel.begin { completionHandler($0 == .OK ? panel.urls : nil) }
    }
}
