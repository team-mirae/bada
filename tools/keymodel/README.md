# keymodel

Builds `engine/data/key-models.bin`: the key models that decide which layout of a profile a run of
keys was meant for (the standard, §7.7; `engine/src/keymodel.rs` has the file format). One model per
stock typing layout, each an n-gram model over the keys pressed when its language is typed on it.

```sh
uv run --with sudachipy --with sudachidict-core tools/keymodel/lists.py   # once: cache/lists.tsv
cargo run --release -p bada-keymodel                                       # writes the file
```

`lists.py` reads the corpora of jis-moonshot and bada ime's caches (`BADA_CORPORA`, `BADA_CACHE`),
read only. The trainer types every item on the stock layout files, checks that each way reads as the
item through the engine's own reading, and caches the typed runs in `cache/runs.bin` (typing takes
about nine minutes; counting and pruning about one). The doc comment at the top of `src/main.rs`
says what is typed how.

Each model has its own order and backoff strength (`MODELS`), chosen on the held-out items:

| Layout | Order | Backoff |
|---|---|---|
| `en-qwerty`, `en-qwerty-us`, `en-dvorak`, `en-colemak` | 6 | 1 |
| `ko-2-set` | 4 | 4 |
| `ko-bada-roman` | 4 | 1 |
| `ja-kana` | 6 | 16 |
| `ja-romaji` | 7 | 16 |

A longer history helps English and Japanese. Korean's held-out words are words the model never saw
(one in 20 of `ko-words.tsv`), and those it reads worse with a longer history: bada roman's whole
words fall from 98.2% to 93% at order 6.

`ko-2-set` is also trained on Shift held too long (`HELD_OVER`): after ㅆ ㄲ ㄸ ㅃ ㅉ ㅒ ㅖ, Shift
still down over the next key (one in 10) or two (one in 100) where it types the same jamo, as in
쓰는 typed fast as `TMsms`; and on every syllable that takes Shift, typed only so (source
`syllables`, 4%), so a rare one (`TIfk`, 쌰라) still looks Korean. English isn't lowercased: a
capital stays evidence for English. The cost is short capitals that are also such keys: `TY` (쑈),
`WB` (쮸), `TLS` (씬).

## Accuracy

Held-out items, by weight, read as their own layout against `en-qwerty`, `ko-2-set`,
`ko-bada-roman`, `ja-kana` and `ja-romaji` of another language. *Whole*: the word as typed, ended.
*Every key*: at each key while it is typed, as the engine weighs a word that may go on.

| Layout | Whole, order 4 at 3.6 MB | Whole, now (16 MB) | Every key, order 4 | Every key, now |
|---|---|---|---|---|
| `en-qwerty` | 99.19 | 99.31 | 81.02 | 80.87 |
| `ko-2-set` | 99.86 | 99.90 | 91.64 | 91.75 |
| `ko-bada-roman` | 97.65 | 98.39 | 84.47 | 85.34 |
| `ja-kana` | 99.07 | 99.13 | 81.62 | 81.69 |
| `ja-romaji` | 98.66 | 99.01 | 81.24 | 81.69 |

Order 4 at 3.6 MB is how bada ime 0.3.1 built its models: `--order all=4 --beta all=1 --size
3600000 --report-only` prints that row again. Order 4 at a larger size changes nothing; a larger
file at the orders above gains a little more (at 100 MB: within 0.03 of these).
