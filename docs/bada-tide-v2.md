# bada-tide v2

An optional link between a **harness** and a **keyboard**: the keyboard tells the harness about its
language keys directly, and can leave them out of what it sends the OS, so a key is read once, by the
harness, with no OS permission. A small **translator** file describes each keyboard's wire protocol;
the harness interprets it. The engine is not involved: it still gets only `key`, `action` and
`select` events (the standard, §2, §9).

v2 adds **paired keyboards**: tide major 2, where only a harness the user paired gets a lease, every
request it sends is authenticated and everything the keyboard sends is encrypted. A v2 harness still
links to keyboards on tide major 1, the open lease of [bada-tide v1](bada-tide-v1.md), which this
page supersedes. The translator file keeps its format, `bada-tide-translator/1`; its `version.major`
says which tide the keyboard speaks.

bada-tide is a part of [bada-compatible v2](bada-compatible-v2.md) that a harness may implement. A
harness that does says so in its state (`harness.tide`, §9 below). The words **must**, **should** and
**may** are used as in RFC 2119.

- [1. Rules](#1-rules)
- [2. Messages](#2-messages)
- [3. Pairing](#3-pairing)
- [4. Sessions](#4-sessions)
- [5. The lease](#5-the-lease)
- [6. Take](#6-take)
- [7. Conflicts](#7-conflicts)
- [8. Translators](#8-translators)
- [9. The harness's state](#9-the-harnesss-state)
- [10. Safety](#10-safety)
- [11. Where translators live](#11-where-translators-live)

## 1. Rules

1. **The keyboard stores only pairing keys.** On major 2 a keyboard keeps the keys of the harnesses
   paired with it, and nothing else tide sends: leases, sessions, take and events are in RAM and gone
   after an unplug, a power cycle or a reset. On major 1 it stores nothing.
2. **Pairing needs the user's hand.** A keyboard stores a key only after a physical confirmation on
   the keyboard itself (ikarosu: A S D F held 2 s, nothing else). A harness asks for it only when the
   user started pairing in its interface.
3. **A lease, not a switch.** A session starts a lease of a few seconds; every `state` renews it.
   When the harness stops (crash, quit, unplug), the lease runs out and the keyboard behaves as if
   tide had never been used. There is no message that turns tide off.
4. **Complete messages.** `state` carries the harness's whole state.
5. **Recognition never depends on tide.** A harness finds a keyboard by its USB descriptors (§8) and
   starts a session after every connect.
6. **The harness keeps only its key.** What it knows about a connected keyboard comes from the
   session and is published in `harness.tide`, never saved. The pairing key and its slot are the one
   thing kept (§3).
7. **Tide reaches nothing else.** A keyboard's firmware update, keymap and settings stay on their own
   paths. A harness sends only the messages of §2 (§10).
8. **Nothing is final from one reply.** Other programs can have the same channel open and see its
   replies, so a reply is used only when it answers a request this harness sent (§4), and a refusal
   is retried later, never taken as permanent (§5).

## 2. Messages

| Message | Major | Direction | Content |
|---|---|---|---|
| `pair` | 2 | harness → keyboard | a new key K, 32 bytes; only on the user's action (§3) |
| `pair` reply | 2 | keyboard → harness | status; the slot K is stored in |
| `unpair_all` | 2 | harness → keyboard | erase every key; only on the user's action (§3) |
| `unpair_all` reply | 2 | keyboard → harness | status |
| `unpair` | 2, optional | harness → keyboard | the slot and a tag that proves the harness holds its K: erase that one key (§3) |
| `unpair` reply | 2, optional | keyboard → harness | status |
| `hello` | 1, 2 | harness → keyboard | tide version; on 2 also a random challenge `Nh`, 16 bytes |
| `hello` reply | 1, 2 | keyboard → harness | status, tide version, features, lease length; on 2 also the keyboard's nonce `Nk` and `Nh`'s first 4 bytes |
| `auth` | 2 | harness → keyboard | the slot and a tag that proves the harness holds K |
| `auth` reply | 2 | keyboard → harness | status; the lease's remaining time |
| `state` | 1, 2 | harness → keyboard | `mode`, `profile`, `caps`, `take`: the harness's full state; renews the lease. On 2 with a counter and a tag |
| `state` reply | 1, 2 | keyboard → harness | status; on 2 the state as stored, encrypted |
| `key` | 1, 2 | keyboard → harness, unasked | a language key or Caps Lock went down or up; on 2 encrypted |

- **Versions.** `hello` carries the major and minor the harness speaks to this keyboard (the
  translator's). A keyboard with another major refuses it (`unsupported`).
- **Features**, in the `hello` reply, are what the keyboard can do: `keys` (it sends `key` events),
  `take` (§6) and, on 2, `paired` and `unpair` (it erases one key on `unpair`, §3). A harness
  ignores the ones it doesn't know.
- **Status** of a reply: `ok`; `unsupported` (another major, a request the keyboard doesn't know);
  `no-session` (major 1 calls it `no-lease`: `state` with no lease, or `auth` with no challenge: send
  `hello`); `bad-value` (also: every pairing slot is used); `blocked` (§7: another program used the
  keyboard's channel a moment ago, or the keyboard refuses tide for now); `presence-needed` (the
  physical confirmation, §3); `auth-failed` (a wrong key or tag, or a counter that didn't increase).
  A reply whose status isn't `ok` may carry no data.
- **`state`**: `mode` is `muhenkan` or `henkan`; `profile` is the index of the profile in the key
  table's `cycle`, or none; `caps` is whether Caps Lock is on; `take` is §6.
- **`key`**: the key's code (the standard, §4: `Backquote`, `NonConvert`, `Convert`, `KanaMode`,
  `Lang2`, `Lang1`, `CapsLock`), `down` or `up`, the modifiers held at that moment, a counter `seq`
  that starts at 0 with each session (major 1: each `hello`), the keyboard's clock in milliseconds,
  and a flag that events were dropped before this one. The key is what the keyboard sent after its
  own keymap, so a remapped key reports what it types.

## 3. Pairing

Major 2 only. A harness pairs on the user's action, never by itself: a **Pair keyboard** command in
its interface, for a connected keyboard whose translator is on.

1. The harness makes a new random key K, 32 bytes, from the platform's secure random source.
2. It tells the user what to do, before it sends anything: for ikarosu, "Hold A S D F (and nothing
   else) on the keyboard for 2 seconds." The translator's `security.pairing` names the confirmation.
3. It sends `pair` with K. While the reply is `presence-needed`, it sends it again every 500 ms, for
   up to 60 s.
4. `ok`: the reply names the slot. The harness stores K and the slot (below) and starts a session
   (§4). Pairing the same K again answers the same slot.
5. Otherwise it stops and says why, plainly: no confirmation within 60 s; `bad-value`: every slot on
   the keyboard is used, and **Erase all pairings** frees them; `blocked`: the keyboard refuses tide
   now (another program used the channel, or the keyboard is in a mode where tide is off). K is
   dropped.

**From the command line.** `bada tide pair`, `bada tide erase`, `bada tide forget` and `bada tide
cancel`, each with an optional translator (the standard, §10.2), ask the running harness to do what
its own **Pair keyboard**, **Erase all pairings**, **Forget this keyboard** and **Cancel forgetting**
commands do: the harness does it, and the command line prints what the harness says. Without a
translator, `pair` and `erase` take the one connected keyboard of a major-2 translator, `forget` the
one keyboard the harness has a key for, and `cancel` the one whose forget is pending; with none or
several the harness says so and does nothing. The command line never opens the keyboard
and never sees K. A harness that takes these requests takes them only from programs of the
same user; the keyboard's confirmation still guards the pairing. Where the harness takes no
requests, the command says so.

- Linux: a Unix socket, `$XDG_RUNTIME_DIR/bada/tide.sock` (else `/tmp/bada-<uid>/tide.sock`), in a
  folder of mode 0700; the harness also checks the peer's uid. One request per connection, one JSON
  line: `{"do": "pair", "translator": "ikarosu"}`, with `"pair"`, `"erase"`, `"forget"` or
  `"cancel"` (`translator` may be left out). The harness answers with JSON lines, `{"message": "…",
  "done": false}` while the user has something to do or a forget waits (each reason once, "Forget is
  waiting: …"), and last `{"message": "…", "done": true, "ok": true}`, then closes. `ok` is true when
  it did what was asked: `pair`, the keyboard was paired and its key kept; `erase`, every pairing on
  the keyboard was erased; `forget`, the harness no longer has a key for it (the message says whether
  the slot was freed, or the keyboard keeps it); `cancel`, a pending forget was cancelled and the key
  kept. A `forget` that is cancelled ends with `ok` false. A `forget` while one is pending follows it
  to its end. A request the harness can't read is answered `done` with `ok` false. Closing the
  connection early doesn't stop what was started: a pending forget goes on until it ends or is
  cancelled.
- macOS and Windows: no requests yet.

**Erase all pairings** (`unpair_all`) works the same way: the user's action, the same prompt, the
same retries. It removes every harness's key from the keyboard, so every paired harness has to pair
again. On `ok` the harness drops its own key.

**Forget this keyboard** frees the harness's slot on the keyboard, then drops the key. The harness
never drops K while the slot can still be freed later.

1. Until the slot is freed, the forget is **pending**. K and its slot stay stored, and the key is
   used for nothing else: no session, nothing taken (§6).
2. Once the keyboard is connected and the link can send, the harness sends `hello` (§4) and, if the
   reply's features include `unpair`, `unpair` with the stored slot and
   `tag = HMAC(K, "tide-unpair" ‖ Nk ‖ Nh)[0..16]`. Holding K is the proof, so no physical
   confirmation is asked for, and it can only erase the harness's own key. The answer:
   - `ok`: the slot is free. The harness drops K and says so.
   - `auth-failed`: as for `auth` (§4). If someone else's `hello` came between, start again.
     Otherwise try the other slots, one `hello` each. When every slot failed, the keyboard no longer
     has K: the harness drops K, and there is nothing to free.
   - `no-session`: start again with `hello`.
   - `blocked`: wait `retry_ms`, then start again (§5).
   - Any other status (`unsupported`, `bad-value`, …): the keyboard couldn't do it now (ikarosu
     answers `unsupported` when it can't write the slot). The forget stays pending, the harness says
     what the keyboard answered, and it starts again a minute later.
   - No answer: `hello` again, with §5's retries.
3. Only where freeing is impossible does the harness drop K without it, and it says so: the
   translator has no `unpair`, or the keyboard's `hello` reply lacks the `unpair` feature. The
   keyboard keeps the slot until **Erase all pairings**, and pairing again uses another slot.
4. Everything else only makes the forget wait: the keyboard isn't connected; a conflicting program
   runs (§7); the keyboard answers `blocked`, an error, or nothing; it speaks another major now
   (`unsupported` to `hello`; the link may hold a lease with its other translator meanwhile, §5); a
   pairing or an erase runs. The harness tells the user why it waits, once, plainly, in its usual way
   (a notification, or the pairing window), and again only when the reason changes. For example:
   "Forget is waiting: HHKB Keymap Tool is running. Quit it to free the keyboard's slot." No time-out
   drops K.
5. The user can cancel a pending forget: the key is used again as before. **Pair keyboard** is
   refused while a forget is pending (cancel it first). **Erase all pairings** may run; its `ok`
   ends the forget too, since every slot is then free.
6. A pending forget lives only in the running harness: it is not saved. If the harness stops first,
   the key is still stored, so the keyboard comes back paired, and the user forgets it again.
7. Two keyboards of one model share the key (below). The first that frees the slot, or that is found
   not to hold K, or that can't unpair, ends the forget.

**Where K is kept.** Never in the settings folder (it is meant to be read, copied and shared). Each
harness uses what its platform offers to keep it from other programs:

- macOS: the Keychain, in an item that only the harness's own signed program may read.
- Windows: a file in `%LOCALAPPDATA%\bada\tide-keys\`, encrypted with DPAPI for the user. Any
  program of the same user can still decrypt it.
- Linux: a file in `$XDG_STATE_HOME/bada/tide-keys/` (`~/.local/state/bada/tide-keys/`), readable
  by the user only. Any program of the same user can still read it.

A key is stored under the translator's `id`, with the slot. A key is stored for each keyboard model,
not each keyboard: two keyboards with the same translator share it, and the second pairing replaces
the first's key (pair each keyboard again when you switch).

## 4. Sessions

Major 2. A session is a fresh challenge and response; it gives two session keys. `HMAC` is
HMAC-SHA-256, `‖` joins bytes, `x[a..b]` takes bytes a to b−1, numbers are little-endian.

1. **`hello`** with a new random `Nh` (16 bytes). The reply carries the keyboard's `Nk` (16 bytes)
   and `Nh[0..4]`. Other programs see every reply: a `hello` reply whose echo isn't the harness's own
   `Nh[0..4]` answers someone else's challenge and is ignored. `hello` doesn't end a running session;
   it replaces the keyboard's pending challenge.
2. **`auth`** with the stored slot and `tag = HMAC(K, "tide-auth" ‖ Nk ‖ Nh)[0..16]`. Each
   challenge allows one try.
3. On `ok`, both sides derive `Kmac = HMAC(K, "tide-mac" ‖ Nk ‖ Nh)` and
   `Kenc = HMAC(K, "tide-enc" ‖ Nk ‖ Nh)`, and the harness's counter `ctr` starts at 1.
4. **`state`** carries `ctr` (32 bits, one more with every `state`) and
   `tag = HMAC(Kmac, 03 ‖ ctr ‖ mode ‖ profile ‖ caps ‖ take)[0..12]`. Its reply is
   `E_R(mode profile caps take remaining_ms:le16)`.
5. **`key`** events carry `seq` (32 bits) and `E_E(usage edge mods time_ms:le32 flags)`.

`E_R(x)` and `E_E(x)` are x XOR ChaCha20 (RFC 8439, block counter 0) with key `Kenc` and the nonce
`<'R' or 'E'> 00 00 00 <ctr or seq, 32 bits> 00 00 00 00`.

**Which replies are the harness's own.** A reply is used only if it answers a request of the same
kind that the harness sent within the last second and that has no answer yet. Beyond that:

- a `hello` reply must echo the harness's `Nh` (above);
- a `state` reply with `ok` must decrypt to the state the harness sent. One that doesn't is someone
  else's and is ignored;
- the link is **held** only once a `state` reply decrypted right: that proves the keyboard holds K.
  Until then no key event is used;
- a `key` event is used only while the link is held, and only if its `seq` is above the last one
  used (a recorded event can't be replayed).

**When a session fails.**

- `no-session` to `auth` or `state`: someone else's `hello` or `auth` replaced the challenge, or the
  lease ran out. Start again with `hello`.
- `auth-failed` to `auth`: if the harness saw a `hello` reply that wasn't its own between its `hello`
  and its `auth`, the challenge was replaced: start again. Otherwise the slot doesn't hold K: try the
  other slots (`security.slots`, default 4), one `hello` each. When every slot failed, the keyboard
  doesn't have K (its pairings were erased): the link is **unpaired**, and the harness sends nothing
  more until the user pairs.
- `auth-failed` to `state`: another harness authenticated, which ends this session. Start again.
- A harness with no key for a major-2 keyboard sends it nothing: the link is **unpaired**.

## 5. The lease

- The `hello` reply (major 1) or the `auth` reply (major 2) starts the lease and names its length. A
  harness **must** send `state` at least every third of it, and at least once a second, and at once
  when its mode, profile, Caps Lock or take changes.
- `state` with no lease is refused with `no-session` (`no-lease`); the harness starts again.
- When the lease ends, the keyboard forgets the harness's state, takes nothing (§6) and drops the
  events it hadn't sent.
- A harness that stops renewing for any reason (a conflict, §7; the user turned tide off) does
  nothing else: the lease runs out on its own.
- **A link that hears nothing takes nothing.** Every renewal is answered. A harness that has heard
  nothing from a keyboard for two seconds stops renewing, so the lease runs out and the keys go back
  to the OS; it starts again with `hello`. Otherwise a link that can send but not receive would take
  the user's keys and lose them. On major 2 only replies of §4 count.
- **Retries, never giving up.** `blocked`: wait `retry_ms` (default 10000), then `hello` again.
  `unsupported`: try the keyboard's other translator if there is one (below), otherwise wait a minute
  and try again. A keyboard that answers no `hello` (another firmware with the same ids) is tried a
  few times, then left alone for a minute. A link is never marked unusable until the keyboard is
  unplugged.
- **One keyboard, two majors.** When several translators match the same interface, the harness
  holds one link and tries them in turn, the highest major first (a major-2 translator only once
  the harness has its key), until one gets a lease. A keyboard whose firmware moved from major 1 to
  major 2 keeps working with both translators on. When no translator gets a lease and a major-2
  one was left out for want of a key, the link is **unpaired** (pair it, §3); a major-1 translator
  is still tried again a minute later.
- **Reconnect.** When a keyboard disappears, the harness forgets it. When it comes back, it is a new
  keyboard: match (§8), conflicts (§7), a new session.

## 6. Take

`take` names the language keys the harness takes while its lease holds. The keyboard leaves a taken
key out of what it sends the OS, and reports it only as `key` events, so the key is read once, by the
harness, and macOS needs no Input Monitoring for it. When the lease ends, nothing is taken and the
keys go back to the OS.

- A harness takes only the keys it handles: those its key table binds (the standard, §9). A key it
  doesn't take still sends `key` events, which the harness ignores (the OS has the key too).
- `take` is part of every `state`, so a harness restates it every renewal.
- A key held when a lease begins or ends reaches the OS (or stops reaching it) with the keyboard's
  next report.

## 7. Conflicts

Some programs use the same channel as tide. A translator lists them as **conflicts**, and a harness
**must not** hold a lease while one runs.

- Before every `hello`, the harness checks the running programs against the translator's conflicts.
- While it holds a lease, it checks again whenever the platform says a program started, and at least
  every 5 s otherwise.
- If one matches, it sends no `hello`, or stops renewing (the lease runs out, §5). It publishes the
  conflict's id in `harness.tide` and tries again once that program has quit.
- A check only reads the list of running programs. It never touches the other program.

A keyboard may also have its own backstop: on another program's request on the channel, it ends the
lease and answers `hello` with `blocked` for a while (§5).

## 8. Translators

A translator is a JSON file, `bada-tide-translator/1` ([schema](schemas/tide-translator.schema.json)),
that describes one keyboard's tide protocol. It is data: a harness interprets it and runs no code from
it. A major-2 translator:

```json
{"format": "bada-tide-translator/1", "id": "ikarosu", "name": "ikarosu (HHKB Professional HYBRID Type-S, JIS)",
 "match": {"vendor_id": 1278, "product_id": 34, "usage_page": 65280, "usage": 1, "report_size": 64},
 "version": {"major": 2, "minor": 1},
 "security": {"scheme": "paired-hmac-sha256-chacha20", "pairing": "A S D F held 2 s, nothing else", "slots": 4},
 "pair": {"send": "AA AA F1 20 20 {key:32}", "reply": "55 55 F1 {status} 20 {len} {slot}"},
 "unpair_all": {"send": "AA AA F1 21 00", "reply": "55 55 F1 {status} 21 {len}"},
 "unpair": {"send": "AA AA F1 22 11 {slot} {tag:16}", "reply": "55 55 F1 {status} 22 {len}"},
 "hello": {"send": "AA AA F1 01 12 {major} {minor} {nh:16}",
           "reply": "55 55 F1 {status} 01 {len} {major} {minor} {features} {lease_ms:le16} {nk:16} {nh_echo:4}"},
 "auth": {"send": "AA AA F1 02 11 {slot} {tag:16}", "reply": "55 55 F1 {status} 02 {len} {remaining_ms:le16}"},
 "state": {"send": "AA AA F1 03 14 {ctr:le32} {mode} {profile} {caps} {take} {tag:12}",
           "reply": "55 55 F1 {status} 03 {len} {enc:6}"},
 "key": {"recv": "55 55 F1 00 10 0C {seq:le32} {enc:8}"},
 "values": {"status": {"ok": 0, "unsupported": 1, "no-session": 2, "bad-value": 3, "blocked": 4,
                       "presence-needed": 5, "auth-failed": 6},
            "mode": {"muhenkan": 0, "henkan": 1}, "profile_none": 255,
            "features": {"keys": 1, "take": 16, "paired": 32, "unpair": 64},
            "usage": {"Backquote": 53, "NonConvert": 139, "Convert": 138, "KanaMode": 136,
                      "Lang2": 145, "Lang1": 144, "CapsLock": 57},
            "take": {"Backquote": 1, "NonConvert": 2, "Convert": 4, "KanaMode": 8,
                     "Lang2": 16, "Lang1": 32, "CapsLock": 64},
            "edge": {"up": 0, "down": 1}, "mods": "hid", "flags": {"dropped": 1}},
 "retry_ms": 10000,
 "conflicts": [{"id": "pfu-hhkb-keymap-tool", "name": "HHKB Keymap Tool",
                "reason": "uses the same vendor channel",
                "match": {"macos": {"bundle_id": ["jp.co.pfu.hhkb-keymap-tool"]},
                          "windows": {"process": ["HHKBKeymapTool.exe"]}}}]}
```

A major-1 translator has `hello`, `state` and `key` only, with v1's fields and `no-lease` for
`no-session` ([bada-tide v1](bada-tide-v1.md) §6).

- **`match`**: the HID interface that carries tide: vendor and product id, usage page and usage, and
  the report size in bytes. Optional `version_min`/`version_max` compare with the device's release
  number (`bcdDevice`). A keyboard matches when every given field does.
- **`version`**: the tide major and minor the keyboard speaks, 1 or 2.
- **`security`** (major 2, required): `scheme` names the cryptography of §4; the only one is
  `paired-hmac-sha256-chacha20`. `pairing` says what the user does to confirm (shown with the
  prompt). `slots`: how many keys the keyboard keeps (default 4).
- **Templates** (`send`, `reply`, `recv`) are the report's bytes, space-separated: a hex byte (`AA`),
  or a field in braces (`{mode}`). A field is one byte unless it says `:le16`, `:le32` (little-endian),
  `:be16`, `:be32`, or a byte count (`{nk:16}`: 16 bytes, as they are). A report is padded with zeros
  to `report_size`. In `send`, a field is filled from the message; in `reply` and `recv`, a hex byte
  must match and a field is read. A field the harness doesn't know (`{len}`) is read and ignored, so
  a reply's length byte can be a field: a reply with an error carries less data.
- **Fields** of major 2: `pair` sends `key` and reads `slot`; `hello` sends `major`, `minor`, `nh`
  and reads `major`, `minor`, `features`, `lease_ms`, `nk`, `nh_echo`; `auth` sends `slot`, `tag` and
  reads `remaining_ms`; `unpair` (optional) sends `slot`, `tag`; `state` sends `ctr`, `mode`, `profile`, `caps`, `take`, `tag` and reads `enc`;
  `key` reads `seq` and `enc`. Every reply reads `status`. The plaintexts of `enc` are §4's.
- **`values`** maps the messages' words to the keyboard's numbers. `mods: "hid"` means the HID
  modifier byte (bit 0 left Control … bit 7 right GUI).
- A reply is a report that matches a `reply` template (and §4); a report that matches `recv` is a
  `key` event, wherever it comes; anything else is ignored.
- A harness **must** open the interface **non-exclusively**, and never block on it: a send is
  asynchronous, with a short timeout, and a renewal that can't go now goes at the next one. (Some HID
  libraries open exclusively by default, hidapi on macOS among them: a tool that does takes the
  channel from the harness, whose lease then runs out.)
- Where the platform delivers a keyboard's input reports unreliably to the input method's own
  process, or where the input method runs in many processes, the harness holds the link in a helper
  process. bada's macOS harness does: an input method is an NSApplication, and there macOS mostly
  doesn't deliver them (its README). So does bada's Windows harness: its text service runs in every
  app, and a keyboard has one link (its README, "bada-tide"). bada's Linux harness doesn't: Fcitx5
  and IBus each hold every text field in one process, which holds the link (its README, "bada-tide").
- **`retry_ms`**: how long to wait after `blocked` before the next `hello` (default 10000).
- **`conflicts`**: §7. Each has an `id`, a `name`, a `reason`, and per platform what identifies it:
  `macos.bundle_id`, `windows.process` (executable file names), `linux.process`.

## 9. The harness's state

A harness that implements bada-tide adds `tide` to `harness` in the published state (§6.7 of the
standard), a list of the keyboards it sees:

```json
"tide": [{"translator": "ikarosu", "state": "held", "version": "2.0", "features": ["keys", "paired", "take"],
          "take": ["Lang1", "Lang2", "KanaMode"], "paired": true, "conflict": null}]
```

`state` is one of `connecting` (a session is being started), `held` (a lease is held), `conflict`
(`conflict` names it), `blocked` (the keyboard answered `blocked`), `unsupported` (no translator's
major is the keyboard's; tried again later), `silent` (no answer; tried again later), `unpaired`
(major 2 and the harness has no key the keyboard knows: pair it, §3), `pairing` (the user is
pairing or erasing) or `error`. `translator` is the one in use, or being tried. `paired` is whether
the harness has a key for a major-2 translator of this keyboard. An empty list: no keyboard matches.
Like the rest of the state, it is read-only and never saved.

## 10. Safety

- A harness sends a keyboard only `hello`, `state`, `auth` and, on the user's action, `pair`,
  `unpair_all` and `unpair`, built from the translator's `send` templates. A translator can't add a message.
- A harness **must** refuse a translator whose `send` templates begin like a known dangerous
  request: PFU's firmware update and settings writes (`AA AA E0`–`E7`, `AA AA 86`, `AA AA 04`,
  `AA AA 07`, `AA AA 08`, `AA AA D0`) and VIA's keymap and bootloader requests (`05`, `07`, `0B`,
  `0C`, `12`, `13` as the first byte of a 32-byte report). The list is the standard's; a later
  version may add to it.
- Tide is **off** unless the user turns it on: a translator is used only when it is in the settings
  folder (§11).
- A request from the command line (§3) is the user's action too: any program of the same user can
  send one. The keyboard's confirmation is what stops a `pair` or an `erase` the user didn't start.
  `forget` asks for none: it can only drop the harness's own key, and the user pairs again. `cancel`
  only keeps a key the harness has.
- A harness never asks for the physical confirmation by itself. If a keyboard asks for one that the
  user didn't start, the user should treat it as suspicious.
- **What major 2 protects.** Another program on the computer can't take the link (it has no K),
  can't forge or replay requests (the tag and the counter) and can't read the keys typed (the
  encryption), even though it sees every report. All keys are symmetric and 256 bits (about 128 bits
  against a quantum computer). **What it doesn't:** a program running as the same user can read K
  where the platform doesn't protect it (§3), and a program that can write to the keyboard can still
  cause `blocked` (the backstop). Major 1 protects nothing of this: any program can take the lease.

## 11. Where translators live

- **In the settings folder**, `tide/<id>.json`. A translator there is on. Removing it turns it off
  (its key stays until **Forget this keyboard**).
- **The keyboard's project** publishes its translator: ikarosu's is in its repository. bada's
  repository holds translators for keyboards it supports itself, in `tide/`, each pinned to a firmware
  version.
- **In the harness**: a harness may ship translators, bada's those of its `tide/`. One is offered,
  never used: while a connected keyboard matches its `match` (§8) and the settings folder has no
  translator with its id, the harness offers to turn it on. The translators for one keyboard are one
  offer, so a keyboard on either major works (§5). Turning it on copies each file to the settings
  folder's `tide/<id>.json`, and from there it is like any other. A keyboard with the same ids that
  runs other firmware matches too: it doesn't answer `hello`, and the link waits (§5).
- A harness sends nothing to a keyboard to find out whether to offer a translator: it reads only
  what the platform lists about the connected devices.
- A translator that doesn't validate is not used, and the harness lists it in `harness.problems`
  (file `tide/<id>.json`).
