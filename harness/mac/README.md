# harness/mac

bada's macOS input method: `Bada.app`, bundle `com.teammirae.inputmethod.Bada`. It is a harness of
[bada-compatible v2](../../docs/bada-compatible-v2.md): it gets keys from macOS, asks its key table
(§9), feeds the engine what the table doesn't take, puts the text in the app and draws the menu.
The engine (`../../engine`, `libbada.a`) is linked in.

It is built with the Command Line Tools: a Makefile and `swiftc`, no Xcode.

## Build and test

```sh
make            # build/Bada.app, universal (arm64 + x86_64)
make test       # the three test programs below
make check      # the built app's own check, on an empty settings folder
```

`make` builds the engine for both architectures into `build/cargo` (so nothing outside this folder
is written), then the app. It signs with the first "Apple Development" identity of the keychain, or
ad hoc when there is none; `make SIGN_IDENTITY=-` signs ad hoc. The code-signing identifier must be
the bundle id, or macOS refuses the input method's connection (the standard, §12): the Makefile
checks it.

`make test` installs nothing and reads none of your settings:

| Test | Checks |
|---|---|
| `Tests/KeyTableCases` | Every case and every sequence of [docs/cases/key-table.json](../../docs/cases/key-table.json) on `KeyTable` and `KeySequencer`, and that the three presets are the cases' own tables |
| `Tests/Transcript` | [tools/conformance](../../tools/conformance)'s `bada.jsonl` and `any-engine.jsonl`, through the engine wrapper and the reply applier, on a text field in memory: the reply against `expect`, and the field against §6.3 |
| `Tests/Unit` | The rest of the pure code: the description and the refusal of another `abi.major`, replies, applying one (panic, `ask`), `types`, the settings folder on a real session (learned.json too), the state, the onboarding's file, the folder watcher; bada-tide's translators (major 1 and 2), its crypto against the published vectors and ikarosu's `tools/tide.py`, and the link (`TideLink`) against a keyboard in the test that answers as ikarosu's firmware does: sessions, foreign replies, replayed events, every slot, pairing, forgetting (freed, waiting, cancelled, impossible), v2 to v1 |

`Bada --check` (what `make check` runs) starts no input method: it prints the engine linked in, the
settings folder as it would be read (`BADA_HOME` moves the folder), the shipped bada-tide
translators it would offer now, and the state as it would be published.

## Install

**`make` installs nothing.** To install:

```sh
make install      # to ~/Library/Input Methods, registered, with a login agent
make uninstall    # removes the app and the login agent; the settings folder stays
make dist         # build/Bada-<version>.zip
make install-prebuilt PREBUILT=path/Bada.app
```

From a release, with no checkout: `Bada-<version>.zip` is the app. It is signed, but not notarized
by Apple, so macOS won't open it until the download's quarantine mark is taken off:

```sh
ditto -x -k Bada-<version>.zip ~/Library/Input\ Methods/
xattr -dr com.apple.quarantine ~/Library/Input\ Methods/Bada.app
```

Then log out and in, so that macOS finds it.

Then, in System Settings → Keyboard → Input Sources, add **bada (muhenkan)** under English and
**bada (henkan)** under Japanese, if `make install` didn't. They may not be listed until you log
out and in. For 英数 and かな to land in bada, remove the other Japanese input methods, and keep one
plain keyboard (ABC – Extended): it still types in password fields.

bada installs beside bada ime (`BadaIME.app`): no id, file or folder is shared. With both
installed, only one should have its key tap running, so allow Accessibility for one of them.

A new install has no muhenkan layout and no henkan profile. The first key that would enter henkan
(かな) opens a small window: pick the muhenkan layout and one henkan layout. That writes
`settings.json`. The input menu has "Set Up bada…" for the same, "Settings…" and "Open Settings
Folder".

**Settings…** opens the settings window: the shared [settings page](../../settings/README.md) in a
web view. Its host is the command line inside the bundle (`Contents/Helpers/bada`, started as
`bada settings --no-open --embedded` while the window is open), which serves the page on
`127.0.0.1` and reads and writes the settings folder.

The window is a process of its own: the input method starts `Bada --settings --input-method <its
pid>`, and that process ends when the window closes or the input method does. In the input method's
own process bada would be its own client: a key typed into the window would wait three seconds for
each answer from the text field, and type nothing. What the page asks of the input method (a
permission) goes to it as a distributed notification. `build/Bada.app/Contents/MacOS/Bada
--settings` opens the window from a build, with no input method started; `BADA_HOME` names the
folder it changes.

## bada-tide

With a translator in the settings folder's `tide/` ([bada-tide](../../docs/bada-tide-v2.md) §11), the
input method starts `Bada --tide-helper`, which holds the link: it opens the keyboard's interface
(non-exclusively), keeps the lease and passes key events up a pipe; the input method tells it its
mode, profile, Caps Lock and the keys to take. A helper because in the input method's own process
(an NSApplication) macOS mostly doesn't deliver the keyboard's input reports, while sends go out. The
helper exits when the input method does, and is started again if it stops.

`Sources/Core/TideLink.swift` decides everything about one keyboard (sessions, the lease, retries,
pairing); the helper only moves reports and runs the clock. Translators that match the same
interface share one link, tried the highest tide major first: with `tide/ikarosu.json` and
`tide/ikarosu-v1.json` both on, a keyboard on either firmware works.

A tide-2 keyboard needs pairing: the input menu's **Pair Keyboard: …** (with the keyboard's USB name) opens a window that says to
hold A S D F on the keyboard, and only then does the helper send `pair` (every 500 ms, for up to 60 s).
The key goes in the login Keychain (service `com.teammirae.bada.tide`, account the translator's id),
where only Bada's own signed program reads it without asking; a build signed by another identity, or
ad hoc and rebuilt, asks once. When every slot on the keyboard is used, the window offers **Erase All
Pairings…** (A S D F again).

**Forget Keyboard: …** frees bada's slot on the keyboard (`unpair`), then deletes the key (bada-tide
§3). Until the keyboard can be asked (the HHKB Keymap Tool runs, the keyboard is unplugged, answers
`blocked` or nothing), the forget waits: the key stays in the Keychain and is used for nothing. A
window says why it waits, once for each reason, and how it ended; it comes up again without taking
the focus. **Keep Pairing** there, or **Cancel Forgetting: …** in the input menu, cancels it, and
the menu offers no pairing for that keyboard meanwhile. The key is deleted without freeing only when
the keyboard can't unpair one key. A pending forget ends with the helper: after a restart the
keyboard is paired again.

The app ships the repository's [tide/](../../tide) translators, off. While a keyboard one of them
matches is connected (read from the I/O Registry: nothing is sent to it) and the settings folder has
no translator with its id, the input menu has **Turn On bada-tide for …**, which copies the
keyboard's translators (both majors, for ikarosu) to the settings folder's `tide/` (bada-tide v2 §11).

`BADA_HOME=<folder> build/Bada.app/Contents/MacOS/Bada --tide-probe` runs the helper from a terminal
with its notes on stderr. Lines on stdin drive it: `{"state": {"mode": "henkan", "profile": 0,
"caps": false, "take": ["Lang1"]}}` takes keys, `{"pair": "ikarosu"}` pairs, `{"cancel": true}` stops
pairing, `{"forget": "ikarosu"}` forgets the keyboard, `{"keep": "ikarosu"}` cancels a forget that
waits. It talks to the keyboard: quit bada first.

## Permissions

bada asks for nothing by itself. The input menu's **Allow Language Keys Everywhere…** asks for both,
and so does starting the app with `--allow-keys`:

```sh
open -n ~/Library/Input\ Methods/Bada.app --args --allow-keys
```

| Permission | What it is for | Without it |
|---|---|---|
| **Accessibility** | The key tap: 英数 and かな in every app; bindings on other chords (`ctrl+alt+shift+meta+Space`, an F key, a modifier alone); the releases that pairs of language keys need | 英数 and かな work where macOS passes them to the input method; chords and pairs are off |
| **Input Monitoring** | Keys read at the HID level: a PC board's 無変換, 変換 and カタカナ, and Caps Lock | Those keys can't be bound |

Caps Lock needs both; without them it is macOS's own. macOS's "Use Caps Lock to switch to and from
ABC" must be off. What bada can detect now is in the state: `harness.keys.available`, `.chords`,
`.missing`.

### Secure input

An app turns secure input on for a password field, and it holds for every app until that app turns
it off. Some apps leave it on: Chrome, with its address bar or a password field focused when it lost
focus. While another app holds it, macOS hands bada no key: it types each key with the mode's
keyboard, so Korean comes out as loose jamo (ㅎㅏㄴ) and kana with no conversion, or it selects a plain
keyboard; the key tap and the HID reader see nothing. bada can't turn it off. When an app comes to
the front while another holds secure input, bada shows a notice at the top of the screen naming that
app; a click on it brings the app to the front, where a click into a text field, or quitting it,
ends secure input. The input menu says the same in its first item, with **Go to** that app. The
notice comes once for each pair of apps, and only while bada is among the input sources.

## Files

Everything is in `~/Library/Application Support/bada` (the standard, §10.1). bada watches the
folder and reloads; a file that can't be used changes nothing, and what was wrong is in the state
(`harness.problems`) and in the input menu.

| File | What |
|---|---|
| `settings.json` | `bada-settings/2`. `engine` goes to the engine; `keys` is the key table; `harness["com.teammirae.bada.mac"]` is this harness's own |
| `layouts/*.json` | Your layouts, each fed to the engine by itself |
| `dictionary.json` | The user dictionary |
| `learned.json` | Written by bada: what it learned from your choices (`bada-learned/1`, §8.4), with `engine.henkan.learn` on |
| `state.json` | Written by bada: the published state (`bada-compatible-state/2`, §6.7). Also posted as the distributed notification `com.teammirae.inputmethod.Bada.state`, with the JSON as its object |

With `engine.henkan.learn` on, a reply that learned has all the counts, and bada writes them to
`learned.json` (a temporary file, then a rename), at most once a second and on quit. Not in a
password field. It gives the file to the session at its start, and again when another program
changes or deletes it; its own write is not sent back. The input menu's "Forget What bada Learned"
deletes the file, and the session forgets.

This harness's own settings:

```json
"harness": {"com.teammirae.bada.mac": {"keyboard": "auto", "log": false}}
```

- `keyboard`: which preset a file with no `keys.bindings` gets (§9.5): `jis-mac`, `jis-pc`, `none`
  (no language keys: Caps Lock toggles), or `auto`: `jis-mac` when macOS reports a JIS keyboard,
  else `none`. macOS can't tell a PC's JIS board from Apple's, so `jis-pc` is yours to set.
- `log`: diagnostics in `~/Library/Logs/Bada.log`. Nothing typed is written.
- `apps`: per app, by bundle id. `menu: false` draws no candidate menu in that app, which shows the
  preedit itself; composition and keys are unchanged (a row can still be moved to and picked by
  key). EVE Online, whose client draws its own composition box (issue #11; every client is
  `com.ccpgames.eveonline`), is listed with `menu: false` by default. An entry replaces the default
  for its app only; this brings the menu back in EVE:

  ```json
  "harness": {"com.teammirae.bada.mac": {"apps": {"com.ccpgames.eveonline": {"menu": true}}}}
  ```

  `bada settings set 'harness.com.teammirae.bada.mac.apps' …` can't name it, since the harness id has
  dots: set the whole part with `bada settings set harness '{"com.teammirae.bada.mac": {…}}'`, or edit
  the file.

## The sources

| | |
|---|---|
| `Sources/Core` | No AppKit, and tested: `KeyTable.swift` (the key table and pairs), `Engine.swift` (the C ABI), `Reply.swift`, `ReplyApplier.swift` (§6.3, `types`), `Settings.swift` (the folder, the onboarding's file), `PublishedState.swift`, `FolderWatcher.swift` |
| `Sources/App` | The input method: `InputController.swift` (InputMethodKit), `KeyRouter.swift` (keys from the tap, the HID reader and the input method, in order), `LanguageKeyTap.swift`, `HIDKeys.swift`, `CapsLock.swift`, `Modes.swift` (the mode, the profile, macOS's input source), `Keyboards.swift`, `SuggestionWindow.swift` (the menu), `SecureInput.swift` (secure input held by another app), `OnboardingWindow.swift`, `StatePublisher.swift` |
| `tools` | `make-keylayout.swift` (the Keyboard Viewer's layouts, asked of the engine), `register.swift`, `login-agent.plist`, `make-icons.swift` |

The engine's data is in the app: `Contents/Resources/data` holds one file per buffer, named as the
engine names it (`kanji.bin` is the buffer `kanji`). `Bada.dataBuffers` (`Sources/App/Bada.swift`)
maps each and passes it; `make check` lists the ones that were passed.

## Not done

- Right-to-left drawing: the harness doesn't have the `rtl` feature.
- `history/`: the onboarding window writes `settings.json` without keeping the one before. The
  settings window keeps it.
