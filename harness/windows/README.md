# harness/windows

bada's Windows input method: one TSF text input processor (`bada-tsf.dll`) around the engine in
`engine/`. The harness gets keys from the Text Services Framework, feeds the engine, puts the text
in the app as a composition, and draws the menu. The interface between the two is the standard,
[docs/bada-compatible-v2.md](../../docs/bada-compatible-v2.md); section numbers below are its.

It is a port of bada-windows (bada ime's Windows port, for the v1 ABI) to v2: the TSF text service,
the composition handling, the candidate window, the key event sink, the compartments and the
registration are kept; the engine ABI, the key table, the settings and the state are all new. The
two install side by side: no id, GUID, registry key, file or folder is shared (§12).

| What | bada |
|---|---|
| Harness id | `com.teammirae.bada.windows` |
| TIP CLSID | `{5B6D78A1-D25C-40FC-B4FF-4AA02120BD84}` |
| Language profile GUID | `{89CC34D8-9E73-44BD-B1F9-301D19A5C30F}` (listed under Japanese, `ja-JP`) |
| Registry | registration only (§12): `HKLM\SOFTWARE\Classes\CLSID\{CLSID}` and `HKLM\SOFTWARE\Microsoft\CTF\TIP\{CLSID}`. Nothing else; the settings are files |
| Settings folder | `%APPDATA%\bada` (§10.1) |
| State | `Local\com.teammirae.bada.state.v2.{CLSID}`, window message `com.teammirae.bada.state` (§6.7) |
| Version resource | ProductName `bada`, CompanyName `Mirae Research`, from the repo's `VERSION` (0.1.0) |

**Tested** on Windows 11 Pro (x64), MSVC 14.44, in the machine's interactive session: the headless
tests, and the text service end to end in a TSF thread of the test's own (below). **Not tested**:
on a real keyboard in real apps (the steps are in "Verify by hand"); ARM64 (the code doesn't block
it — add an `aarch64-pc-windows-msvc` target and a preset).

## Layout

| Path | What |
|---|---|
| `src/core/` | C++20 with no Windows headers: `keytable` (§9), `keys` (Windows messages → key codes, §4), `engine` (the C ABI, §3), `reply` (replies, and how one is applied: §6.3), `settings` (the folder: §10.1), `harness` (the session and one context per text field), `state_block` (the published state's shared memory: §6.7), `tide` (bada-tide's translators, lease, sessions and pairing), `tide_crypto` (its SHA-256, HMAC and ChaCha20) and `tide_ipc` (the text service and the tide helper's messages), `json`. Tested on any OS |
| `src/tip/` | The TSF text service, `bada-tsf.dll`: the text input processor, key event sink, edit sessions, the composition, the candidate window, the taskbar indicator, the state and its shared memory, registration |
| `src/tide/` | bada-tide's helper, `bada-tide.exe`: the keyboards' links ("bada-tide", below) |
| `tests/` | The key-table cases, the conformance transcripts, the core, the state, bada-tide's core, and the text service end to end (`tsf_host`, on a TSF text store of its own) |
| `tools/` | `build.ps1`, `test.ps1`, `register.ps1`, `send.sh`, `make-icon.py` |

The engine is linked in (`bada.lib`, the static CRT), so the DLL is one file. **Its data is a folder
of files** (§11), `data` beside the DLL's own folder (`%ProgramFiles%\bada\data`, or `build\data`
for a build): each is the buffer of its name (`kanji.bin` is `kanji`), mapped and passed by
`EngineData::Load` in `src/core/engine.cpp`. The ones the engine uses in place stay mapped, so
Windows shares them between the apps; the word lists are read once in each app, when the text
service starts there. A file that is missing turns its feature off: with none, every layout still
types, without kanji conversion or word ranking. `BADA_DATA_DIR` names another folder. Once the
pack's layout is in the standard, the pack is mapped instead.

## Build

Needs Visual Studio Build Tools 2022 (MSVC x64, and x86 for 32-bit apps), CMake, Ninja, and Rust
(rustup) with the matching target. `tools/build.ps1` finds Visual Studio, puts cargo on PATH, and
builds the engine (static CRT) and the harness. Warnings are errors.

```powershell
tools\build.ps1              # x64, into build\x64\
tools\build.ps1 -Arch x86    # for 32-bit apps (needs: rustup target add i686-pc-windows-msvc)
```

CMake runs `cargo build --release -p bada-engine` itself, into the build folder (the repository's
own `target` is left alone); `-DBADA_ENGINE_LIB=<bada.lib>` uses one built elsewhere. The version is
the repository's `VERSION`.

On a Mac, the portable core and its tests build and run with CMake and Ninja too (no TSF):
`cmake -S harness/windows -B build/host -G Ninja && cmake --build build/host`.

## Test

```powershell
tools\test.ps1               # all of the below; the text service from its DLL in a TSF thread
tools\test.ps1 -InSession    # from a logon that isn't interactive (SSH): see the note below
tools\test.ps1 -Registered   # the text service as the registered profile (tools\register.ps1 first)
```

| Test | What |
|---|---|
| `bada_keytable_cases` | Replays **every case and every sequence** of `docs/cases/key-table.json` on `src/core/keytable` (§9.6), and checks that the presets are the standard's |
| `bada_transcript` | Replays `tools/conformance/transcripts/any-engine.jsonl` and `bada.jsonl` on the linked engine, through the engine wrapper, applying every reply to a plain text field as §6.3 says |
| `bada_core_tests` | The core, typed into the linked engine: Windows' keys, the settings folder, the key flow, `types`, Caps Lock, two fields and a password field, the mode shared between processes, the published state with its shared-memory block, and `learned.json` |
| `bada_state_tests` | The state's shared memory, written and read as the text service and a reader do; the window message |
| `bada_tide_tests` | bada-tide's core: SHA-256, HMAC-SHA-256 and ChaCha20 on their standard vectors (FIPS 180, RFC 4231, RFC 8439), the repository's translators, templates, the deny list (§10), major 1's lease on a clock of its own (`hello`, renewals, take, keys, a quiet keyboard, a conflict, `blocked`, `no-lease`, a keyboard that never answers), and major 2 against a keyboard simulated in the test, a port of ikarosu's: pairing (presence needed, then ok; every slot used; erase; 60 s), the session, a hello reply to someone else's challenge, a state reply that isn't bada's, a replayed event, every slot refusing the key, `blocked`, `unsupported`, v2 falling back to v1, and forgetting (freed, waiting through silence, a conflict, `blocked` and an error, cancelled, erased meanwhile, no slot holding the key) |
| `bada_tsf_host` | **The text service end to end**, with no desktop: a TSF thread manager and a document on an `ITextStoreACP` of the test's own, the service activated on it, every key fed in through its key event sink, the text read back out of the store. Covers QWERTY muhenkan, the JIS legends, Caps Lock, Korean 2-set (`gks` → 한, Space commits), romaji (`ka` → か), a mode switch and a profile switch through the key table, the menu and its display attributes, 半角/全角 reading the selection, a pair of language keys, a settings error in the state, and the mode shared across two processes |

**TSF works only in an interactive logon.** Over SSH (a service logon, session 0) the thread manager
can't be created, so `bada_tsf_host` reports that and `tools\test.ps1 -InSession` runs it in the
session of the user logged on at the machine, through a scheduled task with an interactive logon type
(no password), on a desktop of the test's own that is never shown. Nothing appears on the user's
screen and nothing is typed into their apps. Run at the machine's own console, plain `tools\test.ps1`
runs it directly (it is already interactive).

## Register, and try it

Registering writes the two registry keys above and nothing else. It adds bada to **nobody's**
keyboards, changes no language and makes nothing the default: the user adds the keyboard themselves.

```powershell
tools\register.ps1               # regsvr32 build\x64\bada-tsf.dll (asks to elevate; UAC)
tools\register.ps1 -Arch x86     # the 32-bit DLL, for 32-bit apps (register both for both)
tools\register.ps1 -Status       # what is registered now
tools\register.ps1 -Unregister   # regsvr32 /u, and nothing of bada is left in the registry
```

Then, in **Settings → Time & language → Language & region → 日本語 → … → Keyboards → Add a
keyboard**, pick **bada**, and switch to it with Win+Space. **Restart apps that were running** before
you registered: they keep the old DLL, or none.

## The installer

`tools\package.ps1` builds `build\dist\bada-<version>-setup.exe` with
[Inno Setup 6](https://jrsoftware.org/isinfo.php) (`installer\bada.iss`): what a release carries.

```powershell
tools\package.ps1              # build x64 and x86, then package
tools\package.ps1 -SkipBuild   # package what is in build\ already
```

It copies both DLLs and the engine's data to `%ProgramFiles%\bada`, registers the DLLs as
`tools\register.ps1` does, and adds bada to the Japanese keyboards of the user who ran it
(`installer\keyboards.ps1`). Apps that are open are left open: a DLL or a data file in use is moved
aside, and those apps load the new one when they restart. Uninstalling removes bada from the keyboards and the registry, and asks whether to delete
`%APPDATA%\bada` too. The installer isn't signed unless `BADA_SIGN_CERT` names a certificate, so
Windows warns about it.

## First run

A new install has **no muhenkan layout and no henkan profile** (§8.3). Keys type as the system's
layout has them, and a key that would enter henkan (変換, or whatever the key table binds) doesn't:
bada shows a short notice and puts it in the state (`harness.notice`).

**bada settings**, in the Start menu, opens the shared [settings page](../../settings/README.md) in
the browser, and its first screen asks for the two layouts to start with. It is `bada.exe settings`:
the command line, installed beside the text service, serves the page on `127.0.0.1` and reads and
writes `%APPDATA%\bada`. The installer opens it once at the end. `bada.exe` is a console program, so
its window sits minimized in the taskbar while the page is open.

The same by hand, in `%APPDATA%\bada\settings.json`: the easy-mode minimum is a muhenkan layout and
one profile:

```json
{"format": "bada-settings/2",
 "engine": {"muhenkan": {"layout": "en-qwerty"},
            "henkan": {"profiles": [{"id": "main", "name": "日本語", "layouts": ["ja-romaji"]}]}}}
```

The folder is watched (re-read on the next key), so 変換 works from then on. The layouts are in
[engine/layouts/](../../engine/layouts/) (`ko-2-set`, `ja-kana`, `ja-romaji`, `en-dvorak`, …); a
profile may have several. A fuller file, with the key table and this harness's own settings:

```json
{"format": "bada-settings/2",
 "engine": {
   "muhenkan": {"layout": "en-qwerty"},
   "henkan": {"profiles": [
     {"id": "ko", "name": "한국어", "layouts": ["ko-2-set"]},
     {"id": "ja", "name": "日本語", "layouts": ["ja-romaji"]}]}},
 "keys": {
   "bindings": [
     {"on": "NonConvert", "do": ["mode:muhenkan"]},
     {"on": "Convert",    "do": ["profile.first"]},
     {"on": "Convert",    "do": ["menu.next", "profile.first"], "when": "henkan"},
     {"on": "shift+Convert", "do": ["menu.prev"], "when": "henkan"}],
   "cycle": ["ko", "ja"]},
 "harness": {"com.teammirae.bada.windows": {"keyboard": "auto"}}}
```

## Settings

`%APPDATA%\bada` is the standard's folder (§10.1). The harness reads it at the start, when a field
gains focus, and a few times a second while keys are pressed (so a file written while typing is
taken up). The harness writes one file here, `learned.json`, and reads nothing from the registry.

**Sandboxed programs read it too** (§10.1). Windows keeps a sandboxed program (an app container:
a Store app, the search box, the new Notepad) out of `%APPDATA%`. So the text service, in any
program that isn't sandboxed, makes the folder if there is none and gives `ALL APPLICATION
PACKAGES` read access to it, inherited by everything in it. A sandboxed one reads the same files
(asking for the folder without package redirection) and writes none: `learned.json` isn't written
there. Any Store app of the user can read the settings, the dictionary and `learned.json`.

| File | Goes |
|---|---|
| `settings.json`, `engine` | To the engine, with a `settings` event (§8) |
| `settings.json`, `keys` | The key table (§9), read by `src/core/keytable` |
| `settings.json`, `harness["com.teammirae.bada.windows"]` | This harness's own settings (below) |
| `layouts\*.json` | To the engine, one `layout` event each, before the settings (§7.6) |
| `dictionary.json` | To the engine, with a `dictionary` event (§11) |
| `learned.json` | To the engine, with a `learned` event (§8.4); deleted, `learned` with `value: null` |

**Learning from choices** (§8.4) is on when `engine.henkan.learn` is. A reply with `learned` is
written to `learned.json`: a temporary file, then a rename over the old one. Each app has its own
session and writes all its counts; the last write wins, and every app takes the file again when it
changes. An app doesn't read back a file it wrote itself.

**A file that can't be used changes nothing.** Invalid JSON, another `format`, a key table with an
error, or settings the engine refuses: what was in effect stays, all of it, and the problems are
published in the state (`harness.problems`, each with its `file`). `settings.json` is one unit: an
error in any of its three parts, and none of it is taken.

The harness's own settings, under `harness["com.teammirae.bada.windows"]`:

| Field | Default | |
|---|---|---|
| `keyboard` | `"auto"` | Which preset a file with no `keys.bindings` gets (§9.5): `auto` (`jis-pc` when Windows reports a Japanese keyboard, `none` otherwise), `jis-pc` (無変換, 変換), `jis-mac` (an Apple JIS keyboard's 英数, かな) or `none` (Caps Lock toggles) |
| `publish_state` | `true` | Publish the state for other programs (§6.7) |
| `log` | `false` | Write `%LOCALAPPDATA%\bada\bada.log`: activations, focus and errors, never typed text |
| `apps` | EVE Online: `{"exefile.exe": {"menu": false}}` | Per app, by the program's file name (any case). `menu: false` draws no candidate menu in that app, which shows the preedit itself; composition and keys are unchanged (a row can still be moved to and picked by key). An entry replaces the default for its app only: `{"exefile.exe": {"menu": true}}` brings the menu back in EVE |

EVE Online's client (`exefile.exe`) draws its own composition box from the text bada composes, so
it gets no menu drawn by default. `bada settings set 'harness.com.teammirae.bada.windows.apps' …`
can't name the part, since the harness id has dots: set the whole part with
`bada settings set harness '{"com.teammirae.bada.windows": {…}}'`, or edit the file.

## Keys

- **Keys go by position**: the scan code, whatever keyboard layout Windows has loaded under the
  Japanese profile. 無変換 is `NonConvert`, 変換 `Convert`, カタカナ/ひらがな `KanaMode`, 半角/全角
  `Backquote`; an Apple JIS keyboard's かな and 英数 arrive as `Lang1` and `Lang2`. The virtual key
  is read only for a key injected without a scan code.
- **The key table decides a press first** (§9). A press it has a binding for isn't fed to the engine;
  a language key or Caps Lock with none goes to Windows as it is; any other key goes to the engine as
  a `key` event.
- **Caps Lock is the harness's** (§9.4). Windows flips the lock itself on the key's press, so where
  the harness decides otherwise (the key is bound, or `transient` keeps it off in henkan) it sets the
  lock back with one injected press, which the key sink lets through.
- **The engine passes a key on** with `types` (§6.4): a typing key types its JIS legend whatever
  Windows' layout has, and the harness inserts the text itself unless Windows' layout would type the
  same. Under the Japanese layout Windows types the JIS legends itself, so those keys reach the app.

- **Alt + a key** (§7.5.1). Windows 11 doesn't give a text service the keys pressed with Alt: only the
  ones it asked TSF for (preserved keys), and the app never gets those, taken or not. So bada asks for
  exactly the ones the profile in effect types something with, and for none in muhenkan or in a
  password field: there Alt is the app's. Which ones they are, the engine says
  (`Session::AltPresses`). Alt+Space stays the window's menu. After each one bada injects an
  unassigned key (0xE8), or the app would take Alt's release for Alt pressed alone and open its menu.

## The state, for other programs

bada publishes the engine's state and its own (§6.7) in a block of shared memory,
`Local\com.teammirae.bada.state.v2.{CLSID}`, for any program of the session to read with the
system's own calls — no library, no plugin. It is readable only by the user's own processes at
medium integrity and above (it holds what is being typed), so a sandboxed program (a Store app, a
browser's renderer) can't read it, and the text service inside one can't publish there. The block's
layout is in [src/core/state_block.h](src/core/state_block.h). A registered window message
`com.teammirae.bada.state` is posted (to `HWND_BROADCAST`) when the mode, the focus, a password
field, whether something is staged, or the lock changes; for the text, read the block.
`bada_state.exe` (built with the tests) prints it:

```powershell
build\x64\bada_state.exe            # the state now
build\x64\bada_state.exe --watch    # again at every message, until Ctrl+C
```

**Nothing typed is published in a password field**: `staged`, `preedit` and `menu` are empty and
`harness.secure` is true.

## bada-tide

[bada-tide](../../docs/bada-tide-v2.md) links bada to a keyboard that reports its language keys
itself, such as ikarosu on the HHKB Professional HYBRID Type-S (JIS). It is off until a translator
is in the settings folder: `%APPDATA%\bada\tide\<id>.json` (bada-tide §11). ikarosu publishes its
own; this repository's are in [tide/](../../tide/). Removing the file turns it off. Both tide
majors work: 1, the open lease, and 2, where only a paired harness gets a lease.

- **One link per keyboard, in a helper.** `bada-tide.exe`, beside the 64-bit DLL, holds every
  link: one per logon session (a named mutex), since the text service runs in every app. The text
  service starts it when bada activates or takes focus and the folder has a translator, only from
  a program at medium integrity (not elevated, not sandboxed), at most once in ten seconds. It stops
  by itself once the folder has none, and the leases then run out. `src/core/tide.h` decides the
  link; `src/tide/main.cpp` moves the reports, keeps the keys and gives the randomness
  (`BCryptGenRandom`).
- **Finding the keyboard.** By the translator's `match`: vendor and product id, usage page and usage,
  and the report size (64 bytes, plus the report id byte Windows adds). The HID interface is opened
  non-exclusively, so PFU's tool and other programs still reach it. A send waits at most 250 ms.
  Every translator that matches the same interface goes to one link, which tries them the highest
  major first: a major-2 one only once bada has its key, then the major-1 one (`ikarosu` and
  `ikarosu-v1` both on keep a keyboard working before and after its firmware moves to tide 2).
- **The lease.** Major 1: `hello` after every connect. Major 2: a session first, `hello` with a fresh
  challenge and `auth` with the key's tag (bada-tide §4). Then `state` every third of the lease (at
  least once a second) and at once on every change of mode, profile, Caps Lock or take. A keyboard
  silent for two seconds is let go. On major 2 the link is held only once a `state` reply decrypted
  to what bada sent, and only replies to a request bada sent within the last second count: other
  programs see every report.
- **Pairing** (bada-tide §3), from the input menu (a right click on the indicator), for each
  major-2 translator in the folder: **Pair Keyboard (…)…** and **Erase All Pairings on …** while
  the keyboard is connected, **Forget …** while bada has its key, and **Cancel Forgetting …**
  (instead of Forget and Pair) while a forget waits. The text service hands the command
  to the helper (`WM_COPYDATA`, `src/core/tide_ipc.h`), which shows a window of its own: "Hold A S D
  F (and nothing else) on the keyboard for 2 seconds.", the translator's `security.pairing`, and
  Cancel; then the outcome (the slot; not confirmed within 60 s; every slot used, which Erase All
  Pairings frees; blocked). A program sandboxed or at low integrity can't send the command. When
  every slot refuses bada's key, the keyboard's pairings were erased: the link is `unpaired` (and
  `paired` false) and sends nothing until the user pairs again, but for a major-1 translator of the
  same keyboard, which is tried again every minute.
- **The key** is kept in `%LOCALAPPDATA%\bada\tide-keys\<translator id>.bin`: the slot byte and
  the 32 bytes of K, encrypted with DPAPI for the user (`CryptProtectData`). Any program of the same
  user can still decrypt it. One key per translator, so two keyboards of the same model share it:
  pairing the second replaces the first's.
- **Forget** (bada-tide §3) frees the key's slot on the keyboard (`unpair`: hello, then unpair
  instead of auth), then deletes the file. Until the keyboard can be asked (not connected, a
  conflicting program, `blocked`, no answer, an error answer) the forget waits: the file stays, no
  session uses the key, and the helper's window says why, once for each reason, without taking the
  focus after the first. Closing the window cancels nothing; Cancel Forgetting keeps the key. The
  file goes without freeing only when the translator or the keyboard has no `unpair`. A pending
  forget lives in the helper: after a restart the keyboard is paired again.
- **What it takes.** The language keys the key table binds, never Caps Lock, and only while a text
  service of bada has the keyboard focus (its state is published with focus and its program is in
  the foreground). Anywhere else bada takes nothing, and the keys are Windows'.
- **The keys.** A taken key goes to the focused thread's text service (a message-only window,
  `src/core/tide_ipc.h`) and runs through the key table as the key itself would; a press the table
  doesn't eat is handed to the app as a key. A key reports what the keyboard's own keymap made it:
  where it sends かな and 英数, bada gets `Lang1` and `Lang2`, not Windows' reading of them. On
  major 2 the events are decrypted, and one whose counter isn't above the last one used is dropped.
- **Conflicts** (bada-tide §7). Each translator's `windows.process` names; the running programs are
  read four times a second, so before every `hello`. ikarosu's lists PFU's HHKB Keymap Tool,
  `HHKBKeymapTool.exe`. While it runs bada sends nothing, and the lease runs out; a pairing stops.
- **The state** has `harness.tide` (bada-tide §9: `connecting`, `held`, `conflict`, `blocked`,
  `unsupported`, `silent`, `unpaired`, `pairing`, `error`) and the translators' problems, from the
  helper's status block `Local\com.teammirae.bada.tide.status.v1`.
- **The log**: with the harness setting `"log": true`, the helper writes to `bada.log` too.
  `bada-tide.exe --verbose`, run from a console, says what happens there.

**Tested** on Windows 11 Pro with ikarosu on an HHKB Professional HYBRID Type-S (JIS, rev A8):
the lease (the keyboard's own status reads active), the keys in Notepad, the helper started by the
text service, and PFU's Keymap Tool pausing the link and the link coming back when it quits. That
was tide major 1; major 2 (pairing, sessions, the key file) is tested only against the simulated
keyboard of `bada_tide_tests` so far.

## Verify by hand

The headless tests cover the engine and the key path in full, and `bada_tsf_host` drives the real
text service through a TSF text store. A few behaviours need a real edit control and a real keyboard
and should be checked on a desktop once, with the IME registered and added (above):

1. Type in Notepad, in WordPad (a RichEdit through the IMM layer) and in a browser's address bar: a
   Korean 2-set profile (`gks` → 한, Space commits), romaji (`ka` → か), the menu and its underline.
2. 無変換 / 変換 switch mode; the taskbar indicator shows `A` / the profile; a right click on it opens
   the menu.
3. A password field (a website's sign-in, a Windows credential prompt): nothing composes, and
   `bada_state.exe --watch` shows `"secure":true` with nothing typed.
4. A click elsewhere in the text, and an app that ends the composition, commit what is staged.
5. In a Korean profile, Alt+[ and Alt+Shift+[ (｢ and 『) in a browser, in Notepad and in a terminal:
   the mark is typed once, and releasing Alt doesn't open the app's menu. Then, in the same profile,
   Alt+F still opens the menu, and in muhenkan Alt+[ goes to the app.
6. The JIS language keys by hand on a PC JIS keyboard (injected keys can't stand in for the physical
   ones): 無変換, 変換, カタカナ/ひらがな, and 半角/全角 for full-width / half-width.

## Limitations

- **Korean preedit in Notepad shows as boxes.** Notepad's own RichEdit (Office's `riched20.dll`,
  drawn with Direct2D) gives typed text the language of the thread's keyboard layout. bada is listed
  under Japanese, so that is 0411, and while text is composing it draws Hangul as missing glyphs.
  The text and its font are right (Malgun Gothic): the same Hangul shows once committed, Japanese
  shows while composing, and the same composition draws right in Windows' own RichEdit, in that
  RichEdit drawn with GDI, and under a Korean layout (0412). Marking the composition Korean
  (`GUID_PROP_LANGID`) or showing it as an interim character doesn't change it. Only being listed
  under Korean too would, which the design doesn't do. Measured on Windows 11 with Notepad
  11.2609.11.0 (`riched20.dll` 16.0.20330.42276).
- **A binding with Alt doesn't run** (`alt+F13`, `ctrl+alt+shift+meta+Space`): Windows doesn't give
  bada the press (Keys, above), and bada asks only for the ones a layout types with.

## Sending from another machine

The harness can be written on another machine (a Mac, say) and built on Windows, which then has a
copy of the repository. `tools/send.sh` copies the harness over SSH (and `--all` the engine, docs
and tools); then build and test on Windows.

```sh
BADA_WINDOWS_HOST=user@host harness/windows/tools/send.sh          # harness/windows
BADA_WINDOWS_HOST=user@host harness/windows/tools/send.sh --all    # also engine, crates, docs, tools, Cargo.*, VERSION
```

`BADA_WINDOWS_SSH` is the ssh command (default `ssh`), and `BADA_WINDOWS_DIR` the copy's folder
there (default `%USERPROFILE%\Desktop\bada`).

## License

[MIT](../../LICENSE), © 2026 Mirae Research. The TSF text service, the candidate window, the edit
sessions, the display attributes and the indicator are adapted from bada-windows, which is
jis-moonshot's measured TSF code (both CC0); see each file's header.
