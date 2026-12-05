import Foundation

// The harness's own rules, apart from the two replays: how it reads a description and a reply, how
// it applies one (the standard, §6.3), what a key passed on types (§6.4), the settings folder
// (§10.1), the published state (§6.7), the first run (§8.3), and the corners of the key table that
// the standard's cases leave to the harness.
//   unit <repository root> <a folder to work in>

var failures = 0
var checks = 0
func check(_ condition: @autoclosure () -> Bool, _ what: String, line: Int = #line) {
    checks += 1
    if !condition() {
        failures += 1
        print("FAIL (line \(line)): \(what)")
    }
}

guard CommandLine.arguments.count == 3 else {
    print("usage: unit <repository root> <a folder to work in>")
    exit(2)
}
let root = URL(fileURLWithPath: CommandLine.arguments[1], isDirectory: true)
let harnessID = "com.teammirae.bada.mac"

// MARK: The engine's description (§1, §3.2)

do {
    let description = try EngineDescription.linked()
    check(description.abiName == "bada-compatible" && description.abiMajor == 2, "the linked engine is bada-compatible 2")
    check(description.id == "com.teammirae.bada", "its id")
    check(description.layouts.contains { $0.id == "en-qwerty" && $0.kind == "muhenkan" }, "en-qwerty types directly")
    check(description.layouts.contains { $0.id == "ja-romaji" && $0.kind == "henkan" }, "ja-romaji composes")
    check((description.defaultSettings["henkan"] as? [String: Any])?["profiles"] as? [Any] != nil, "a new install's settings have a profile list")
    check(description.layouts.first { $0.id == "ko-2-set" }?.name(in: ["ko-KR", "en"]) == "한국어 - 두벌식", "a layout's name by language")
    check(description.layouts.first { $0.id == "ko-2-set" }?.name(in: ["fr"]) == "Korean - 2-set", "…and in English otherwise")
} catch {
    check(false, "the linked engine is refused: \(error)")
}
func refusal(_ text: String) -> EngineDescription.Refusal? {
    do { _ = try EngineDescription(text: text); return nil } catch { return error as? EngineDescription.Refusal }
}
check(refusal(#"{"abi": {"name": "bada-compatible", "major": 3, "minor": 0}}"#) == .abi(name: "bada-compatible", major: 3), "an engine with major 3 is refused")
check(refusal(#"{"abi": {"name": "bada-compatible", "major": 1, "minor": 3}}"#) == .abi(name: "bada-compatible", major: 1), "an engine with major 1 is refused")
check(refusal(#"{"abi": {"name": "other", "major": 2, "minor": 0}}"#) == .abi(name: "other", major: 2), "another standard is refused")
check(refusal("{}") == .unreadable && refusal("nonsense") == .unreadable, "a description that can't be read is refused")
check(refusal(#"{"abi": {"name": "bada-compatible", "major": 2, "minor": 7}, "novelty": 1}"#) == nil, "a later minor version is taken, with what it adds ignored")

// MARK: Data (§11)

check(EngineData() != nil, "no buffers: bada_data_new(NULL, 0)")
check(EngineData([EngineData.Buffer(name: "a-name-the-engine-doesnt-know", bytes: Data([1, 2, 3]), borrowed: true)]) != nil,
      "a buffer the engine doesn't know is ignored")

// MARK: Replies (§6.1)

let bare = Reply(text: #"{"ok": true}"#)
check(bare.ok && bare.commit == "" && !bare.replacesSelection && !bare.consumed && bare.types == nil, "a missing field is its default")
check(bare.preedit.text == "" && bare.menu.rows.isEmpty && bare.menu.selected == nil && !bare.menu.strip, "…the preedit and the menu too")
check(bare.mode == nil && bare.profile == nil && bare.staged == "" && bare.ask == nil && !bare.rtl, "…and the rest")
let full = Reply(text: #"{"ok": true, "commit": "あ", "replace": "selection", "consumed": true, "types": null, "preedit": {"text": "a😀b", "caret": 2, "segments": [{"len": 1, "kind": "fixed"}, {"len": 1, "kind": "picked"}, {"len": 1, "kind": "live"}]}, "menu": {"rows": [{"text": "x", "entry": 0, "lang": "ja", "note": "n", "layout": "ja-kana"}, {"text": "y", "entry": -1}], "selected": 1, "strip": true}, "mode": "henkan", "profile": "work", "staged": "a😀b", "ask": {"around": {"before": 20, "after": 0}}, "dir": "rtl", "later": 1}"#)
check(full.replacesSelection && full.consumed && full.mode == .henkan && full.profile == "work" && full.rtl, "a reply's fields")
check(full.menu.rows.count == 2 && full.menu.rows[0].lang == "ja" && full.menu.rows[0].note == "n" && full.menu.rows[1].entry == -1 && full.menu.selected == 1 && full.menu.strip, "its menu")
check(full.ask == .around(before: 20, after: 0), "its ask for the text around the caret")
check(Reply(text: #"{"ok": true, "ask": {"selection": "hanja"}}"#).ask == .selection("hanja"), "an ask for the selection")
// Positions are in Unicode scalar values; the app's text field counts UTF-16.
check(full.preedit.utf16Offset(scalars: 2) == 3, "a caret after an emoji, in UTF-16")
let runs = full.preedit.runs
check(runs.count == 3 && runs[0].range == NSRange(location: 0, length: 1) && runs[1].range == NSRange(location: 1, length: 2)
      && runs[2].range == NSRange(location: 3, length: 1), "segments as UTF-16 ranges")
check(runs.map(\.kind) == [.fixed, .picked, .live], "…with their kinds")
let short = Reply(text: #"{"ok": true, "preedit": {"text": "abc", "segments": [{"len": 1, "kind": "fixed"}]}}"#)
check(short.preedit.runs.count == 1 && short.preedit.runs[0].kind == .live && short.preedit.runs[0].range.length == 3, "segments that don't add up aren't trusted")
check(short.preedit.caret == 3, "a missing caret is the end")
check(Reply(text: #"{"ok": true, "preedit": {"text": "", "caret": null, "segments": []}}"#).preedit.caret == 0, "a null caret too")
let refused = Reply(text: #"{"ok": false, "error": {"code": "no-profile", "message": "m"}}"#)
check(!refused.ok && refused.error?.code == "no-profile", "an error and its code")
check(Reply(text: "not json").error?.code == "bad-json" && !Reply(text: "not json").ok, "a reply that isn't JSON changes nothing")

// MARK: Applying a reply (§6.3)

func reply(_ json: String) -> Reply { Reply(text: json) }
do {
    let field = TextFieldModel()
    field.insertAndSelect("hello ")
    field.select(6..<6)
    ReplyApplier.apply(reply(#"{"ok": true, "preedit": {"text": "한", "caret": 1}}"#), to: field, answer: nil)
    check(field.string == "hello 한" && field.markedString == "한" && field.caret == 7, "a preedit is marked at the caret")
    ReplyApplier.apply(reply(#"{"ok": true, "preedit": {"text": "한국", "caret": 1}}"#), to: field, answer: nil)
    check(field.string == "hello 한국" && field.markedString == "한국" && field.caret == 7, "the next one replaces it, with the caret where it says")
    ReplyApplier.apply(reply(#"{"ok": false, "error": {"code": "bad-row", "message": ""}}"#), to: field, answer: nil)
    check(field.string == "hello 한국" && field.markedString == "한국", "ok false changes nothing")
    ReplyApplier.apply(reply(#"{"ok": true, "commit": "한국", "preedit": {"text": "ㅇ"}}"#), to: field, answer: nil)
    check(field.settled == "hello 한국" && field.markedString == "ㅇ" && field.caret == 9, "commit, then the new preedit after it")
    ReplyApplier.apply(reply(#"{"ok": true}"#), to: field, answer: nil)
    check(field.string == "hello 한국" && !field.hasMarked && field.caret == 8, "an empty preedit deletes the marked text")
    // A commit on the selection.
    field.select(0..<5)
    ReplyApplier.apply(reply(#"{"ok": true, "commit": "ＨＥＬＬＯ", "replace": "selection"}"#), to: field, answer: nil)
    check(field.string == "ＨＥＬＬＯ 한국" && field.caret == 5, "replace selection: the commit takes the selection's place")
    // …even when text is marked: the marked text stays, no longer marked.
    ReplyApplier.apply(reply(#"{"ok": true, "preedit": {"text": "x"}}"#), to: field, answer: nil)
    ReplyApplier.apply(reply(#"{"ok": true, "commit": "Z", "replace": "selection"}"#), to: field, answer: nil)
    check(field.string == "ＨＥＬＬＯxZ 한국" && !field.hasMarked && field.caret == 7, "replace selection with text marked: the commit goes to the selection, not over the marked text")
    ReplyApplier.apply(reply(#"{"ok": true, "preedit": {"text": "y"}}"#), to: field, answer: nil)
    ReplyApplier.apply(reply(#"{"ok": true, "commit": "W"}"#), to: field, answer: nil)
    check(field.string == "ＨＥＬＬＯxZW 한국" && !field.hasMarked, "replace marked: the commit takes the marked text's place")
    field.select(0..<8)
    ReplyApplier.apply(reply(#"{"ok": true, "commit": "ＨＥＬＬＯ"}"#), to: field, answer: nil)
    // With nothing marked, a plain commit replaces the selection too.
    field.select(0..<5)
    ReplyApplier.apply(reply(#"{"ok": true, "commit": "hi"}"#), to: field, answer: nil)
    check(field.string == "hi 한국" && field.caret == 2, "with nothing marked the commit replaces the selection")
    // A panic: the engine has reset itself, so the marked text and the menu go.
    ReplyApplier.apply(reply(#"{"ok": true, "preedit": {"text": "かん"}, "menu": {"rows": [{"text": "かん", "entry": 0}, {"text": "缶", "entry": 1}], "selected": 0}}"#), to: field, answer: nil)
    check(field.markedString == "かん" && field.menu.rows.count == 2, "a preedit with a menu")
    ReplyApplier.apply(reply(#"{"ok": false, "error": {"code": "panic", "message": "boom"}}"#), to: field, answer: nil)
    check(field.string == "hi 한국" && !field.hasMarked && field.menu.rows.isEmpty, "on panic the marked text is deleted and the menu closed")
}
do {
    // An ask is answered once, with one text event, and never deeper.
    let field = TextFieldModel()
    field.insertAndSelect("abc")
    var events: [[String: Any]] = []
    ReplyApplier.apply(reply(#"{"ok": true, "consumed": true, "ask": {"selection": "full"}}"#), to: field) { event in
        events.append(event)
        // The answer's reply asks again: that one is not answered (a few times at most, so a
        // harness that did answer would fail here rather than never return).
        return reply(events.count < 4 ? #"{"ok": true, "commit": "ａｂｃ", "replace": "selection", "ask": {"selection": "again"}}"# : #"{"ok": true}"#)
    }
    check(events.count == 1 && events[0]["type"] as? String == "text" && events[0]["selection"] as? String == "abc", "the selection is sent once")
    check(field.string == "ａｂｃ", "…and the answer's reply is applied")
    // With text marked, nothing counts as selected.
    ReplyApplier.apply(reply(#"{"ok": true, "preedit": {"text": "x"}, "ask": {"selection": "hanja"}}"#), to: field) { event in
        events.append(event)
        return reply(#"{"ok": true, "preedit": {"text": "x"}}"#)
    }
    check(events.count == 2 && events[1]["selection"] as? String == "", "with something marked the selection is \"\"")
    ReplyApplier.apply(reply(#"{"ok": true}"#), to: field, answer: nil)
    // The text around the caret, no longer than asked.
    field.select(2..<2)
    ReplyApplier.apply(reply(#"{"ok": true, "ask": {"around": {"before": 1, "after": 5}}}"#), to: field) { event in
        events.append(event)
        return reply(#"{"ok": true}"#)
    }
    check(events.count == 3 && events[2]["before"] as? String == "ｂ" && events[2]["after"] as? String == "ｃ" && events[2]["selection"] == nil,
          "the text around the caret is sent, no longer than asked")
    // With text marked: around that text, not inside it.
    ReplyApplier.apply(reply(#"{"ok": true, "preedit": {"text": "한국", "caret": 1}, "ask": {"around": {"before": 2, "after": 2}}}"#), to: field) { event in
        events.append(event)
        return reply(#"{"ok": true}"#)
    }
    check(events.count == 4 && events[3]["before"] as? String == "ａｂ" && events[3]["after"] as? String == "ｃ", "with text marked, the text around it")
    events.removeLast()
    // A refused event asks nothing.
    ReplyApplier.apply(reply(#"{"ok": false, "error": {"code": "bad-event", "message": ""}, "ask": {"selection": "x"}}"#), to: field) { event in
        events.append(event)
        return reply(#"{"ok": true}"#)
    }
    check(events.count == 3, "a refused event's ask isn't answered")
}

// MARK: Keys passed on (§6.4)

check(Typing.resolve(types: nil, osTypes: "a", capsLock: false) == .app, "types null: the app gets the key as the OS has it")
check(Typing.resolve(types: "a", osTypes: "a", capsLock: false) == .app, "the OS types the same: it types")
check(Typing.resolve(types: "\\", osTypes: "_", capsLock: false) == .insert("\\"), "the OS would type something else: the harness inserts")
check(Typing.resolve(types: "ㅂ", osTypes: nil, capsLock: false) == .insert("ㅂ"), "the OS types nothing (a dead key): the harness inserts")
check(Typing.resolve(types: "a", osTypes: "a", capsLock: true) == .insert("A"), "the lock on: letters in capitals")
check(Typing.resolve(types: "a", osTypes: "A", capsLock: true) == .app, "…typed by the OS when it has the lock too")
check(Typing.resolve(types: "1", osTypes: "1", capsLock: true) == .app, "the lock leaves digits alone")
check(Typing.capitals("aß1é") == "ASS1É", "capitals of letters only")

// MARK: The key table, where the cases are silent

let profiles = [Profile(id: "main", name: "main", layouts: ["ko-2-set"]), Profile(id: "ja", name: "ja", layouts: ["ja-kana"])]
do {
    let example = JSON.object(try Data(contentsOf: root.appendingPathComponent("docs/schemas/examples/settings.json"))) ?? [:]
    let read = KeyTable.read(example["keys"], preset: .jisMac)
    check(read.flaws.isEmpty && read.table.bindings.count == 12 && read.table.cycle == ["main", "work", "ja"], "the schema's example settings file is read")
    check(read.table.pairs == [Chord.pair(of: "KanaMode", "Lang1")], "…with its pair")
    // かな through a session with that file (§9.5): the next entry wherever the menu has two rows or
    // more, and otherwise the key to its profile. The state is carried from press to press.
    var state = KeyState(mode: .muhenkan, profile: nil)
    func press(_ code: String, _ mods: Mods = []) -> Decision {
        let decision = read.table.decide(.key(code, mods), state: state, profiles: profiles)
        state.apply(decision)
        return decision
    }
    /// What the engine's reply would leave after typing.
    func typed(_ staged: String, rows: Int) { state.staged = staged; state.menuRows = rows }
    check(press("Lang1").then == .select(.henkan, "main"), "かな in muhenkan enters its profile")
    check(press("KanaMode").then == .select(.henkan, "ja"), "カタカナ goes to its own")
    typed("かんじ", rows: 3)
    check(press("Lang1").then == .action("menu.next") && state.profile == "ja", "かな with a menu in another profile is the next entry, and the profile stays")
    check(press("Lang1", .shift).then == .action("menu.prev") && state.profile == "ja", "…and ⇧かな the one before")
    typed("か", rows: 1)
    check(press("Lang1", .shift).then == .swallow && state.profile == "ja", "⇧かな with one row does nothing")
    check(press("Lang1") == Decision(then: .select(.henkan, "main"), binding: 7, ran: "profile:main", capsLock: nil), "かな with one row isn't the next entry: it goes to its profile")
    check(state.mode == .henkan && state.profile == "main" && state.previous == "ja" && state.staged == "" && state.menuRows == 0, "…which commits what was staged")
    check(press("Lang1").then == .swallow, "かな in its own profile with no menu does nothing")
    typed("한", rows: 2)
    check(press("Lang1").then == .action("menu.next") && state.profile == "main", "…and with a menu it is the next entry")
    check(press("KanaMode").then == .select(.henkan, "ja") && press("Lang1").then == .select(.henkan, "main"), "with nothing staged in another profile, かな is its profile's key")
    check(press("Lang2").then == .select(.muhenkan, "main") && press("Lang1").then == .select(.henkan, "main"), "…and from muhenkan too")
} catch {
    check(false, "the example settings file can't be read: \(error)")
}
func flawPaths(_ keys: [String: Any]) -> [String] { KeyTable.read(keys, preset: .jisMac).flaws.map { "\($0.path) \($0.code)" } }
check(flawPaths(["bindings": [["on": "shift+ctrl+Lang1", "do": ["fix"]]]]) == ["keys.bindings[0].on bad-value"], "modifiers out of order aren't a chord")
check(flawPaths(["bindings": [["on": "Lang1", "do": ["jump"]]]]) == ["keys.bindings[0].do[0] unknown-action"], "an action that doesn't exist")
check(flawPaths(["bindings": [["on": "Lang1", "do": [String]()]]]) == ["keys.bindings[0].do bad-value"], "an empty do list")
check(flawPaths(["bindings": [["on": "Lang1", "do": ["fix"], "when": "sometimes"]]]) == ["keys.bindings[0].when bad-value"], "a when that isn't one")
check(flawPaths(["bindings": [["on": "CapsLock+Lang1", "do": ["fix"]]]]) == ["keys.bindings[0].on bad-value"], "Caps Lock makes no pair")
check(flawPaths(["bindings": [["on": "Lang1+Lang1", "do": ["fix"]]]]) == ["keys.bindings[0].on bad-value"], "a key makes no pair with itself")
check(flawPaths(["caps_lock": "toggle"]) == ["keys.caps_lock bad-value"], "caps_lock has two values")
check(flawPaths(["extra": 1]) == ["keys.extra unknown-field"], "a field keys doesn't have")
check(KeyTable.read(["bindings": [Any]()], preset: .jisMac).table.bindings.isEmpty, "bindings that are there, even none, are used as they are")
check(KeyTable.read(["cycle": ["a"]], preset: .jisPC).table.bindings == KeyTable.preset(.jisPC), "without bindings the keyboard's preset, whatever else is set")
check(Chord("ctrl+alt+shift+meta+Space")?.text == "ctrl+alt+shift+meta+Space" && Chord("Lang1+KanaMode")?.text == "KanaMode+Lang1", "a chord is written as on has it")
do {
    var table = KeyTable()
    table.bindings = [KeyTable.Binding(on: .key("F13", []), actions: [.profileFirst], when: nil),
                      KeyTable.Binding(on: .key("Lang1", []), actions: [.mode(.henkan), .menuNext], when: nil),
                      KeyTable.Binding(on: .key("Lang2", []), actions: [.mode(.muhenkan)], when: nil),
                      KeyTable.Binding(on: .key("Lang1", []), actions: [.fix], when: .henkan)]
    let muhenkan = KeyState(mode: .muhenkan, profile: nil)
    // Chords on other keys need Accessibility: without it only language keys are the table's.
    check(table.decide(.key("F13", []), state: muhenkan, profiles: profiles).then == .select(.henkan, "main"), "a chord's binding, when chords are seen")
    check(table.decide(.key("F13", []), state: muhenkan, profiles: profiles, chords: false) == Decision(then: .key), "…and not when they aren't: the key is the engine's")
    check(table.decide(.key("Lang1", []), state: muhenkan, profiles: profiles, chords: false).then == .select(.henkan, "main"), "a language key's binding holds either way")
    // While another input source is selected no mode is in use.
    var away = KeyState(mode: .henkan, profile: "main", staged: "한")
    away.away = true
    check(table.decide(.key("Lang1", []), state: away, profiles: profiles) == Decision(then: .select(.henkan, "main"), binding: 1, ran: "mode:henkan", capsLock: nil),
          "away: mode:henkan applies though henkan was the last mode, and no when holds")
    away.mode = .muhenkan
    check(table.decide(.key("Lang2", []), state: away, profiles: profiles).then == .select(.muhenkan, "main"), "away: mode:muhenkan applies too")
    // The profile after a select, and the one before it.
    var state = KeyState(mode: .muhenkan, profile: "main")
    state.apply(Decision(then: .select(.henkan, "ja")))
    check(state.mode == .henkan && state.profile == "ja" && state.previous == "main", "a select makes its profile the one in use, and remembers the one before")
    state.apply(Decision(then: .select(.muhenkan, "ja")))
    check(state.mode == .muhenkan && state.profile == "ja" && state.previous == "main", "leaving henkan keeps both")
    check(table.entering(last: "ja", profiles: profiles) == "ja" && table.entering(last: "gone", profiles: profiles) == "main"
          && table.entering(last: nil, profiles: []) == nil, "the profile henkan is entered with")
}
do {
    // Pairs: a repeat of a held key is no new press, and a release that never comes is given up.
    var sequencer = KeySequencer()
    sequencer.pairs = [Chord.pair(of: "KanaMode", "Lang1")]
    check(sequencer.down("Lang1").all.isEmpty && sequencer.isWaiting, "a key of a bound pair waits")
    check(sequencer.down("Lang1", isRepeat: true).all.isEmpty, "its repeats are nothing")
    check(sequencer.down("KeyA", isRepeat: true) == KeySequencer.Down(late: [], now: .key("KeyA", [])) && sequencer.isWaiting, "another key's repeat doesn't end the wait")
    check(sequencer.expire() == [.key("Lang1", [])] && !sequencer.isWaiting, "a wait given up runs the key alone")
    check(sequencer.up("Lang1").isEmpty, "…and its late release is nothing")
    check(sequencer.down("Lang1", mods: .shift).all == [.key("Lang1", .shift)], "with a modifier it is another chord: it runs when pressed")
    check(sequencer.down("Lang1", mayWait: false).all == [.key("Lang1", [])], "a key that may not wait runs when pressed")
    sequencer.pairs = []
    check(sequencer.down("Lang1").all == [.key("Lang1", [])], "with no pair seen, nothing waits")
    // "Another key" is any key, a modifier included: it ends a wait, and breaks a pair that is forming.
    sequencer.pairs = [Chord.pair(of: "KanaMode", "Lang1")]
    _ = sequencer.down("Lang1")
    check(sequencer.down("ShiftLeft", mayWait: false).late == [.key("Lang1", [])], "a modifier ends a wait: the key runs its own binding")
    _ = sequencer.up("Lang1")
    _ = sequencer.down("Lang1")
    _ = sequencer.down("KanaMode")
    check(sequencer.down("AltRight", mayWait: false).late.isEmpty && sequencer.up("KanaMode").isEmpty && sequencer.up("Lang1").isEmpty,
          "a modifier while both are down: no pair, and nothing for either key")
}
do {
    // A key waits only for a pair binding that holds when it is pressed.
    let read = KeyTable.read(["bindings": [["on": "Lang1+Lang2", "do": ["none"], "when": "henkan"], ["on": "Convert+KanaMode", "do": ["fix"]]]], preset: .jisMac)
    check(read.table.pairs(holding: KeyState(mode: .muhenkan, profile: nil)) == [Chord.pair(of: "Convert", "KanaMode")], "in muhenkan a pair bound for henkan isn't waited for")
    check(read.table.pairs(holding: KeyState(mode: .henkan, profile: "main")).count == 2, "in henkan it is")
}

// MARK: The settings folder (§10.1)

// A settings folder of the test's own: the user's is never read or written.
let temporary = URL(fileURLWithPath: CommandLine.arguments[2], isDirectory: true).standardizedFileURL
try? FileManager.default.removeItem(at: temporary)
try FileManager.default.createDirectory(at: temporary.appendingPathComponent("layouts"), withIntermediateDirectories: true)
func put(_ file: String, _ text: String) {
    try! AtomicFile.write(Data(text.utf8), to: temporary.appendingPathComponent(file))
}
func remove(_ file: String) { try? FileManager.default.removeItem(at: temporary.appendingPathComponent(file)) }

let description = try EngineDescription.linked()
let session = EngineSession(data: EngineData(), harness: harnessID, version: "0.1.0", features: ["segments", "pick", "around"])!
let store = SettingsStore(folder: temporary, session: session, defaults: description.defaultSettings, harnessID: harnessID, autoPreset: .jisMac)
/// The engine's own view of its settings, to see what really is in effect.
func inEffect() -> [String: Any] { session.send(["type": "settings"]).json["settings"] as? [String: Any] ?? [:] }
func layoutInEffect() -> String? { (inEffect()["muhenkan"] as? [String: Any])?["layout"] as? String }

store.reload()
check(store.profiles.isEmpty && store.muhenkanLayout == nil && store.problems.isEmpty, "an empty folder is a new install: no layout, no profile")
check(store.table.bindings == KeyTable.preset(.jisMac), "…with the keyboard's preset")
check(store.layouts.count == description.layouts.count && store.layouts.allSatisfy { $0.stock && !$0.modified }, "…and the stock layouts")
check(!store.reload(), "reading it again changes nothing")

let example = try String(contentsOf: root.appendingPathComponent("docs/schemas/examples/settings.json"), encoding: .utf8)
put("settings.json", example)
check(store.reload(), "a settings file is taken")
check(store.profiles.map(\.id) == ["main", "work", "ja", "sym"] && store.profiles[0].name == "한국어" && store.muhenkanLayout == "en-qwerty", "its profiles and its muhenkan layout")
check(store.table.bindings.count == 12 && store.table.cycle == ["main", "work", "ja"] && store.problems.isEmpty, "its key table, and no problem")
check(layoutInEffect() == "en-qwerty", "the engine has its part")

// A file that can't be used changes nothing, and the problems are kept.
put("settings.json", "{ this isn't JSON")
check(store.reload(), "a broken file is noticed")
check(store.problems.map(\.code) == ["bad-json"] && store.problems[0].file == "settings.json" && store.problems[0].isError, "…as a problem")
check(store.profiles.count == 4 && store.table.bindings.count == 12 && layoutInEffect() == "en-qwerty", "…and nothing changed")
put("settings.json", #"{"format": "bada-settings/1", "settings": {}}"#)
store.reload()
check(store.problems.map(\.code) == ["bad-format"] && store.profiles.count == 4, "another format changes nothing")
// A flaw in the key table refuses the whole file: the engine's part isn't taken either.
put("settings.json", #"{"format": "bada-settings/2", "engine": {"muhenkan": {"layout": "en-dvorak"}}, "keys": {"bindings": [{"on": "Lang1", "do": ["jump"]}]}}"#)
store.reload()
check(store.problems.map { "\($0.path) \($0.code)" } == ["keys.bindings[0].do[0] unknown-action"], "a flaw in keys is a problem with its path")
check(store.muhenkanLayout == "en-qwerty" && layoutInEffect() == "en-qwerty" && store.table.bindings.count == 12, "…and the file changes nothing, the engine's part included")
// And the other way round: an error in the engine's part keeps the old key table.
put("settings.json", #"{"format": "bada-settings/2", "engine": {"muhenkan": {"layout": "en-qwerty"}, "henkan": {"profiles": [{"id": "x", "name": "x", "layouts": ["xx-nope"]}]}}, "keys": {"bindings": []}}"#)
store.reload()
check(store.problems.map { "\($0.path) \($0.code)" } == ["engine.henkan.profiles[0].layouts[0] unknown-layout"], "the engine's problem, with a path into the file")
check(store.profiles.count == 4 && store.table.bindings.count == 12, "…and nothing changed")
put("settings.json", #"{"format": "bada-settings/2", "engine": {"muhenkan": {"layout": "ko-2-set"}}}"#)
store.reload()
check(store.problems.map { "\($0.path) \($0.code)" } == ["engine.muhenkan.layout not-muhenkan"] && store.muhenkanLayout == "en-qwerty", "a layout that composes can't be the muhenkan layout")
put("settings.json", #"{"format": "bada-settings/2", "extra": {}}"#)
store.reload()
check(store.problems.map { "\($0.path) \($0.code)" } == ["extra unknown-field"], "a part the file doesn't have")

// The harness's own part: the keyboard whose preset the table gets, and the log.
put("settings.json", #"{"format": "bada-settings/2", "engine": {"muhenkan": {"layout": "en-colemak"}, "henkan": {"profiles": [{"id": "ja", "name": "日本語", "layouts": ["ja-romaji"]}]}}, "harness": {"com.teammirae.bada.mac": {"keyboard": "jis-pc", "log": true, "shiny": 1}, "com.teammirae.bada.windows": {"anything": true}}}"#)
check(store.reload(), "a good file again")
check(store.table.bindings == KeyTable.preset(.jisPC) && store.harness.log && store.harness.keyboard == .jisPC, "the harness's own part names the keyboard")
check(store.problems.map { "\($0.path) \($0.code) \($0.level)" } == ["harness.com.teammirae.bada.mac.shiny unknown-field warning"], "a setting it doesn't know is a warning, and the file is taken")
check(store.profiles.map(\.id) == ["ja"] && store.muhenkanLayout == "en-colemak" && layoutInEffect() == "en-colemak", "…with the rest of it")
put("settings.json", #"{"format": "bada-settings/2", "harness": {"com.teammirae.bada.mac": {"keyboard": "ansi"}}}"#)
store.reload()
check(store.problems.map { "\($0.path) \($0.code) \($0.level)" } == ["harness.com.teammirae.bada.mac.keyboard bad-value error"] && store.profiles.map(\.id) == ["ja"], "a wrong value there refuses the file")
// With no engine part, the engine's defaults; with no keys, the preset of the keyboard macOS reports.
put("settings.json", #"{"format": "bada-settings/2"}"#)
store.reload()
check(store.problems.isEmpty && store.profiles.isEmpty && store.muhenkanLayout == nil && store.table.bindings == KeyTable.preset(.jisMac), "a file with only its format is a new install")
store.autoPreset = .noLanguageKeys
check(store.reload() && store.table.bindings == KeyTable.preset(.noLanguageKeys), "another keyboard, another preset")
store.autoPreset = .jisMac
store.reload()

// layouts/*.json: the user's layouts, and changed copies of stock ones.
let stock = JSON.object(try Data(contentsOf: root.appendingPathComponent("engine/layouts/ko-2-set.json")))!
var mine = stock
mine["id"] = "ko-mine"
mine["name"] = ["en": "Korean - mine"]
put("layouts/mine.json", JSON.text(mine)!)
check(store.reload(), "a layout file is taken")
check(store.layouts.contains { $0.id == "ko-mine" && !$0.stock }, "…as a custom layout")
check(!store.problems.contains(where: \.isError), "…with no error (\(store.problems.map { "\($0.file) \($0.path) \($0.code)" }))")
put("settings.json", #"{"format": "bada-settings/2", "engine": {"muhenkan": {"layout": "en-qwerty"}, "henkan": {"profiles": [{"id": "mine", "name": "내 것", "layouts": ["ko-mine"]}]}}}"#)
store.reload()
check(store.profiles.map(\.id) == ["mine"] && !store.problems.contains(where: \.isError), "a profile can use it")
do {
    let engine = Engine(session)!
    _ = engine.select(.henkan, profile: "mine")
    check(engine.key("KeyR").preedit.text == "ㄱ", "…and it types")
}
put("layouts/stock.json", JSON.text(stock)!)
store.reload()
check(store.layouts.contains { $0.id == "ko-2-set" && $0.stock && $0.modified }, "a file with a stock id replaces the stock layout, marked modified")
check(store.problems.contains { $0.file == "layouts/stock.json" && $0.code == "stock-modified" && $0.level == "warning" }, "…with the warning")
remove("layouts/stock.json")
store.reload()
check(store.layouts.contains { $0.id == "ko-2-set" && $0.stock && !$0.modified }, "removing the file brings the stock layout back")
check(!store.problems.contains { $0.file == "layouts/stock.json" }, "…and its problems go with it")
put("layouts/bad.json", #"{"format": "bada-layout/3", "id": "ko-bad", "name": {"en": "bad"}, "lang": "ko", "kind": "henkan", "read": "direct"}"#)
store.reload()
check(store.problems.contains { $0.file == "layouts/bad.json" && $0.isError } && !store.layouts.contains { $0.id == "ko-bad" }, "a layout with an error isn't loaded")
put("layouts/bad.json", "[1, 2")
store.reload()
check(store.problems.contains { $0.file == "layouts/bad.json" && $0.code == "bad-json" }, "a layout file that isn't JSON is a problem")
remove("layouts/bad.json")
// A layout that goes while a profile still uses it: the settings are read again, and say so.
remove("layouts/mine.json")
store.reload()
check(!store.layouts.contains { $0.id == "ko-mine" }, "a layout file that is gone takes its layout with it")
check(store.problems.contains { $0.file == "settings.json" && $0.code == "unknown-layout" }, "…and the settings that named it have a problem (\(store.problems.map { "\($0.file) \($0.path) \($0.code)" }))")

// dictionary.json
put("dictionary.json", #"{"format": "bada-dictionary", "version": 1, "positive": [{"word": "데이터센터", "count": 40}], "negative": [{"word": "감소합니다"}]}"#)
store.reload()
check(store.dictionary == ["positive": 1, "negative": 1], "a dictionary is loaded (\(store.dictionary))")
put("dictionary.json", #"{"format": "something-else", "version": 1}"#)
store.reload()
check(store.problems.contains { $0.file == "dictionary.json" && $0.isError } && store.dictionary == ["positive": 1, "negative": 1], "a dictionary of another format changes nothing")
remove("dictionary.json")
store.reload()
check(store.dictionary == ["positive": 0, "negative": 0] && !store.problems.contains { $0.file == "dictionary.json" }, "no file: no user dictionary")

// learned.json (§8.4): given to the session, written from a reply that learned, never sent back.
/// What the session has learned, by profile: `{layout: top}`.
func learnedInEffect() -> [String: [String: Double]] {
    let profiles = (session.send(["type": "learned"]).json["learned"] as? [String: Any])?["profiles"] as? [String: Any] ?? [:]
    return profiles.mapValues { profile in
        ((profile as? [String: Any])?["layouts"] as? [String: Any] ?? [:]).mapValues { ($0 as? [String: Any])?["top"] as? Double ?? -1 }
    }
}
func learnedFile(top: Int) -> String {
    #"{"format": "bada-learned/1", "profiles": {"work": {"choices": 4, "layouts": {"ko-2-set": {"top": \#(top), "passed": 1, "below": 0, "chosen": 0}}}}}"#
}
check(learnedInEffect().isEmpty, "no learned.json: nothing learned")
put("learned.json", learnedFile(top: 4))
store.reload()
check(learnedInEffect() == ["work": ["ko-2-set": 4]] && !store.problems.contains { $0.file == "learned.json" }, "learned.json is given to the session (\(learnedInEffect()))")
put("learned.json", #"{"format": "bada-learned/9", "profiles": {}}"#)
store.reload()
check(store.problems.contains { $0.file == "learned.json" && $0.isError } && learnedInEffect() == ["work": ["ko-2-set": 4]], "a learned.json of another format changes nothing (\(store.problems.map { "\($0.file) \($0.code)" }))")
put("learned.json", "{nope")
store.reload()
check(store.problems.contains { $0.file == "learned.json" && $0.code == "bad-json" }, "a learned.json that isn't JSON is a problem")
put("learned.json", learnedFile(top: 4))
store.reload()
check(!store.problems.contains { $0.file == "learned.json" }, "…and a good one again clears it")

// A reply that learned: its counts are written, atomically, and the watcher's news of the write isn't sent back.
let learnedReply = Reply(text: #"{"ok": true, "commit": "가", "learned": "# + learnedFile(top: 6) + "}")
check(!store.take(learned: Reply(text: #"{"ok": true, "commit": "가"}"#)), "a reply that learned nothing leaves nothing to write")
check(store.take(learned: learnedReply) && store.unwrittenLearned != nil, "a reply that learned is kept to be written")
try store.writeLearned()
let written = JSON.object(FileManager.default.contents(atPath: store.learnedURL.path) ?? Data()) ?? [:]
check(written["format"] as? String == "bada-learned/1" && store.unwrittenLearned == nil, "…and written to learned.json")
check(!((try? FileManager.default.contentsOfDirectory(atPath: temporary.path)) ?? []).contains { $0.hasSuffix(".tmp") }, "…with no temporary file left")
// The session moves on; the file it wrote comes back through the watcher, and is not given again.
_ = session.send(["type": "learned", "value": JSON.object(Data(learnedFile(top: 7).utf8))!])
store.reload()
check(learnedInEffect() == ["work": ["ko-2-set": 7]], "the file this process wrote isn't sent back to the session (\(learnedInEffect()))")
// Writing the same counts again writes nothing.
let before = (try? FileManager.default.attributesOfItem(atPath: store.learnedURL.path))?[.modificationDate] as? Date
Thread.sleep(forTimeInterval: 0.02)
store.take(learned: learnedReply)
try store.writeLearned()
check(before != nil && before == (try? FileManager.default.attributesOfItem(atPath: store.learnedURL.path))?[.modificationDate] as? Date, "the same counts are not written twice")
// Another program's file wins over counts not yet written.
store.take(learned: Reply(text: #"{"ok": true, "learned": "# + learnedFile(top: 8) + "}"))
put("learned.json", learnedFile(top: 9))
store.reload()
check(learnedInEffect() == ["work": ["ko-2-set": 9]] && store.unwrittenLearned == nil, "another program's learned.json is taken, and drops what wasn't written")
// Deleting it forgets.
remove("learned.json")
store.reload()
check(learnedInEffect().isEmpty && !store.problems.contains { $0.file == "learned.json" }, "learned.json deleted: the session forgets")
put("learned.json", learnedFile(top: 3))
store.reload()
store.take(learned: learnedReply)
store.forgetLearned()
check(!FileManager.default.fileExists(atPath: store.learnedURL.path) && learnedInEffect().isEmpty && store.unwrittenLearned == nil, "forgetting deletes the file and what wasn't written")

// No settings file again: a new install.
remove("settings.json")
check(store.reload() && store.profiles.isEmpty && store.muhenkanLayout == nil && store.problems.isEmpty, "the settings file gone: a new install again")

// MARK: The first run (§8.3)

do {
    let data = try Onboarding.settings(muhenkan: "en-qwerty", henkan: "ja-romaji", name: "Japanese - Romaji", harnessID: harnessID, existing: nil)
    let file = JSON.object(data) ?? [:]
    check(file["format"] as? String == "bada-settings/2" && file["keys"] as? [String: Any] != nil
          && (file["harness"] as? [String: Any])?[harnessID] != nil, "the easy mode writes a whole settings file")
    try AtomicFile.write(data, to: temporary.appendingPathComponent("settings.json"))
    store.reload()
    check(store.muhenkanLayout == "en-qwerty" && store.profiles == [Profile(id: "main", name: "Japanese - Romaji", layouts: ["ja-romaji"])]
          && store.problems.isEmpty, "…that gives the muhenkan layout and one profile with one layout")
    // The key that opened the onboarding works from then on.
    let decision = store.table.decide(.key("Lang1", []), state: KeyState(mode: .muhenkan, profile: nil), profiles: store.profiles)
    check(decision.then == .select(.henkan, "main"), "かな then enters henkan")
    check(KeyTable.preset(.jisMac) == store.table.bindings, "…on the keyboard's preset")
    // On a file that is there already: everything else is kept, and the new profile gets a free id.
    let again = try Onboarding.settings(muhenkan: "en-dvorak", henkan: "ko-2-set", name: "한국어", harnessID: harnessID, existing: data)
    let second = JSON.object(again) ?? [:]
    let list = ((second["engine"] as? [String: Any])?["henkan"] as? [String: Any])?["profiles"] as? [[String: Any]] ?? []
    check(list.map { $0["id"] as? String } == ["main", "main-2"] && ((second["engine"] as? [String: Any])?["muhenkan"] as? [String: Any])?["layout"] as? String == "en-dvorak",
          "a second run adds a profile and keeps the first")
    var unreadable = false
    do { _ = try Onboarding.settings(muhenkan: "en-qwerty", henkan: "ja-romaji", name: "x", harnessID: harnessID, existing: Data("{ broken".utf8)) } catch { unreadable = true }
    check(unreadable, "a settings file that can't be read is left alone")
} catch {
    check(false, "the onboarding failed: \(error)")
}

// MARK: The published state (§6.7)

do {
    let typed = Reply(text: #"{"ok": true, "preedit": {"text": "한국어", "caret": 3, "segments": [{"len": 3, "kind": "live"}]}, "menu": {"rows": [{"text": "한국어", "entry": 0}, {"text": "韓國語", "entry": 1, "lang": "ko"}], "selected": 0, "strip": false}, "mode": "henkan", "profile": "work", "staged": "한국어"}"#)
    let keys = PublishedState.keys(accessibility: false, inputMonitoring: false)
    var harness = HarnessState(id: harnessID, version: "0.1.0", app: "com.apple.TextEdit", active: true,
                               available: keys.available, chords: keys.chords, missing: keys.missing,
                               problems: [Problem(file: "settings.json", path: "keys.cycle", code: "bad-value", message: "m", level: "error")])
    let state = PublishedState.build(mode: .henkan, profile: "work", reply: typed, harness: harness)
    check(state["format"] as? String == "bada-compatible-state/2" && state["mode"] as? String == "henkan" && state["profile"] as? String == "work", "the state's format, mode and profile")
    check(state["staged"] as? String == "한국어" && (state["preedit"] as? [String: Any])?["text"] as? String == "한국어"
          && (state["preedit"] as? [String: Any])?["caret"] as? Int == 3, "what is typed")
    let rows = (state["menu"] as? [String: Any])?["rows"] as? [[String: Any]] ?? []
    check(rows.count == 2 && rows[1]["lang"] as? String == "ko" && rows[0]["lang"] == nil && (state["menu"] as? [String: Any])?["selected"] as? Int == 0, "the menu's rows")
    let own = state["harness"] as? [String: Any] ?? [:]
    check(own["id"] as? String == harnessID && own["app"] as? String == "com.apple.TextEdit" && own["secure"] as? Bool == false && own["active"] as? Bool == true, "the harness's own fields")
    let published = own["keys"] as? [String: Any] ?? [:]
    check(published["available"] as? [String] == ["Lang1", "Lang2", "Backquote"] && published["chords"] as? Bool == false
          && published["missing"] as? [String] == ["Accessibility", "Input Monitoring"], "what it can detect with no permission")
    check((own["problems"] as? [[String: Any]])?.first?["path"] as? String == "keys.cycle", "the problems of the files it last read")
    check((own["caps_lock"] as? [String: Any])?["setting"] as? String == "respect" && (own["caps_lock"] as? [String: Any])?["rule"] as? String == "allcaps", "Caps Lock's settings")
    let all = PublishedState.keys(accessibility: true, inputMonitoring: true)
    check(all.available == ["Lang1", "Lang2", "Backquote", "NonConvert", "Convert", "KanaMode", "CapsLock"] && all.chords && all.missing.isEmpty, "…and with both")
    check(PublishedState.keys(accessibility: false, inputMonitoring: true).available == ["Lang1", "Lang2", "Backquote", "NonConvert", "Convert", "KanaMode"],
          "Caps Lock needs both permissions")
    // Nothing typed is published in a password field.
    harness.secure = true
    let secret = PublishedState.build(mode: .henkan, profile: "work", reply: typed, harness: harness)
    check(secret["staged"] as? String == "" && (secret["preedit"] as? [String: Any])?["text"] as? String == ""
          && ((secret["menu"] as? [String: Any])?["rows"] as? [Any])?.isEmpty == true, "in a password field nothing typed is published")
    check((secret["harness"] as? [String: Any])?["secure"] as? Bool == true && secret["mode"] as? String == "henkan", "…but the mode is, and that it is secure")
    check(!(JSON.text(secret) ?? "한국어").contains("한국어") && !(JSON.text(secret) ?? "韓").contains("韓"), "…nowhere in it")
    check(JSON.text(state) == JSON.text(PublishedState.build(mode: .henkan, profile: "work", reply: typed, harness: { var h = harness; h.secure = false; return h }())),
          "the same state is the same JSON, so it is published only when it changed")
    let before = PublishedState.build(mode: .muhenkan, profile: nil, reply: nil, harness: harness)
    check(before["profile"] is NSNull && before["staged"] as? String == "" && JSON.text(before) != nil, "a state before any reply")
}

// MARK: Watching the folder (§10.1)

do {
    var reloads = 0
    let watcher = FolderWatcher(temporary, ignoring: FolderWatcher.isNotSettings) { reloads += 1 }
    check(watcher != nil, "the folder is watched")
    func wait(_ seconds: Double, until done: () -> Bool = { false }) {
        let end = Date().addingTimeInterval(seconds)
        while Date() < end && !done() { RunLoop.main.run(mode: .default, before: Date().addingTimeInterval(0.05)) }
    }
    // Changes from just before the watcher started may still arrive: let them, and count from here.
    wait(1.0)
    reloads = 0
    // What bada writes itself, the undo history and files on their way to a rename aren't settings.
    put("state.json", "{}")
    try? FileManager.default.createDirectory(at: temporary.appendingPathComponent("history"), withIntermediateDirectories: true)
    put("history/1.json", "{}")
    wait(1.0)
    check(reloads == 0, "the state bada writes itself, and the history, don't reload (\(reloads))")
    put("settings.json", #"{"format": "bada-settings/2"}"#)
    wait(5) { reloads > 0 }
    check(reloads == 1, "a change to settings.json reloads, once (\(reloads))")
    put("layouts/new.json", "{}")
    wait(5) { reloads > 1 }
    check(reloads == 2, "a change in layouts reloads (\(reloads))")
    watcher?.stop()
    check(FolderWatcher.isNotSettings("/x/bada/state.json") && FolderWatcher.isNotSettings("/x/bada/history/3.json")
          && FolderWatcher.isNotSettings("/x/bada/.settings.json.12.tmp") && !FolderWatcher.isNotSettings("/x/bada/settings.json")
          && !FolderWatcher.isNotSettings("/x/bada/layouts/mine.json") && !FolderWatcher.isNotSettings("/x/bada/dictionary.json"), "which files are settings")
}

// MARK: bada-tide (docs/bada-tide-v2.md): translators, templates, the deny list, the crypto, the link

func hex(_ s: String) -> [UInt8] {
    let c = Array(s.replacingOccurrences(of: " ", with: ""))
    return stride(from: 0, to: c.count, by: 2).map { UInt8(String(c[$0...$0 + 1]), radix: 16)! }
}
let tideRoot = URL(fileURLWithPath: #filePath).deletingLastPathComponent().appendingPathComponent("../../../..").standardized
func tideFile(_ path: String) -> Data { try! Data(contentsOf: tideRoot.appendingPathComponent(path)) }
func tideEdit(_ data: Data, _ edit: (inout [String: Any]) -> Void) -> Data {
    var o = try! JSONSerialization.jsonObject(with: data) as! [String: Any]
    edit(&o)
    return try! JSONSerialization.data(withJSONObject: o)
}
func tidePad(_ b: [UInt8]) -> [UInt8] { b + [UInt8](repeating: 0, count: 64 - b.count) }

// Major 1 (bada-tide v1), as before.
do {
    let v1 = tideFile("tide/ikarosu-v1.json")
    let t = try! TideTranslator(json: v1)
    check(t.id == "ikarosu-v1" && t.major == 1 && t.match.reportSize == 64 && t.conflicts.first?.bundleIDs == ["jp.co.pfu.hhkb-keymap-tool"], "tide v1: the translator reads")
    let hello = t.helloReport()!
    check(hello.count == 64 && Array(hello[0..<7]) == [0xAA, 0xAA, 0xF1, 0x01, 0x02, 1, 0] && hello[7...].allSatisfy { $0 == 0 }, "tide v1: hello is the template, padded")
    let state = t.stateReport(t.stateBody(mode: .henkan, profile: 1, caps: true, take: ["KanaMode", "Lang1"]))!
    check(Array(state[0..<9]) == [0xAA, 0xAA, 0xF1, 0x02, 0x04, 1, 1, 1, 0x28], "tide v1: state carries mode, profile, caps and the take mask")
    check(t.stateBody(mode: .muhenkan, profile: nil, caps: false, take: [])[1] == 255, "tide v1: no profile is profile_none")
    var reply = tidePad([0x55, 0x55, 0xF1, 0, 0x01, 0x06, 1, 0, 0x11, 0xB8, 0x0B])
    check(t.read(reply) == .hello(status: "ok", major: 1, minor: 0, features: ["keys", "take"], leaseMs: 3000, nk: [], echo: []), "tide v1: hello reply: status, features, lease")
    reply[3] = 4
    if case .hello(let status, _, _, _, _, _, _) = t.read(reply) { check(status == "blocked", "tide v1: hello reply status 4 is blocked") } else { check(false, "tide v1: hello reply status 4 is blocked") }
    check(t.read(tidePad([0x55, 0x55, 0xF1, 2, 0x02, 0x06])) == .state(status: "no-session", enc: []), "tide v1: no-lease reads as no-session")
    var ev = tidePad([0x55, 0x55, 0xF1, 0, 0x10, 0x09, 0x88, 1, 0x22, 7, 1, 0, 0, 0, 1])
    check(t.read(ev) == .key(code: "KanaMode", down: true, mods: [.shift], seq: 7, dropped: true), "tide v1: a key event: code, edge, both shifts as shift, seq, dropped")
    ev[6] = 0x04
    check(t.read(ev) == .other, "tide v1: an event for a key that is no language key is ignored")
    check(t.read([UInt8](repeating: 0, count: 64)) == .other, "tide v1: an unrelated report is ignored")
    let denied = tideEdit(v1) { o in var s = o["state"] as! [String: Any]; s["send"] = "AA AA E0 {mode}"; o["state"] = s }
    check({ do { _ = try TideTranslator(json: denied); return false } catch TideTranslator.Problem.denied("state") { return true } catch { return false } }(),
          "tide: a state template that begins like the PFU update request is denied")
    let via = tideEdit(v1) { o in var m = o["match"] as! [String: Any]; m["report_size"] = 32; o["match"] = m
                                   var h = o["hello"] as! [String: Any]; h["send"] = "0B {major}"; o["hello"] = h }
    check({ do { _ = try TideTranslator(json: via); return false } catch TideTranslator.Problem.denied("hello") { return true } catch { return false } }(),
          "tide: a 32-byte hello starting 0B (VIA bootloader jump) is denied")
    check((try? TideTranslator(json: tideEdit(v1) { $0["version"] = ["major": 3, "minor": 0] })) == nil, "tide: an unknown tide major is not read")
    check((try? TideTranslator(json: tideEdit(v1) { $0["version"] = ["major": 2, "minor": 0] })) == nil, "tide: major 2 without security, pair and auth is not read")
    check(TideTemplate("AA {x:le24}") == nil && TideTemplate("AAA") == nil && TideTemplate("{x:0}") == nil && TideTemplate("{x:be16} 01")?.encode(["x": 0x1234], size: 4) == [0x12, 0x34, 1, 0],
          "tide: templates: unknown widths and bad bytes refused, big-endian fields")
    check(TideTemplate("01 {k:3} {n}")?.encode(["n": 9], bytes: ["k": [7, 8, 9]], size: 6) == [1, 7, 8, 9, 9, 0]
          && TideTemplate("01 {k:3} {n}")?.encode(["n": 9], bytes: ["k": [7, 8]], size: 6) == nil
          && TideTemplate("01 {k:3} {n}")?.decode([1, 7, 8, 9, 5, 0]) == TideTemplate.Fields(ints: ["n": 5], bytes: ["k": [7, 8, 9]]),
          "tide: byte fields: encoded as they are, of their length only, decoded")
}

// Major 2: the translators read, and every one in tide/ does.
let tideV2Data = tideFile("tide/ikarosu.json")
let tideV2 = try! TideTranslator(json: tideV2Data)
let tideV1 = try! TideTranslator(json: tideFile("tide/ikarosu-v1.json"))
do {
    check(tideV2.major == 2 && tideV2.isPaired && tideV2.slots == 4 && tideV2.pair != nil && tideV2.auth != nil && tideV2.status["auth-failed"] == 6,
          "tide v2: ikarosu's translator reads")
    check((try? TideTranslator(json: tideFile("docs/schemas/examples/tide-translator.json")))?.major == 2, "tide v2: the schema's example reads")
    let files = ((try? FileManager.default.contentsOfDirectory(at: tideRoot.appendingPathComponent("tide"), includingPropertiesForKeys: nil)) ?? []).filter { $0.pathExtension == "json" }
    check(files.count >= 3 && files.allSatisfy { (try? TideTranslator(json: Data(contentsOf: $0))) != nil }, "tide: every translator in tide/ reads (\(files.count))")
    check((try? TideTranslator(json: tideEdit(tideV2Data) { o in var h = o["hello"] as! [String: Any]; h["send"] = "AA AA F1 01 12 {major} {minor} {nh:8}"; o["hello"] = h })) == nil,
          "tide v2: a challenge of the wrong length is refused")
    check((try? TideTranslator(json: tideEdit(tideV2Data) { o in var s = o["security"] as! [String: Any]; s["scheme"] = "none"; o["security"] = s })) == nil,
          "tide v2: an unknown security scheme is refused")
    check({ do { _ = try TideTranslator(json: tideEdit(tideV2Data) { o in var p = o["pair"] as! [String: Any]; p["send"] = "AA AA E0 {key:32}"; o["pair"] = p }); return false }
            catch TideTranslator.Problem.denied("pair") { return true } catch { return false } }(), "tide v2: the deny list covers pair too")
    check((try? TideTranslator(json: tideEdit(tideFile("tide/ikarosu-v1.json")) { $0["auth"] = ["send": "AA AA F1 02 11 {slot} {tag:16}", "reply": "55 55 F1 {status} 02 {len}"] })) == nil,
          "tide v1: a major-1 translator with auth is refused")
    // Error replies are shorter: {len} is read and ignored.
    check(tideV2.read(tidePad([0x55, 0x55, 0xF1, 4, 0x01, 0x05, 2, 0, 0x31, 0xB8, 0x0B])) == .hello(status: "blocked", major: 2, minor: 0, features: ["keys", "take", "paired"], leaseMs: 3000, nk: [UInt8](repeating: 0, count: 16), echo: [0, 0, 0, 0]),
          "tide v2: a short hello reply (blocked) still reads")
    check(tideV2.read(tidePad([0x55, 0x55, 0xF1, 5, 0x20, 0x00])) == .pair(status: "presence-needed", slot: 0), "tide v2: pair reply presence-needed")
}

// The crypto: the published vectors, and values from ikarosu's tools/tide.py (checked on the keyboard).
do {
    check(TideCrypto.sha256(Array("abc".utf8)) == hex("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")
          && TideCrypto.sha256([]) == hex("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"), "tide crypto: SHA-256 (FIPS 180)")
    check(TideCrypto.hmac([UInt8](repeating: 0x0b, count: 20), Array("Hi There".utf8)) == hex("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7")
          && TideCrypto.hmac(Array("Jefe".utf8), Array("what do ya want ".utf8), Array("for nothing?".utf8)) == hex("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"),
          "tide crypto: HMAC-SHA-256 (RFC 4231, cases 1 and 2; parts joined)")
    check(TideCrypto.chacha20(key: [UInt8](repeating: 0, count: 32), nonce: [UInt8](repeating: 0, count: 12), [UInt8](repeating: 0, count: 64))
          == hex("76b8e0ada0f13d90405d6ae55386bd28bdd219b8a08ded1aa836efcc8b770dc7da41597c5157488d7724e03fb8d84a376a43b8f41518a11cc387b669b2ee6586"),
          "tide crypto: ChaCha20 block counter 0 (RFC 8439 A.1 #1)")
    // RFC 8439 §2.4.2 starts at block counter 1: one block of zeros in front stands for it.
    let sunscreen = Array("Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.".utf8)
    let ct = TideCrypto.chacha20(key: Array(0...31), nonce: hex("000000000000004a00000000"), [UInt8](repeating: 0, count: 64) + sunscreen)
    check(Array(ct[64...]) == hex("""
        6e2e359a2568f98041ba0728dd0d6981e97e7aec1d4360c20a27afccfd9fae0bf91b65c5524733ab8f593dabcd62b3571639d624e65152ab8f530c359f0861d8\
        07ca0dbf500d6a6156a38e088a22b65e52bc514d16ccf806818ce91ab77937365af90bbf74a35be6b40b8eedf2785e42874d
        """), "tide crypto: ChaCha20 over several blocks (RFC 8439 §2.4.2)")
    check(TideCrypto.equal([1, 2, 3], [1, 2, 3]) && !TideCrypto.equal([1, 2, 3], [1, 2, 4]) && !TideCrypto.equal([1], [1, 2]), "tide crypto: equal")
    let k: [UInt8] = Array(0x40...0x5F), nk = [UInt8](repeating: 0x11, count: 16), nh: [UInt8] = Array(0xA0...0xAF)
    check(TideCrypto.authTag(key: k, nk: nk, nh: nh) == hex("358817f5174bb302c9d21814b3ce4f69"), "tide crypto: the auth tag, as tide.py makes it")
    let (kmac, kenc) = TideCrypto.sessionKeys(key: k, nk: nk, nh: nh)
    check(kmac == hex("b1a339c74d4da7ab772b5b33a7df51fc0a2b0af0892889383963a7c07a7f1044") && kenc == hex("31ae85bba4ebd35deec727d86ee5129fd9b47ef122350e9b5ded6bf0dc64d80b"),
          "tide crypto: the session keys, as tide.py makes them")
    check(TideCrypto.stateTag(kmac: kmac, ctr: 7, body: [1, 2, 1, 0x28]) == hex("0f1302106a944aa9ac5c10c3"), "tide crypto: the state tag, as tide.py makes it")
    check(TideCrypto.chacha20(key: kenc, nonce: TideCrypto.nonce("E", 3), hex("5dc647694cbffbcf")) == [0x88, 1, 0x22, 0x10, 0x27, 0, 0, 0],
          "tide crypto: a key event decrypts, as tide.py encrypts it")
    let report = tideV2.stateReport([1, 2, 1, 0x28], ctr: 7, kmac: kmac)!
    check(Array(report[0..<25]) == [0xAA, 0xAA, 0xF1, 0x03, 0x14, 7, 0, 0, 0, 1, 2, 1, 0x28] + hex("0f1302106a944aa9ac5c10c3"), "tide v2: the state report: counter, state, tag")
}

/// A keyboard on tide major 2 (or 1), as ikarosu's ikarosu_tide.c answers.
final class TideKeyboard {
    var slots: [[UInt8]?] = [nil, nil, nil, nil]
    var presence = false
    var blocked = false
    var major = 2
    /// v2.1's unpair one (features bit 6); false: a v2.0 keyboard.
    var unpairOne = true
    /// unpair one answers this status (ikarosu answers 1, unsupported, when it can't write the slot).
    var unpairFails: UInt8?
    private var nonces: UInt8 = 0
    private var nk: [UInt8] = []
    private var nh: [UInt8]?
    private var kmac, kenc: [UInt8]?
    private var ctr: UInt32 = 0
    private var seq: UInt32 = 0
    private(set) var take = 0
    private(set) var held = false
    var sent: [[UInt8]] = []

    private func reply(_ sub: UInt8, _ status: UInt8, _ data: [UInt8] = []) -> [UInt8] {
        tidePad([0x55, 0x55, 0xF1, status, sub, UInt8(data.count)] + data)
    }

    func handle(_ r: [UInt8]) -> [UInt8]? {
        sent.append(r)
        guard r.count >= 5, r[0] == 0xAA, r[1] == 0xAA, r[2] == 0xF1 else { return nil }
        let sub = r[3], len = Int(r[4]), p = Array(r[5..<(5 + len)])
        if major == 1 {
            // A v1 keyboard (ikarosu 667d968c): its replies' length byte is 6.
            func v1(_ sub: UInt8, _ status: UInt8) -> [UInt8] { tidePad([0x55, 0x55, 0xF1, status, sub, 6, 1, 0, 0x11, 0xB8, 0x0B]) }
            if sub == 0x01 && len == 2 { return v1(1, p[0] == 1 ? (blocked ? 4 : 0) : 1) }
            if sub == 0x02 && len == 4 { take = Int(p[3]); return v1(2, 0) }
            return v1(sub, 1)
        }
        switch (sub, len) {
        case (0x20, 32):
            guard presence else { return reply(0x20, 5) }
            if let i = slots.firstIndex(where: { $0 == p }) { return reply(0x20, 0, [UInt8(i)]) }
            guard let i = slots.firstIndex(where: { $0 == nil }) else { return reply(0x20, 3) }
            slots[i] = p
            return reply(0x20, 0, [UInt8(i)])
        case (0x21, 0):
            guard presence else { return reply(0x21, 5) }
            slots = [nil, nil, nil, nil]
            held = false
            return reply(0x21, 0)
        case (0x01, 18):
            let version: [UInt8] = unpairOne ? [2, 1, 0x71, 0xB8, 0x0B] : [2, 0, 0x31, 0xB8, 0x0B]
            if p[0] != 2 { return reply(1, 1, version) }
            if blocked { return reply(1, 4, version) }
            nonces &+= 1
            nk = [UInt8](repeating: nonces, count: 16)
            nh = Array(p[2..<18])
            return reply(1, 0, version + nk + Array(nh!.prefix(4)))
        case (0x02, 17):
            if blocked { return reply(2, 4) }
            guard let n = nh else { return reply(2, 2) }
            nh = nil   // one try per challenge
            let s = Int(p[0])
            if s < 4, let k = slots[s], TideCrypto.equal(TideCrypto.authTag(key: k, nk: nk, nh: n), Array(p[1..<17])) {
                (kmac, kenc) = TideCrypto.sessionKeys(key: k, nk: nk, nh: n)
                ctr = 0
                seq = 0
                held = true
                return reply(2, 0, [0xB8, 0x0B])
            }
            return reply(2, 6)
        case (0x22, 17) where unpairOne:
            if blocked { return reply(0x22, 4) }
            guard let n = nh else { return reply(0x22, 2) }
            nh = nil
            let s = Int(p[0])
            if s < 4, let k = slots[s], TideCrypto.equal(TideCrypto.unpairTag(key: k, nk: nk, nh: n), Array(p[1..<17])) {
                if let status = unpairFails { return reply(0x22, status) }
                slots[s] = nil
                held = false
                return reply(0x22, 0)
            }
            return reply(0x22, 6)
        case (0x03, 20):
            guard held, let kmac, let kenc else { return reply(3, 2) }
            let c = UInt32(p[0]) | UInt32(p[1]) << 8 | UInt32(p[2]) << 16 | UInt32(p[3]) << 24
            guard TideCrypto.equal(TideCrypto.stateTag(kmac: kmac, ctr: c, body: Array(p[4..<8])), Array(p[8..<20])), c > ctr else { return reply(3, 6) }
            ctr = c
            take = Int(p[7])
            return reply(3, 0, TideCrypto.chacha20(key: kenc, nonce: TideCrypto.nonce("R", c), Array(p[4..<8]) + [0xB8, 0x0B]))
        default:
            return reply(sub, 1)
        }
    }

    /// A key event, as the keyboard sends it while a lease holds.
    func event(_ usage: UInt8, down: Bool, mods: UInt8 = 0) -> [UInt8] {
        if major == 1 { return tidePad([0x55, 0x55, 0xF1, 0, 0x10, 0x09, usage, down ? 1 : 0, mods, UInt8(seq & 0xFF), 0, 0, 0, 0, 0]) }
        let plain: [UInt8] = [usage, down ? 1 : 0, mods, 0x10, 0x27, 0, 0, 0]
        let r = tidePad([0x55, 0x55, 0xF1, 0, 0x10, 0x0C] + TideCrypto.le32(seq) + TideCrypto.chacha20(key: kenc!, nonce: TideCrypto.nonce("E", seq), plain))
        seq += 1
        return r
    }
}

/// Runs the link against the keyboard from `t` for `seconds`, as the helper does: a tick every 50 ms,
/// and each reply handled at once (with the report it makes sent at once).
var tideRandom: UInt8 = 0
func tideRandomBytes(_ n: Int) -> [UInt8] { tideRandom &+= 1; return [UInt8](repeating: tideRandom, count: n) }
func tideRun(_ link: TideLink, _ kb: TideKeyboard, from t: inout TimeInterval, for seconds: TimeInterval,
             host: TideHost = TideHost(mode: .henkan, profile: nil, caps: false, take: ["KanaMode", "Lang1"]), running: Set<String> = [], answer: Bool = true) {
    let end = t + seconds
    while t < end {
        var report = link.tick(now: t, running: running, host: host, canSend: true)
        while let r = report {
            guard let reply = kb.handle(r), answer else { break }
            link.receive(reply, now: t)
            report = link.tick(now: t, running: running, host: host, canSend: true)
        }
        t += 0.05
    }
}

do {
    // A paired session: hello, auth, state, verified, then the keys bada takes.
    let k: [UInt8] = Array(0x40...0x5F)
    let kb = TideKeyboard()
    kb.slots[1] = k
    let link = TideLink(candidates: [tideV1, tideV2], keys: ["ikarosu": TideKey(slot: 1, key: k)], random: tideRandomBytes)
    check(link.translator.id == "ikarosu", "tide link: the major-2 translator goes first")
    var t: TimeInterval = 0
    tideRun(link, kb, from: &t, for: 0.2)
    check(link.phase == .held && kb.held && link.published["version"] as? String == "2.1" && link.published["paired"] as? Bool == true, "tide link: a paired session is held")
    check(kb.take == 0x28 && link.take == ["KanaMode", "Lang1"], "tide link: the keys to take go once the session is verified")
    link.receive(kb.event(0x88, down: true, mods: 0x02), now: t)
    link.receive(kb.event(0x88, down: false), now: t)
    link.receive(kb.event(0x8A, down: true), now: t)   // Convert: not taken, macOS has it
    check(link.events == [.init(code: "KanaMode", down: true, mods: [.shift]), .init(code: "KanaMode", down: false, mods: [])], "tide link: encrypted key events decrypt; only taken keys run")
    link.events = []
    let replay = kb.event(0x90, down: true)
    link.receive(replay, now: t)
    link.receive(replay, now: t)
    check(link.events.count == 1, "tide link: a replayed key event is ignored")
    link.receive(tidePad([0x55, 0x55, 0xF1, 0, 0x10, 0x0C, 0xFF, 0xFF, 0xFF, 0x7F, 1, 2, 3, 4, 5, 6, 7, 8]), now: t)
    link.receive(kb.event(0x90, down: false), now: t)
    check(link.events.count == 2, "tide link: a forged event with a high seq is dropped, and the next real one still runs")
    link.events = []
    tideRun(link, kb, from: &t, for: 5)
    check(link.phase == .held && kb.held, "tide link: the lease is renewed (\(link.phase))")
    // Another program's state reply (the right shape, not decrypting to bada's state) changes nothing.
    var foreign = tidePad([0x55, 0x55, 0xF1, 0, 0x03, 0x06, 1, 2, 3, 4, 5, 6])
    link.receive(foreign, now: t)
    foreign[3] = 6
    link.receive(foreign, now: t + 5)   // no state of bada's waiting: not bada's
    check(link.phase == .held, "tide link: another program's state replies are ignored")
    // The keyboard goes quiet: after two seconds bada stops renewing, and takes nothing.
    tideRun(link, kb, from: &t, for: 2.5, answer: false)
    check(link.phase == .connecting && link.take.isEmpty, "tide link: a keyboard that goes quiet gets no renewal (\(link.phase))")
    tideRun(link, kb, from: &t, for: 1.5)
    check(link.phase == .held, "tide link: and the session starts again when it answers")
    // A conflicting program pauses the link.
    tideRun(link, kb, from: &t, for: 0.2, running: ["jp.co.pfu.hhkb-keymap-tool"])
    check(link.phase == .conflict && link.published["conflict"] as? String == "pfu-hhkb-keymap-tool" && link.take.isEmpty, "tide link: a conflict pauses it")
    tideRun(link, kb, from: &t, for: 1.2)
    check(link.phase == .held, "tide link: and it comes back when the program quits")
}

do {
    // §4: a hello reply for someone else's challenge is ignored; their hello replaced bada's
    // challenge, so bada's auth fails, and bada starts again rather than trying another slot.
    let k: [UInt8] = Array(0x40...0x5F)
    let kb = TideKeyboard()
    kb.slots[0] = k
    let link = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 0, key: k)], random: tideRandomBytes)
    let host = TideHost()
    let hello = link.tick(now: 0, running: [], host: host, canSend: true)!
    let mine = kb.handle(hello)!
    var other = tideV2.helloReport(nh: [UInt8](repeating: 0xEE, count: 16))!
    let theirs = kb.handle(other)!   // another program's hello, after bada's
    link.receive(theirs, now: 0.01)
    check(link.tick(now: 0.01, running: [], host: host, canSend: true) == nil, "tide link: a hello reply with another echo is ignored")
    link.receive(mine, now: 0.02)
    let auth = link.tick(now: 0.02, running: [], host: host, canSend: true)!
    check(auth[3] == 0x02, "tide link: its own hello reply leads to auth")
    link.receive(kb.handle(auth)!, now: 0.03)
    check(link.phase == .connecting, "tide link: auth fails after a replaced challenge, and bada starts again")
    other = link.tick(now: 0.03, running: [], host: host, canSend: true)!
    check(other[3] == 0x01, "tide link: with a new hello at once")
    var t = 0.03
    link.receive(kb.handle(other)!, now: t)
    tideRun(link, kb, from: &t, for: 0.2)
    check(link.phase == .held && kb.sent.filter { $0[3] == 0x02 }.allSatisfy { $0[5] == 0 }, "tide link: and holds the session, never trying another slot")
}

do {
    // A key the keyboard doesn't have: every slot is tried, then the link is unpaired (major 2 only)
    // or falls back to major 1 (both translators on).
    let kb = TideKeyboard()
    kb.slots[2] = [UInt8](repeating: 9, count: 32)
    let link = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 1, key: [UInt8](repeating: 1, count: 32))], random: tideRandomBytes)
    var t: TimeInterval = 0
    tideRun(link, kb, from: &t, for: 1)
    let tried = kb.sent.filter { $0[3] == 0x02 }.map { Int($0[5]) }
    check(link.phase == .unpaired && tried == [1, 2, 3, 0] && link.published["paired"] as? Bool == false, "tide link: a key no slot holds: every slot tried once, then unpaired (\(tried))")
    let sent = kb.sent.count
    tideRun(link, kb, from: &t, for: 70)
    check(kb.sent.count == sent, "tide link: an unpaired link sends nothing")
    // Pairing: presence needed, then the chord, then a session.
    link.startPairing("ikarosu", erase: false, now: t)
    tideRun(link, kb, from: &t, for: 2)
    check(link.phase == .pairing && link.outcome?.outcome == .waiting && kb.sent.suffix(3).allSatisfy { $0[3] == 0x20 }, "tide link: pairing waits for the chord, resending")
    let resends = kb.sent.filter { $0[3] == 0x20 }.count
    check((3...5).contains(resends), "tide link: pair is sent every 500 ms (\(resends) in 2 s)")
    kb.presence = true
    link.stored = []
    tideRun(link, kb, from: &t, for: 0.5)
    check(link.outcome?.outcome == .paired(slot: 0) && link.stored.first?.key?.slot == 0 && link.phase == .held && kb.held,
          "tide link: paired in a free slot, stored, and the session held")
    // The same keyboard with every slot used.
    let full = TideKeyboard()
    full.presence = true
    full.slots = [[1], [2], [3], [4]].map { $0 + [UInt8](repeating: 0, count: 31) }
    let l2 = TideLink(candidates: [tideV2], keys: [:], random: tideRandomBytes)
    check(l2.phase == .unpaired, "tide link: no key: unpaired, nothing sent")
    l2.startPairing("ikarosu", erase: false, now: 0)
    t = 0
    tideRun(l2, full, from: &t, for: 0.2)
    check(l2.outcome?.outcome == .full && l2.phase == .unpaired, "tide link: every slot used: full")
    l2.startPairing("ikarosu", erase: true, now: t)
    tideRun(l2, full, from: &t, for: 0.2)
    check(l2.outcome?.outcome == .erased && full.slots.allSatisfy { $0 == nil }, "tide link: erase all pairings")
    let slow = TideKeyboard()
    let l3 = TideLink(candidates: [tideV2], keys: [:], random: tideRandomBytes)
    l3.startPairing("ikarosu", erase: false, now: 0)
    t = 0
    tideRun(l3, slow, from: &t, for: 61)
    check(l3.outcome?.outcome == .timeout && l3.phase == .unpaired, "tide link: no chord within 60 s: timeout")
}

do {
    // Forget this keyboard (§3): unpair frees the slot, so pairing again takes the same one.
    let k: [UInt8] = Array(0x60...0x7F), other = [UInt8](repeating: 9, count: 32)
    let kb = TideKeyboard()
    kb.slots[0] = other
    kb.slots[1] = k
    let link = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 1, key: k)], random: tideRandomBytes)
    var t: TimeInterval = 0
    tideRun(link, kb, from: &t, for: 0.5)
    check(link.phase == .held, "tide forget: held before")
    link.stored = []
    link.forget("ikarosu", now: t)
    check(link.paired && link.forgetting == "ikarosu", "tide forget: the key stays until the keyboard answers")
    tideRun(link, kb, from: &t, for: 0.5)
    check(kb.slots[1] == nil && kb.slots[0] == other && !link.paired && link.phase == .unpaired
          && link.stored.count == 1 && link.stored[0].key == nil && link.forgot! == ("ikarosu", .freed) && link.forgetting == nil,
          "tide forget: unpair freed slot 1 only, the key is dropped (\(link.notes.suffix(1)))")
    link.forgot = nil
    kb.presence = true
    link.startPairing("ikarosu", erase: false, now: t)
    tideRun(link, kb, from: &t, for: 0.5)
    check(link.outcome?.outcome == .paired(slot: 1), "tide forget: pairing again reuses slot 1")
    // A v2.0 keyboard has no unpair one: freeing is impossible, so the key is dropped, the slot kept.
    let old = TideKeyboard()
    old.unpairOne = false
    old.slots[2] = k
    let l2 = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 2, key: k)], random: tideRandomBytes)
    t = 0
    tideRun(l2, old, from: &t, for: 0.5)
    l2.forget("ikarosu", now: t)
    tideRun(l2, old, from: &t, for: 0.5)
    check(!l2.paired && old.slots[2] == k && !old.sent.contains { $0[3] == 0x22 } && l2.forgot! == ("ikarosu", .impossible),
          "tide forget: v2.0 keyboard: impossible, key dropped, slot kept, no unpair sent")
    // A translator with no unpair: the same, at once.
    var noUnpair = tideV2
    noUnpair.unpair = nil
    let l2b = TideLink(candidates: [noUnpair], keys: ["ikarosu": TideKey(slot: 2, key: k)], random: tideRandomBytes)
    l2b.forget("ikarosu", now: 0)
    check(!l2b.paired && l2b.forgot! == ("ikarosu", .impossible) && l2b.stored.count == 1, "tide forget: no unpair in the translator: dropped at once")
}

do {
    // Forget never drops the key while freeing is still possible later (§3).
    let k: [UInt8] = Array(0x60...0x7F)
    // No answer (another program has the channel, or the keyboard is busy): pending, never dropped.
    let mute = TideKeyboard()
    mute.slots[0] = k
    let l3 = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 0, key: k)], random: tideRandomBytes)
    var t: TimeInterval = 0
    l3.forget("ikarosu", now: t)
    tideRun(l3, mute, from: &t, for: 30, answer: false)
    check(l3.paired && l3.forgetting == "ikarosu" && l3.forgot == nil && l3.stored.isEmpty && l3.forgetWait == .silent,
          "tide forget: no answer: the key is kept, the forget waits (\(String(describing: l3.forgetWait)))")
    tideRun(l3, mute, from: &t, for: 61)
    check(mute.slots[0] == nil && !l3.paired && l3.forgot! == ("ikarosu", .freed), "tide forget: and frees the slot once the keyboard answers")
    // A conflicting program: nothing is sent, the key stays; once it quits, the slot is freed.
    let busy = TideKeyboard()
    busy.slots[3] = k
    let l4 = TideLink(candidates: [tideV2, tideV1], keys: ["ikarosu": TideKey(slot: 3, key: k)], random: tideRandomBytes)
    t = 0
    tideRun(l4, busy, from: &t, for: 0.5)
    check(l4.phase == .held && busy.held, "tide forget: held before the conflict")
    let tool: Set<String> = ["jp.co.pfu.hhkb-keymap-tool"]
    tideRun(l4, busy, from: &t, for: 0.3, running: tool)
    let sent = busy.sent.count
    l4.forget("ikarosu", now: t)
    tideRun(l4, busy, from: &t, for: 120, running: tool)
    check(busy.sent.count == sent && l4.paired && l4.forgetWait == .conflict("HHKB Keymap Tool") && l4.stored.isEmpty,
          "tide forget: a conflict: nothing sent, the key kept, the reason named (\(String(describing: l4.forgetWait)))")
    tideRun(l4, busy, from: &t, for: 0.5)
    check(busy.slots[3] == nil && !l4.paired && l4.forgot! == ("ikarosu", .freed) && l4.translator.id == "ikarosu-v1",
          "tide forget: the program quit: slot freed, the link goes on with v1 (\(l4.translator.id))")
    // Cancelled while it waits: the key is used again, and the session comes back.
    let kept = TideKeyboard()
    kept.slots[0] = k
    let l5 = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 0, key: k)], random: tideRandomBytes)
    t = 0
    l5.forget("ikarosu", now: t)
    tideRun(l5, kept, from: &t, for: 1, running: tool)
    check(l5.phase == .conflict && !kept.held && l5.take.isEmpty, "tide forget: pending, nothing taken")
    l5.cancelForget(now: t)
    tideRun(l5, kept, from: &t, for: 0.5)
    check(l5.phase == .held && kept.slots[0] == k && l5.paired && l5.forgetting == nil && l5.forgot == nil && l5.forgetWait == nil,
          "tide forget: cancelled: the key kept, the session held again")
    // While it is pending, no session uses the key: nothing is taken.
    let free = TideKeyboard()
    free.slots[0] = k
    free.blocked = true
    let l6 = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 0, key: k)], random: tideRandomBytes)
    t = 0
    l6.forget("ikarosu", now: t)
    tideRun(l6, free, from: &t, for: 5)
    check(l6.forgetWait == .blocked && l6.paired && !free.held, "tide forget: blocked: it waits retry_ms, the key kept")
    // Pairing waits for the forget; erasing may run, and its ok ends the forget.
    l6.startPairing("ikarosu", erase: false, now: t)
    check(!l6.isPairing, "tide forget: no pairing while a forget is pending")
    free.blocked = false
    free.presence = true
    l6.startPairing("ikarosu", erase: true, now: t)
    check(l6.forgetWait == .pairing, "tide forget: an erase goes first")
    tideRun(l6, free, from: &t, for: 0.5)
    check(l6.outcome?.outcome == .erased && l6.forgot! == ("ikarosu", .freed) && l6.forgetting == nil && !l6.paired,
          "tide forget: erasing every pairing ends the forget")
    // The keyboard answers an error (it couldn't write the slot): pending, tried again a minute later.
    let worn = TideKeyboard()
    worn.slots[1] = k
    worn.unpairFails = 1
    let l7 = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 1, key: k)], random: tideRandomBytes)
    t = 0
    l7.forget("ikarosu", now: t)
    tideRun(l7, worn, from: &t, for: 30)
    check(l7.paired && l7.forgetWait == .answered("unsupported") && worn.sent.filter({ $0[3] == 0x22 }).count == 1,
          "tide forget: an error answer: the key kept, the status named (\(String(describing: l7.forgetWait)))")
    worn.unpairFails = nil
    tideRun(l7, worn, from: &t, for: 31)
    check(worn.slots[1] == nil && l7.forgot! == ("ikarosu", .freed), "tide forget: and frees the slot when tried again")
    // No slot holds the key (its pairings were erased elsewhere): every slot tried, then dropped.
    let wiped = TideKeyboard()
    let l8 = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 2, key: k)], random: tideRandomBytes)
    t = 0
    l8.forget("ikarosu", now: t)
    tideRun(l8, wiped, from: &t, for: 1)
    let tried = wiped.sent.filter { $0[3] == 0x22 }.map { Int($0[5]) }
    check(tried == [2, 3, 0, 1] && !l8.paired && l8.forgot! == ("ikarosu", .notHeld),
          "tide forget: no slot holds the key: each tried, then dropped with nothing to free (\(tried))")
}

do {
    // One keyboard, two majors: a v1 keyboard answers v2's hello unsupported; the link falls back to v1.
    let kb = TideKeyboard()
    kb.major = 1
    let link = TideLink(candidates: [tideV2, tideV1], keys: ["ikarosu": TideKey(slot: 0, key: [UInt8](repeating: 1, count: 32))], random: tideRandomBytes)
    var t: TimeInterval = 0
    tideRun(link, kb, from: &t, for: 0.3)
    check(link.phase == .held && link.translator.id == "ikarosu-v1" && kb.take == 0x28, "tide link: a v1 keyboard: v2 unsupported, v1 held")
    link.receive(kb.event(0x90, down: true), now: t)
    check(link.events == [.init(code: "Lang1", down: true, mods: [])], "tide link: v1 key events in the clear")
    // Without a key, v2 isn't tried at all.
    let kb2 = TideKeyboard()
    kb2.major = 1
    let l2 = TideLink(candidates: [tideV2, tideV1], keys: [:], random: tideRandomBytes)
    t = 0
    tideRun(l2, kb2, from: &t, for: 0.3)
    check(l2.phase == .held && l2.translator.id == "ikarosu-v1" && kb2.sent.allSatisfy { $0[3] != 0x01 || $0[4] == 0x02 }, "tide link: no key: straight to v1")
    // A v2 keyboard, no key yet, both translators on: v1 is refused, and the link says to pair.
    let kb6 = TideKeyboard()
    let l6 = TideLink(candidates: [tideV2, tideV1], keys: [:], random: tideRandomBytes)
    t = 0
    tideRun(l6, kb6, from: &t, for: 0.3)
    check(l6.phase == .unpaired && kb6.sent.count == 1, "tide link: a v2 keyboard with no key: v1 refused, unpaired")
    tideRun(l6, kb6, from: &t, for: 61)
    check(l6.phase == .unpaired && kb6.sent.count == 2, "tide link: v1 is tried again a minute later")
    // Only major 2 and a v1 keyboard: unsupported, tried again a minute later, never given up.
    let kb3 = TideKeyboard()
    kb3.major = 1
    let l3 = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 0, key: [UInt8](repeating: 1, count: 32))], random: tideRandomBytes)
    t = 0
    tideRun(l3, kb3, from: &t, for: 0.3)
    check(l3.phase == .unsupported, "tide link: no translator of the keyboard's major: unsupported")
    let before = kb3.sent.count
    tideRun(l3, kb3, from: &t, for: 61)
    check(kb3.sent.count > before && l3.phase == .unsupported, "tide link: unsupported is tried again later")
    // blocked: retry_ms later, then held.
    let kb4 = TideKeyboard()
    kb4.slots[0] = [UInt8](repeating: 1, count: 32)
    kb4.blocked = true
    let l4 = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 0, key: [UInt8](repeating: 1, count: 32))], random: tideRandomBytes)
    t = 0
    tideRun(l4, kb4, from: &t, for: 5)
    check(l4.phase == .blocked && kb4.sent.count == 1, "tide link: blocked waits retry_ms")
    kb4.blocked = false
    tideRun(l4, kb4, from: &t, for: 6)
    check(l4.phase == .held, "tide link: and then holds the session")
    // A keyboard that answers nothing: five hellos, then a minute's wait.
    let mute = TideLink(candidates: [tideV2], keys: ["ikarosu": TideKey(slot: 0, key: [UInt8](repeating: 1, count: 32))], random: tideRandomBytes)
    let kb5 = TideKeyboard()
    t = 0
    tideRun(mute, kb5, from: &t, for: 10, answer: false)
    check(mute.phase == .silent && kb5.sent.count == 5, "tide link: no answer: five hellos, then silent (\(kb5.sent.count))")
    // bada-tide v2 §11: a shipped translator is offered while its keyboard is connected and it isn't on.
    let shipped = try! TideTranslator(json: tideFile("tide/ikarosu-v1.json"))
    let shipped2 = try! TideTranslator(json: tideFile("tide/ikarosu.json"))
    let hhkb = TideDevice(vendorID: shipped.match.vendorID, productID: shipped.match.productID, usagePage: shipped.match.usagePage, usage: shipped.match.usage, version: 1)
    let keys = TideDevice(vendorID: shipped.match.vendorID, productID: shipped.match.productID, usagePage: 1, usage: 6, version: 1)
    let offered = { (s: [TideTranslator], on: Set<String>, c: [TideDevice]) in TideTranslator.offers(shipped: s, on: on, connected: c).map { $0.map(\.id) } }
    check(offered([shipped], [], [keys, hhkb]) == [["ikarosu-v1"]], "tide: a shipped translator is offered when its interface is connected")
    check(offered([shipped], [], [keys]).isEmpty, "tide: the keyboard's other interfaces don't match")
    check(offered([shipped], ["ikarosu-v1"], [hhkb]).isEmpty, "tide: one already on isn't offered")
    check(offered([shipped, shipped2], [], [hhkb, hhkb]) == [["ikarosu", "ikarosu-v1"]], "tide: one keyboard, both majors: one offer, the highest major first")
    check(offered([shipped, shipped2], ["ikarosu"], [hhkb]) == [["ikarosu-v1"]], "tide: with one major on, the other is still offered")
    var bounded = shipped
    bounded.match.versionMin = 2
    check(offered([bounded], [], [hhkb]).isEmpty, "tide: a version out of the match's bounds isn't offered")
    // The repository's tide/ is what the app ships: each one reads.
    let shippedFolder = tideRoot.appendingPathComponent("tide")
    let shippedFiles = ((try? FileManager.default.contentsOfDirectory(at: shippedFolder, includingPropertiesForKeys: nil)) ?? []).filter { $0.pathExtension == "json" }
    check(!shippedFiles.isEmpty && shippedFiles.allSatisfy { (try? TideTranslator(json: Data(contentsOf: $0))) != nil }, "tide: every translator in tide/ reads (\(shippedFiles.count))")
}

// MARK: harness settings: apps (issue #11)

do {
    let (settings, flaws, warnings) = HarnessSettings.read(["apps": ["com.ccpgames.eveonline": ["menu": false], "com.apple.TextEdit": ["menu": true]]], path: "harness.x")
    check(flaws.isEmpty && warnings.isEmpty, "apps: a valid list reads with no problem")
    check(!settings.showsMenu(in: "com.ccpgames.eveonline"), "apps: menu false draws no menu in that app")
    check(settings.showsMenu(in: "com.apple.TextEdit") && settings.showsMenu(in: "com.other.app") && settings.showsMenu(in: nil),
          "apps: every other app, and an unknown one, gets the menu")
    let bad = HarnessSettings.read(["apps": ["a.b": ["menu": "no"], "c.d": 3]], path: "harness.x")
    check(bad.flaws.map(\.path) == ["harness.x.apps.a.b.menu", "harness.x.apps.c.d"], "apps: a wrong value is an error, with its path")
    let unknown = HarnessSettings.read(["apps": ["a.b": ["colour": 1]]], path: "harness.x")
    check(unknown.flaws.isEmpty && unknown.warnings.map(\.path) == ["harness.x.apps.a.b.colour"], "apps: an unknown field is a warning")
    check(HarnessSettings.read(["apps": 1], path: "harness.x").flaws.first?.path == "harness.x.apps", "apps: not an object is an error")
    check(!HarnessSettings.read(nil, path: "harness.x").settings.showsMenu(in: "com.ccpgames.eveonline")
          && !HarnessSettings.read(["apps": ["a.b": ["menu": true]]], path: "harness.x").settings.showsMenu(in: "com.ccpgames.eveonline"),
          "apps: EVE Online draws no menu by default, and another app's entry keeps that")
    check(HarnessSettings.read(["apps": ["com.ccpgames.eveonline": ["menu": true]]], path: "harness.x").settings.showsMenu(in: "com.ccpgames.eveonline"),
          "apps: an entry replaces the default for its app")
}

try? FileManager.default.removeItem(at: temporary)
print("unit: \(checks) checks, \(failures) failed")
exit(failures == 0 ? 0 : 1)
