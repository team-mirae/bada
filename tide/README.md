# bada-tide translators

Translators ([bada-tide](../docs/bada-tide-v2.md) §8) for keyboards bada supports itself, each pinned to
the firmware it was written for. The Mac app ships them, off: when a keyboard one matches is
connected, it offers to turn it on, which copies it to the settings folder's `tide/` (§11).
Copying one there by hand turns it on too.

| File | Keyboard | Firmware |
|---|---|---|
| `dmk-hhkb-hybrid.json` | HHKB Professional HYBRID (Type-S), ANSI or JIS | dmk built with `HHKB_TIDE=1`, team-mirae/dmk `a1c4868a` (`feat/hhkb-pfu-channel`) |
| `ikarosu.json` | HHKB Professional HYBRID Type-S, JIS | tide v2 (paired): team-mirae/ikarosu `8082dae` and later (main build, `IKAROSU_TIDE`); its own copy is ikarosu's `tide/ikarosu.json` |
| `ikarosu-v1.json` | HHKB Professional HYBRID Type-S, JIS | tide v1: team-mirae/ikarosu `667d968c` up to `8082dae` (main build, `IKAROSU_TIDE`) |

Both ikarosu translators can be on at once: the harness tries v2 first and falls back to v1 (§5),
so a keyboard keeps working while its firmware moves to v2. v2 needs pairing (§3).

A keyboard project may publish its own translator instead.
