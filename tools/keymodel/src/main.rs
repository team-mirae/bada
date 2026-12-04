//! Builds engine/data/key-models.bin, the key models that rank the layouts of a profile
//! (engine/src/keymodel.rs; the standard, §7.7): for each stock typing layout, an n-gram model over
//! the keys pressed when its language is typed on it.
//!
//! Reads:
//! - tools/keymodel/cache/lists.tsv (tools/keymodel/lists.py): English words and tokens, Japanese
//!   phrases and words as their readings, Korean law words, each with its count; SHARES says how
//!   much of a model each source is;
//! - engine/data/ko-words.tsv: Korean words with their counts;
//! - the stock layout files (engine/layouts), through the engine, and tools/keymodel/spellings.json,
//!   how people spell Korean and kana in letters.
//!
//! Every item is typed from the layout's file, and each way is checked to read as the item through
//! the engine's own reading (`bada::read::read`):
//! - English on en-qwerty, en-qwerty-us, en-dvorak, en-colemak: key by key.
//! - Korean on ko-2-set: syllable by syllable. The first way that composes the word so far, fewest
//!   presses first, has ROBOT of a word's weight; the rest goes to ways drawn for each syllable
//!   from all its ways, a way less likely the more presses and Shift it takes (ㅗ ㅏ for ㅘ). Each
//!   way also with Shift held too long (HELD_OVER): after a press that takes it (ㅆ, ㅒ), still down
//!   for the next press or two where it types the same jamo, as in 쓰는 typed fast as `TMsms`.
//!   And every syllable that takes Shift (ㅆ, ㅒ: `shifted_syllables`) once, only with Shift held
//!   too long, at a small share (SHARES), so a rare one (쌰, 씼) typed so still looks Korean.
//! - Korean on ko-bada-roman: spelled, run together or with the layout's break between syllables:
//!   the one the layout reads as the word has most of the weight.
//! - Korean on both: also with a full stop, comma, question or exclamation mark after the word
//!   (MARKS), on the layout's key for it.
//! - Japanese on ja-kana: kana by kana, a voiced kana as its plain kana and its mark. On ja-romaji:
//!   spelled, Hepburn with most of the weight, the rest to ん as one n before a consonant and to
//!   kunrei spellings (si, ti, tu).
//!
//! Each run of keys is counted between two boundaries, orders 1 to the model's own (MODELS: the
//! order and backoff that read its held-out items best), smoothed Witten–Bell (interpolated, the
//! backoff's share scaled by the model's strength); n-grams the backoff already gives nearly as well
//! are left out, by one threshold on what listing one adds to the likelihood of the counts, set so
//! that the file is SIZE bytes, and the backoff weights are set again so every history's
//! probabilities sum to one.
//!
//! Prints how often each layout's held-out items are read as that layout against the layouts of
//! another language (split `test`, and one Korean word in HELD, left out of a first build made for
//! this): as whole words, and at every key while they are typed. Then writes the models from
//! everything. Deterministic.
//!
//!     cargo run --release -p bada-keymodel [-- --out FILE --size BYTES --order ID=N --beta ID=X --report-only]
//!
//! `--order all=4 --beta all=1` builds the models as bada ime 0.3.1 did, for comparison.

use std::collections::{BTreeMap, HashMap};
use std::sync::Arc;

use bada::keymodel::{ALPHABET, BOUNDARY, KeyModels, MAX_ORDER, history_key, symbol};
use bada::layout::{Layer, Layout, Press, Role, stock};
use bada::read::read;
use bada_compat::Key;
use serde_json::Value;

const A: usize = ALPHABET;

/// The models, with each one's order and backoff strength (the share Witten–Bell gives the shorter
/// history, times this). Chosen on the held-out items: a longer history helps English and Japanese,
/// whose held-out words are mostly words seen in training; Korean's are words never seen, which
/// a long history fits worse.
const MODELS: [(&str, usize, f64); 8] = [
    ("en-qwerty", 6, 1.0),
    ("en-qwerty-us", 6, 1.0),
    ("en-dvorak", 6, 1.0),
    ("en-colemak", 6, 1.0),
    ("ko-2-set", 4, 4.0),
    ("ko-bada-roman", 4, 1.0),
    ("ja-kana", 6, 16.0),
    ("ja-romaji", 7, 16.0),
];
/// The layouts a held-out item is compared against: of these, those of another language.
const PROFILE: [&str; 5] = ["en-qwerty", "ko-2-set", "ko-bada-roman", "ja-kana", "ja-romaji"];
/// The file's size, all models together.
const SIZE: usize = 16_000_000;
/// Each model is trained on this many items' worth of counts, whatever its corpora's sizes: the
/// smoothing gives unseen keys more when a model has seen less.
const MASS: f64 = 2.0e7;
/// One Korean word in HELD is held out of the first build (by a hash of the word).
const HELD: u64 = 20;
/// The engine's KEY_GOES_ON (engine/src/field.rs): a word that goes on after the last key staged.
const GOES_ON: f64 = 0.02;

/// The share of a model's counts each source gets: (language, source, kind, share).
const SHARES: &[(&str, &str, &str, f64)] = &[
    ("en", "tatoeba", "word", 0.34),
    ("en", "tatoeba", "token", 0.06),
    ("en", "leipzig", "word", 0.29),
    ("en", "leipzig", "token", 0.05),
    ("en", "us-law", "word", 0.18),
    ("en", "us-law", "token", 0.03),
    ("en", "list", "word", 0.05),
    ("ja", "tatoeba", "phrase", 0.40),
    ("ja", "tatoeba", "punct", 0.06),
    ("ja", "tatoeba", "word", 0.16),
    ("ja", "law", "phrase", 0.26),
    ("ja", "law", "punct", 0.04),
    ("ja", "law", "word", 0.08),
    ("ko", "words", "word", 0.88),
    ("ko", "law", "word", 0.12),
    ("ko", "syllables", "word", 0.04),
];
/// Korean on ko-2-set: the first way that composes has this much of a word's weight; the rest is
/// shared by the ways drawn for it.
const ROBOT: f64 = 0.6;
/// Ways drawn for a word: more for the commonest words (by rank), whose counts weigh most.
const DRAWN: [(usize, usize); 3] = [(30_000, 6), (300_000, 2), (usize::MAX, 1)];
/// A way to type a syllable is this many times as likely for each press more than the first way
/// takes, and for each press with Shift more.
const LONGER: f64 = 0.4;
const SHIFTED: f64 = 0.6;
/// Korean on ko-bada-roman: the spelling the layout reads as the word, and the other one.
const SPELLINGS: [f64; 2] = [0.92, 0.08];
/// Korean: how often a word is typed with one of these after it, for the MARKED commonest words.
/// The word lists have no punctuation; without it a full stop after a Korean word would look like
/// another language's.
const MARKS: [(char, f64); 4] = [('.', 0.06), (',', 0.04), ('?', 0.01), ('!', 0.005)];
const MARKED: usize = 200_000;
/// Japanese on ja-romaji: (kunrei, one n for ん) and their shares.
const ROMAJI: [((bool, bool), f64); 4] = [((false, false), 0.6), ((false, true), 0.25), ((true, false), 0.05), ((true, true), 0.1)];
/// Spellings of kunrei-shiki that Hepburn spells otherwise.
const KUNREI: &[(&str, &str)] = &[
    ("し", "si"), ("ち", "ti"), ("つ", "tu"), ("ふ", "hu"), ("じ", "zi"), ("しゃ", "sya"), ("しゅ", "syu"), ("しょ", "syo"),
    ("ちゃ", "tya"), ("ちゅ", "tyu"), ("ちょ", "tyo"), ("じゃ", "zya"), ("じゅ", "zyu"), ("じょ", "zyo"),
];

fn root(p: &str) -> String {
    format!("{}/../../{p}", env!("CARGO_MANIFEST_DIR"))
}

/// `f` over the items on every core, the results in order.
fn parallel<I: Sync, T: Send, F: Fn(&I) -> T + Sync>(items: &[I], f: F) -> Vec<T> {
    let threads = std::thread::available_parallelism().map_or(4, |n| n.get());
    let size = items.len().div_ceil(threads).max(1);
    std::thread::scope(|s| {
        let handles: Vec<_> = items.chunks(size).map(|part| s.spawn(|| part.iter().map(&f).collect::<Vec<T>>())).collect();
        handles.into_iter().flat_map(|h| h.join().unwrap()).collect()
    })
}

fn fnv(word: &str) -> u64 {
    word.bytes().fold(0xcbf29ce484222325, |h, b| (h ^ b as u64).wrapping_mul(0x100000001b3))
}

// ---------- layouts ----------

fn layout(id: &str) -> &'static Arc<Layout> {
    stock().iter().find(|l| l.id() == id).unwrap_or_else(|| panic!("no stock layout {id}"))
}

/// The presses that type `text` in one of `roles`, unshifted first.
fn presses(l: &Layout, text: &str, roles: &[Role]) -> Vec<Press> {
    [Layer::Base, Layer::Shift]
        .iter()
        .flat_map(|&layer| Key::ALL.iter().filter(|k| k.is_typing()).map(move |&key| Press { key, layer }))
        .filter(|&p| l.slot(p).is_some_and(|s| s.text == text && roles.contains(&s.role)))
        .collect()
}

fn reads(l: &Layout, plan: &[Press]) -> Option<String> {
    read(l, plan, None).map(|r| r.text)
}

/// Text typed key by key: each character on the first key that types it.
fn spell(l: &Layout, letters: &str) -> Option<Vec<Press>> {
    letters.chars().map(|c| presses(l, &c.to_string(), &[Role::Letter, Role::Text]).first().copied()).collect()
}

// ---------- Korean, composed ----------

const CHO: &str = "ㄱㄲㄴㄷㄸㄹㅁㅂㅃㅅㅆㅇㅈㅉㅊㅋㅌㅍㅎ";
const JUNG: &str = "ㅏㅐㅑㅒㅓㅔㅕㅖㅗㅘㅙㅚㅛㅜㅝㅞㅟㅠㅡㅢㅣ";
const JONG: &str = " ㄱㄲㄳㄴㄵㄶㄷㄹㄺㄻㄼㄽㄾㄿㅀㅁㅂㅄㅅㅆㅇㅈㅊㅋㅌㅍㅎ";
const TENSE: &[(char, char, char)] = &[('ㄲ', 'ㄱ', 'ㄱ'), ('ㄸ', 'ㄷ', 'ㄷ'), ('ㅃ', 'ㅂ', 'ㅂ'), ('ㅆ', 'ㅅ', 'ㅅ'), ('ㅉ', 'ㅈ', 'ㅈ')];

fn jamo(s: char) -> (char, char, Option<char>) {
    let n = s as u32 - 0xAC00;
    let f = JONG.chars().nth((n % 28) as usize).unwrap();
    (CHO.chars().nth((n / 588) as usize).unwrap(), JUNG.chars().nth((n % 588 / 28) as usize).unwrap(), (f != ' ').then_some(f))
}

/// A layout's joins (`hangul.vowels`, `hangul.finals`): (joined, first, second).
fn joins(table: &BTreeMap<String, String>) -> Vec<(char, char, char)> {
    table
        .iter()
        .filter_map(|(pair, joined)| {
            let mut p = pair.chars();
            Some((joined.chars().next()?, p.next()?, p.next()?))
        })
        .collect()
}

/// Ways to type one jamo in a slot: one key, or two that join.
fn slot(l: &Layout, j: char, roles: &[Role], joins: &[(char, char, char)], tense: bool) -> Vec<Vec<Press>> {
    let mut out: Vec<Vec<Press>> = presses(l, &j.to_string(), roles).into_iter().map(|p| vec![p]).collect();
    let pairs = joins.iter().chain(if tense { TENSE } else { &[] }).filter(|t| t.0 == j);
    for &(_, a, b) in pairs {
        for pa in presses(l, &a.to_string(), roles) {
            for pb in presses(l, &b.to_string(), roles) {
                out.push(vec![pa, pb]);
            }
        }
    }
    out
}

/// Every way to type one syllable, fewest presses first.
fn syllable_plans(l: &Layout, s: char) -> Vec<Vec<Press>> {
    let h = l.file.hangul.as_ref().expect("a hangul layout");
    let (i, v, f) = jamo(s);
    let mut inis = slot(l, i, &[Role::Initial, Role::Consonant], &[], h.double_tense);
    if i == 'ㅇ' && h.implied_ieung {
        inis.push(vec![]);
    }
    let vowels = slot(l, v, &[Role::Vowel], &joins(&h.vowels), false);
    let fins = match f {
        None => vec![vec![]],
        Some(f) => slot(l, f, &[Role::Final, Role::Consonant], &joins(&h.finals), h.double_tense),
    };
    let mut out = vec![];
    for a in &inis {
        for b in &vowels {
            for t in &fins {
                out.push([&a[..], b, t].concat());
            }
        }
    }
    let shifts = |p: &Vec<Press>| p.iter().filter(|x| x.layer == Layer::Shift).count();
    out.sort_by_key(|p| (p.len(), shifts(p)));
    out.truncate(48);
    out
}

/// The ways to type one character, and where each one's share ends among them (for drawing one).
struct Ways {
    plans: Vec<Vec<Press>>,
    upto: Vec<f64>,
}

fn ways(l: &Layout, characters: &[char]) -> HashMap<char, Ways> {
    let list = parallel(characters, |&c| {
        let plans: Vec<Vec<Press>> = if ('가'..='힣').contains(&c) {
            syllable_plans(l, c)
        } else {
            let roles = [Role::Consonant, Role::Initial, Role::Final, Role::Vowel];
            presses(l, &c.to_string(), &roles).into_iter().map(|p| vec![p]).collect()
        };
        let shifts = |p: &Vec<Press>| p.iter().filter(|x| x.layer == Layer::Shift).count() as i32;
        let share = |p: &Vec<Press>| LONGER.powi(p.len() as i32 - plans[0].len() as i32) * SHIFTED.powi(shifts(p) - shifts(&plans[0]));
        let total: f64 = plans.iter().map(share).sum();
        let mut sum = 0.0;
        let upto = plans.iter().map(|p| {
            sum += share(p) / total;
            sum
        });
        Ways { upto: upto.collect(), plans }
    });
    characters.iter().copied().zip(list).collect()
}

/// The first way that types the word: syllable by syllable, the first plan that composes it so far.
fn first_plan(l: &Layout, ways: &HashMap<char, Ways>, word: &str) -> Option<Vec<Press>> {
    const BEAM: usize = 4;
    let syl: Vec<char> = word.chars().collect();
    let mut beam: Vec<Vec<Press>> = vec![vec![]];
    for k in 0..syl.len() {
        let want: String = syl[..=k].iter().collect();
        let mut next = vec![];
        'plans: for plan in &ways.get(&syl[k])?.plans {
            for b in &beam {
                let cand = [&b[..], plan].concat();
                if reads(l, &cand).as_deref() == Some(want.as_str()) {
                    next.push(cand);
                    if next.len() >= BEAM {
                        break 'plans;
                    }
                }
            }
        }
        if next.is_empty() {
            return None;
        }
        beam = next;
    }
    beam.into_iter().next()
}

/// A number in 0..1 from `state` (xorshift), for drawing the same ways on every run.
fn random(state: &mut u64) -> f64 {
    *state ^= *state << 13;
    *state ^= *state >> 7;
    *state ^= *state << 17;
    (*state >> 11) as f64 / (1u64 << 53) as f64
}

/// Another way a person may type a word: for each syllable a way drawn by its share that composes
/// the word so far, with no Shift that changes nothing there. After a few draws that don't do: the
/// first way that composes it.
fn drawn_plan(l: &Layout, ways: &HashMap<char, Ways>, word: &str, state: &mut u64) -> Option<Vec<Press>> {
    let syl: Vec<char> = word.chars().collect();
    let mut plan: Vec<Press> = vec![];
    for k in 0..syl.len() {
        let want: String = syl[..=k].iter().collect();
        let w = ways.get(&syl[k])?;
        let composes = |way: &[Press]| Some([&plan[..], way].concat()).filter(|c| reads(l, c).as_deref() == Some(want.as_str()));
        let needless = |way: &Vec<Press>| {
            (0..way.len()).filter(|&i| way[i].layer == Layer::Shift).any(|i| {
                let mut plain = way.clone();
                plain[i].layer = Layer::Base;
                composes(&plain).is_some()
            })
        };
        let with = |way: &Vec<Press>| composes(way).filter(|_| !needless(way));
        let mut next = None;
        for _ in 0..4 {
            let at = random(state);
            let i = w.upto.partition_point(|&u| u <= at).min(w.plans.len().saturating_sub(1));
            next = w.plans.get(i).and_then(with);
            if next.is_some() {
                break;
            }
        }
        plan = next.or_else(|| w.plans.iter().find_map(|way| composes(way)))?;
    }
    Some(plan)
}

/// Shift held too long: after a press that takes Shift (ㅆ, ㄲ, ㄸ, ㅃ, ㅉ, ㅒ, ㅖ), Shift is still
/// down for the next press, or the next two, where it types the same jamo (2-set's ⇧M is ㅡ, as M
/// is): 쓰는 typed fast as `TMsms`. Each press that takes Shift is held over one more press this
/// often, and over two more this often.
const HELD_OVER: [f64; 2] = [0.1, 0.01];
/// At most this many presses of a word are held over; a way with more is left to the way itself.
const HELD_PRESSES: usize = 2;

/// The ways `plan` (which types `word`) is typed with Shift held too long (HELD_OVER), each with its
/// share; the plan itself has the rest. Shift is held over a press only where the whole still reads
/// as the word, so the Shift there changes nothing.
fn held_over(l: &Layout, word: &str, plan: &[Press]) -> Vec<(Vec<Press>, f64)> {
    let idle = |i: usize| {
        let mut p = plan.to_vec();
        p[i].layer = Layer::Shift;
        plan[i].layer == Layer::Base && reads(l, &p).as_deref() == Some(word)
    };
    // For each press that takes Shift: the presses after it that it may be held over, with their share.
    let mut choices: Vec<Vec<(Vec<usize>, f64)>> = vec![];
    for i in (0..plan.len()).filter(|&i| plan[i].layer == Layer::Shift) {
        let mut over = vec![];
        for (n, &share) in HELD_OVER.iter().enumerate() {
            let at = i + 1 + n;
            if at >= plan.len() || !idle(at) {
                break;
            }
            over.push(((i + 1..=at).collect::<Vec<usize>>(), share));
        }
        if !over.is_empty() {
            choices.push(over);
        }
    }
    // Every way to hold over at most HELD_PRESSES of them: the product of each press's chances.
    let mut ways: Vec<(Vec<usize>, f64, usize)> = vec![(vec![], 1.0, 0)];
    for over in &choices {
        let none = 1.0 - over.iter().map(|o| o.1).sum::<f64>();
        let mut next = vec![];
        for (held, share, n) in &ways {
            next.push((held.clone(), share * none, *n));
            if *n < HELD_PRESSES {
                next.extend(over.iter().map(|(at, s)| ([&held[..], at].concat(), share * s, n + 1)));
            }
        }
        ways = next;
    }
    let mut out: Vec<(Vec<Press>, f64)> = vec![];
    for (held, share, _) in ways.into_iter().filter(|w| !w.0.is_empty()) {
        let mut p = plan.to_vec();
        held.iter().for_each(|&i| p[i].layer = Layer::Shift);
        if reads(l, &p).as_deref() == Some(word) {
            out.push((p, share));
        }
    }
    let rest = 1.0 - out.iter().map(|w| w.1).sum::<f64>();
    out.insert(0, (plan.to_vec(), rest));
    out
}

// ---------- spelled: Korean in letters, kana, romaji ----------

/// ko-bada-roman: the word spelled, syllables run together and split by the layout's break.
fn roman_plans(l: &Layout, spelling: &Value, word: &str) -> Option<Vec<Vec<Press>>> {
    let get = |table: &str, j: char| spelling[table][j.to_string()].as_str().map(String::from);
    let mut syls = vec![];
    for s in word.chars() {
        if !('가'..='힣').contains(&s) {
            return None;
        }
        let (i, v, f) = jamo(s);
        let mut x = get("onsets", i)? + &get("vowels", v)?;
        if let Some(f) = f {
            x += &get("codas", f)?;
        }
        syls.push(x);
    }
    let joined = spell(l, &syls.concat())?;
    let mut out = vec![joined];
    let brk = [Layer::Base, Layer::Shift]
        .iter()
        .flat_map(|&layer| Key::ALL.iter().filter(|k| k.is_typing()).map(move |&key| Press { key, layer }))
        .find(|&p| l.slot(p).is_some_and(|s| s.role == Role::Break));
    if let (Some(brk), true) = (brk, syls.len() > 1) {
        let mut broken = vec![];
        for (n, s) in syls.iter().enumerate() {
            if n > 0 {
                broken.push(brk);
            }
            broken.extend(spell(l, s)?);
        }
        out.push(broken);
    }
    Some(out)
}

/// ja-kana: each kana on its key, a voiced one as its plain kana and its mark.
fn kana_plan(l: &Layout, reading: &str) -> Option<Vec<Press>> {
    let marks = &l.file.kana.as_ref()?.marks;
    let mut out = vec![];
    for c in reading.chars() {
        let c = c.to_string();
        if let Some(p) = presses(l, &c, &[Role::Kana, Role::Text]).first() {
            out.push(*p);
            continue;
        }
        let (mark, base) = marks.iter().find_map(|(m, t)| t.iter().find(|(_, v)| **v == c).map(|(b, _)| (m, b)))?;
        out.push(*presses(l, base, &[Role::Kana]).first()?);
        out.push(*presses(l, mark, &[Role::Mark]).first()?);
    }
    Some(out)
}

/// ja-romaji: the reading spelled, two kana at once where the spelling has them; っ doubles the next
/// consonant; ん is nn, or n' before a vowel, y or n; 、 and 。 are the comma and the full stop.
/// `kunrei`: its spellings where they differ. `one_n`: ん as one n wherever the next letter lets it
/// be read so.
fn romaji_plan(l: &Layout, t: &Value, reading: &str, (kunrei, one_n): (bool, bool)) -> Option<Vec<Press>> {
    let spelled = |kana: &str| {
        let other = KUNREI.iter().find(|k| kunrei && k.0 == kana).map(|k| k.1.to_string());
        other.or_else(|| t[kana].as_str().map(String::from))
    };
    let kana: Vec<char> = reading.chars().collect();
    let mut letters = String::new();
    let mut i = 0;
    let mut sokuon = false;
    while i < kana.len() {
        if kana[i] == '、' || kana[i] == '。' {
            letters.push(if kana[i] == '、' { ',' } else { '.' });
            i += 1;
            continue;
        }
        if kana[i] == 'っ' {
            if sokuon {
                letters += t["っ"].as_str()?;
            }
            sokuon = true;
            i += 1;
            continue;
        }
        let two: String = kana[i..(i + 2).min(kana.len())].iter().collect();
        let (mut r, n) = match spelled(&two) {
            Some(r) if two.chars().count() == 2 => (r, 2),
            _ => (spelled(&kana[i].to_string())?, 1),
        };
        if kana[i] == 'ん' {
            let next = kana.get(i + 1).and_then(|k| spelled(&k.to_string())).and_then(|s| s.chars().next());
            if next.is_some_and(|c| "aiueoy".contains(c) || (c == 'n' && !one_n)) {
                r = t["ん'"].as_str()?.to_string();
            } else if one_n {
                r = "n".to_string();
            }
        }
        if sokuon {
            let first = r.chars().next()?;
            if "aiueon".contains(first) {
                letters += t["っ"].as_str()?;
            } else {
                letters.push(first);
            }
            sokuon = false;
        }
        letters += &r;
        i += n;
    }
    if sokuon {
        letters += t["っ"].as_str()?;
    }
    // The comma, the full stop and the minus may type 、 。 ー themselves.
    let kana = |c: char| match c {
        ',' => "、",
        '.' => "。",
        '-' => "ー",
        _ => "",
    };
    let roles = [Role::Letter, Role::Text, Role::Kana];
    letters.chars().map(|c| presses(l, &c.to_string(), &roles).first().or(presses(l, kana(c), &roles).first()).copied()).collect()
}

// ---------- what is typed ----------

/// A listed item: (language, source, kind), held out or not, the text and its count.
struct Item {
    group: (String, String, String),
    test: bool,
    text: String,
    count: f64,
}

/// One run of keys for one model: an item typed one way, with that way's part of the item's weight
/// (then, weighed, its weight).
struct Run {
    item: usize,
    model: usize,
    symbols: Vec<u8>,
    weight: f64,
    test: bool,
}

fn items() -> Vec<Item> {
    let path = root("tools/keymodel/cache/lists.tsv");
    let lists = std::fs::read_to_string(&path).unwrap_or_else(|_| panic!("{path}: run tools/keymodel/lists.py"));
    let mut out = vec![];
    for line in lists.lines() {
        let f: Vec<&str> = line.split('\t').collect();
        let [lang, source, kind, split, text, n] = f[..] else { continue };
        out.push(Item { group: (lang.into(), source.into(), kind.into()), test: split == "test", text: text.into(), count: n.parse().unwrap() });
    }
    let words = std::fs::read_to_string(root("engine/data/ko-words.tsv")).unwrap();
    for line in words.lines().filter(|l| !l.starts_with('#')) {
        let Some((word, n)) = line.split_once('\t') else { continue };
        let test = fnv(word) % HELD == 0;
        out.push(Item { group: ("ko".into(), "words".into(), "word".into()), test, text: word.into(), count: n.trim().parse().unwrap() });
    }
    out.extend(shifted_syllables().map(|s| Item { group: ("ko".into(), "syllables".into(), "word".into()), test: false, text: s.into(), count: 1.0 }));
    out
}

/// Every syllable that takes Shift on 2-set (a tense onset, ㅒ or ㅖ), once each, for ko-2-set alone,
/// and only with Shift held too long after it (HELD_OVER). Most are rare in words (쌰, 씼), and
/// without them a Shift held over their vowel would look like no Korean at all; typed as they are,
/// they would make rare syllables look common (`TP` as 쎼).
fn shifted_syllables() -> impl Iterator<Item = char> {
    ('가'..='힣').filter(|&s| {
        let (i, v, _) = jamo(s);
        "ㄲㄸㅃㅆㅉ".contains(i) || "ㅒㅖ".contains(v)
    })
}

fn model(id: &str) -> usize {
    MODELS.iter().position(|m| m.0 == id).unwrap()
}

/// Every item typed on the layouts of its language: the runs of keys, each with its part of the
/// item's weight. Also counts the ways that didn't read as the item, which are left out.
fn runs(items: &[Item]) -> Vec<Run> {
    let spellings: Value = serde_json::from_str(&std::fs::read_to_string(root("tools/keymodel/spellings.json")).unwrap()).unwrap();
    let english: Vec<&str> = MODELS.iter().map(|m| m.0).filter(|id| layout(id).file.lang == "en").collect();
    let (two_set, roman, kana, romaji) = (layout("ko-2-set"), layout("ko-bada-roman"), layout("ja-kana"), layout("ja-romaji"));
    // Korean words by rank: the commonest are drawn more ways.
    let mut korean: Vec<(&str, f64)> = items.iter().filter(|i| i.group.0 == "ko").map(|i| (i.text.as_str(), i.count)).collect();
    korean.sort_by(|a, b| b.1.total_cmp(&a.1).then(a.0.cmp(b.0)));
    let rank: HashMap<&str, usize> = korean.iter().enumerate().rev().map(|(n, w)| (w.0, n)).collect();
    let mut characters: Vec<char> = korean.iter().flat_map(|w| w.0.chars()).collect();
    characters.sort_unstable();
    characters.dedup();
    let composer = ways(two_set, &characters);
    // Each Korean layout's key for each of MARKS, where 가 and the mark read as 가 and the mark.
    let mark_keys = |l: &Layout, ga: Option<Vec<Press>>| -> Vec<(Press, f64)> {
        MARKS
            .iter()
            .filter_map(|&(mark, share)| {
                let ga = ga.as_ref()?;
                let p = presses(l, &mark.to_string(), &[Role::Text]).into_iter().find(|&p| reads(l, &[&ga[..], &[p]].concat()) == Some(format!("가{mark}")))?;
                Some((p, share))
            })
            .collect()
    };
    let two_set_marks = mark_keys(two_set, first_plan(two_set, &composer, "가"));
    let roman_marks = mark_keys(roman, roman_plans(roman, &spellings["ko-bada-roman"], "가").and_then(|p| p.into_iter().next()));
    eprintln!("marks: ko-2-set {}, ko-bada-roman {}", two_set_marks.len(), roman_marks.len());
    let failed = std::sync::Mutex::new(BTreeMap::<&str, usize>::new());
    let fail = |id: &'static str| *failed.lock().unwrap().entry(id).or_default() += 1;
    let typed: Vec<Vec<Run>> = parallel(&(0..items.len()).collect::<Vec<_>>(), |&n| {
        let item = &items[n];
        let mut out: Vec<Run> = vec![];
        // The same keys twice for one model are one run.
        let mut add = |id: &str, presses: Option<Vec<Press>>, part: f64| {
            let symbols: Option<Vec<u8>> = presses.as_deref().and_then(|p| p.iter().map(|&p| symbol(p)).collect());
            let Some(symbols) = symbols.filter(|s| !s.is_empty()) else { return };
            let m = model(id);
            match out.iter_mut().find(|r| r.model == m && r.symbols == symbols) {
                Some(run) => run.weight += part,
                None => out.push(Run { item: n, model: m, symbols, weight: part, test: item.test }),
            }
        };
        match item.group.0.as_str() {
            "en" => {
                for &id in &english {
                    let l = layout(id);
                    let plan = spell(l, &item.text).filter(|p| reads(l, p).as_deref() == Some(item.text.as_str()));
                    if plan.is_none() {
                        fail("english");
                    }
                    add(id, plan, 1.0);
                }
            }
            "ja" => {
                let plan = kana_plan(kana, &item.text).filter(|p| reads(kana, p).as_deref() == Some(item.text.as_str()));
                if plan.is_none() {
                    fail("ja-kana");
                }
                add("ja-kana", plan, 1.0);
                let t = &spellings["ja-romaji"];
                let hepburn = romaji_plan(romaji, t, &item.text, ROMAJI[0].0).filter(|p| reads(romaji, p).as_deref() == Some(item.text.as_str()));
                if hepburn.is_none() {
                    fail("ja-romaji");
                    return out;
                }
                for (style, share) in ROMAJI {
                    let plan = romaji_plan(romaji, t, &item.text, style).filter(|p| reads(romaji, p).as_deref() == Some(item.text.as_str()));
                    add("ja-romaji", plan.or_else(|| hepburn.clone()), share);
                }
            }
            _ => {
                // A listed syllable is typed on ko-2-set alone, as the rarest word.
                let syllable = item.group.1 == "syllables";
                let rank = if syllable { usize::MAX - 1 } else { rank[item.text.as_str()] };
                match first_plan(two_set, &composer, &item.text) {
                    None => fail("ko-2-set"),
                    Some(first) => {
                        let drawn = DRAWN.iter().find(|d| rank < d.0).map_or(1, |d| d.1);
                        let mut state = fnv(&item.text) ^ 0x9E3779B97F4A7C15 | 1;
                        // Each way also with Shift held too long, which has part of its weight.
                        // The marks go after the first way.
                        let mut ways = vec![];
                        for _ in 0..drawn {
                            let plan = drawn_plan(two_set, &composer, &item.text, &mut state).unwrap_or_else(|| first.clone());
                            ways.push((plan, (1.0 - ROBOT) / drawn as f64, false));
                        }
                        ways.push((first, ROBOT, true));
                        for (plan, part, marked) in ways {
                            // A listed syllable only so: as itself, it is as rare as its words make it.
                            for (held, share) in held_over(two_set, &item.text, &plan).into_iter().skip(syllable as usize) {
                                for &(mark, s) in two_set_marks.iter().filter(|_| marked && rank < MARKED) {
                                    add("ko-2-set", Some([&held[..], &[mark]].concat()), s * share);
                                }
                                add("ko-2-set", Some(held), part * share);
                            }
                        }
                    }
                }
                if syllable {
                    return out;
                }
                let Some(plans) = roman_plans(roman, &spellings["ko-bada-roman"], &item.text) else {
                    fail("ko-bada-roman");
                    return out;
                };
                // The spelling the layout reads as the word, else one it offers the word for.
                let readings: Vec<_> = plans.iter().map(|p| read(roman, p, None)).collect();
                let best = readings.iter().position(|r| r.as_ref().is_some_and(|r| r.text == item.text));
                let best = best.or_else(|| readings.iter().position(|r| r.as_ref().is_some_and(|r| r.others.contains(&item.text))));
                // Long compounds the layout reads otherwise (사넙… for 산업…) are still typed so.
                let best = best.unwrap_or_else(|| {
                    fail("ko-bada-roman read otherwise, kept");
                    0
                });
                for &(mark, share) in roman_marks.iter().filter(|_| rank < MARKED) {
                    add("ko-bada-roman", Some([&plans[best][..], &[mark]].concat()), share);
                }
                for (n, plan) in plans.into_iter().enumerate() {
                    add("ko-bada-roman", Some(plan), SPELLINGS[(n != best) as usize]);
                }
            }
        }
        out
    });
    eprintln!("items no way reads as: {:?}", failed.into_inner().unwrap());
    typed.into_iter().flatten().collect()
}

/// The runs, from tools/keymodel/cache/runs.bin when it was typed from the same inputs (typing
/// takes minutes); else typed, and cached when `save`.
fn cached_runs(items: &[Item], save: bool) -> Vec<Run> {
    let mut inputs = vec![std::fs::read(root("tools/keymodel/cache/lists.tsv")).unwrap()];
    inputs.push(std::fs::read(root("engine/data/ko-words.tsv")).unwrap());
    inputs.push(std::fs::read(root("tools/keymodel/spellings.json")).unwrap());
    // This file's typing part (the constants above it include the size and the orders: not hashed).
    let code = std::fs::read_to_string(root("tools/keymodel/src/main.rs")).unwrap();
    let typing = code.find("// ---------- layouts").unwrap()..code.find("// ---------- counting").unwrap();
    inputs.push(code.as_bytes()[typing].to_vec());
    for l in stock() {
        inputs.push(serde_json::to_vec(&l.file).unwrap());
    }
    let hash = inputs.iter().fold(0xcbf29ce484222325u64, |h, f| f.iter().fold(h, |h, &b| (h ^ b as u64).wrapping_mul(0x100000001b3)));
    let path = root("tools/keymodel/cache/runs.bin");
    if let Ok(b) = std::fs::read(&path) {
        if b.len() >= 8 && u64::from_le_bytes(b[..8].try_into().unwrap()) == hash {
            let (mut i, mut out) = (8, vec![]);
            while i < b.len() {
                let n = u16::from_le_bytes([b[i + 14], b[i + 15]]) as usize;
                out.push(Run {
                    model: b[i] as usize,
                    test: b[i + 1] == 1,
                    item: u32::from_le_bytes(b[i + 2..i + 6].try_into().unwrap()) as usize,
                    weight: f64::from_le_bytes(b[i + 6..i + 14].try_into().unwrap()),
                    symbols: b[i + 16..i + 16 + n].to_vec(),
                });
                i += 16 + n;
            }
            eprintln!("runs from {path}");
            return out;
        }
    }
    let runs = runs(items);
    if save {
        let mut b = hash.to_le_bytes().to_vec();
        for r in &runs {
            b.extend([r.model as u8, r.test as u8]);
            b.extend((r.item as u32).to_le_bytes());
            b.extend(r.weight.to_le_bytes());
            b.extend((r.symbols.len() as u16).to_le_bytes());
            b.extend(&r.symbols);
        }
        std::fs::write(&path, b).unwrap();
    }
    runs
}

/// Each item's weight: its count's share of its source's part of the mass (the held-out items
/// weighed as the others, by the totals without them).
fn weights(items: &[Item]) -> Vec<f64> {
    let mut totals: HashMap<&(String, String, String), f64> = HashMap::new();
    for i in items.iter().filter(|i| !i.test) {
        *totals.entry(&i.group).or_default() += i.count;
    }
    items
        .iter()
        .map(|item| {
            let (lang, source, kind) = (item.group.0.as_str(), item.group.1.as_str(), item.group.2.as_str());
            let share = SHARES.iter().find(|s| (s.0, s.1, s.2) == (lang, source, kind)).map_or(0.0, |s| s.3);
            item.count * share * MASS / totals.get(&item.group).copied().unwrap_or(1.0)
        })
        .collect()
}

// ---------- counting and smoothing ----------

/// One history's continuations: (symbol, count), ascending.
type Continuations = Vec<(u8, f64)>;

/// The counts of one model: per n-gram length, each history's continuations.
struct Counts {
    unigrams: Vec<f64>,
    /// `levels[n]`: histories of n + 1 symbols.
    levels: Vec<BTreeMap<u64, Continuations>>,
}

fn count(runs: &[Run], model: usize, order: usize, with_test: bool) -> Counts {
    let mut unigrams = vec![0.0; A];
    let mut maps: Vec<HashMap<(u64, u8), f64>> = vec![HashMap::new(); order - 1];
    for run in runs.iter().filter(|r| r.model == model && (with_test || !r.test)) {
        let mut seq = vec![BOUNDARY];
        seq.extend_from_slice(&run.symbols);
        seq.push(BOUNDARY);
        for i in 1..seq.len() {
            unigrams[seq[i] as usize] += run.weight;
            for n in 1..order.min(i + 1) {
                *maps[n - 1].entry((history_key(&seq[i - n..i]), seq[i])).or_default() += run.weight;
            }
        }
    }
    let levels = maps
        .into_iter()
        .map(|m| {
            let mut level: BTreeMap<u64, Continuations> = BTreeMap::new();
            for ((h, s), c) in m {
                level.entry(h).or_default().push((s, c));
            }
            level.values_mut().for_each(|v| v.sort_by_key(|x| x.0));
            level
        })
        .collect();
    Counts { unigrams, levels }
}

fn digits(mut key: u64, n: usize) -> Vec<u8> {
    let mut out = vec![0u8; n];
    for d in out.iter_mut().rev() {
        *d = (key % A as u64) as u8;
        key /= A as u64;
    }
    out
}

/// A history's listed continuations: (symbol, probability, gain). The gain is what listing the
/// n-gram adds to the likelihood of the counts, in bits per item of MASS.
type Listed = Vec<(u8, f64, f64)>;

/// A model as probabilities: each listed n-gram's, and each history's backoff weight.
struct Smoothed {
    unigrams: Vec<f64>,
    /// Per level, history → (backoff weight, its listed continuations).
    levels: Vec<BTreeMap<u64, (f64, Listed)>>,
}

impl Smoothed {
    /// P(next | history) from the listed n-grams and the backoff weights, as the engine reads them.
    fn probability(&self, history: &[u8], next: u8) -> f64 {
        let mut weight = 1.0;
        for start in 0..history.len() {
            let h = &history[start..];
            let Some((backoff, list)) = self.levels[h.len() - 1].get(&history_key(h)) else { continue };
            if let Ok(i) = list.binary_search_by_key(&next, |x| x.0) {
                return weight * list[i].1;
            }
            weight *= backoff;
        }
        weight * self.unigrams[next as usize]
    }
}

/// Witten–Bell, interpolated: P(w | h) = (c(h w) + βT(h) P(w | h')) / (N(h) + βT(h)), with T the
/// number of different symbols seen after h and β the model's backoff strength.
fn smooth(counts: &Counts, beta: f64) -> Smoothed {
    let total: f64 = counts.unigrams.iter().sum();
    let types = counts.unigrams.iter().filter(|&&c| c > 0.0).count() as f64;
    let unigrams: Vec<f64> = counts.unigrams.iter().map(|&c| (c + types / A as f64) / (total + types)).collect();
    let mut model = Smoothed { unigrams, levels: vec![] };
    for (n, level) in counts.levels.iter().enumerate() {
        let mut out = BTreeMap::new();
        for (&key, list) in level {
            let h = digits(key, n + 1);
            let seen: f64 = list.iter().map(|x| x.1).sum();
            let types = beta * list.len() as f64;
            let backoff = types / (seen + types);
            let listed = list
                .iter()
                .map(|&(s, c)| {
                    let lower = model.probability(&h[1..], s);
                    let p = (c + types * lower) / (seen + types);
                    (s, p, c / MASS * (p / (backoff * lower)).log2())
                })
                .collect();
            out.insert(key, (backoff, listed));
        }
        model.levels.push(out);
    }
    model
}

/// A history's n-grams worth listing at `threshold`: those whose gain reaches it, if together they
/// are worth the history too (it takes the room of five n-grams).
fn kept(list: &Listed, threshold: f64) -> Listed {
    let kept: Listed = list.iter().copied().filter(|x| x.2 >= threshold).collect();
    if kept.iter().map(|x| x.2).sum::<f64>() < threshold * (5 + kept.len()) as f64 { vec![] } else { kept }
}

/// The model with the n-grams of gain under `threshold` left out, and each history's backoff
/// weight set again so its probabilities sum to one.
fn prune(full: &Smoothed, threshold: f64) -> Smoothed {
    let mut model = Smoothed { unigrams: full.unigrams.clone(), levels: vec![] };
    for (n, level) in full.levels.iter().enumerate() {
        let mut out = BTreeMap::new();
        for (&key, (_, list)) in level {
            let kept = kept(list, threshold);
            if kept.is_empty() {
                continue;
            }
            let h = digits(key, n + 1);
            let listed: f64 = kept.iter().map(|x| x.1).sum();
            let lower: f64 = kept.iter().map(|x| model.probability(&h[1..], x.0)).sum();
            let backoff = ((1.0 - listed) / (1.0 - lower).max(1e-12)).clamp(1e-9, 1.0);
            out.insert(key, (backoff, kept));
        }
        model.levels.push(out);
    }
    model
}

/// The bytes a model's tables take pruned at `threshold` (as `tables` writes them).
fn size(full: &Smoothed, threshold: f64) -> usize {
    let level = |level: &BTreeMap<u64, (f64, Listed)>| -> usize {
        8 + level.values().map(|v| kept(&v.1, threshold).len()).filter(|&n| n > 0).map(|n| 10 + 2 * n).sum::<usize>()
    };
    A + full.levels.iter().map(level).sum::<usize>()
}

fn byte(p: f64) -> u8 {
    (-16.0 * p.log2()).round().clamp(0.0, 255.0) as u8
}

/// One model's tables (engine/src/keymodel.rs has the format).
fn tables(model: &Smoothed) -> Vec<u8> {
    let mut out: Vec<u8> = model.unigrams.iter().map(|&p| byte(p)).collect();
    for level in &model.levels {
        let continuations: usize = level.values().map(|v| v.1.len()).sum();
        out.extend((level.len() as u32).to_le_bytes());
        out.extend((continuations as u32).to_le_bytes());
        level.keys().for_each(|k| out.extend(k.to_le_bytes()));
        out.extend(level.values().map(|v| byte(v.0)));
        out.extend(level.values().map(|v| v.1.len() as u8));
        out.extend(level.values().flat_map(|v| v.1.iter().map(|x| x.0)));
        out.extend(level.values().flat_map(|v| v.1.iter().map(|x| byte(x.1))));
    }
    out
}

fn header(ids: &[&str]) -> usize {
    16 + ids.iter().map(|id| id.len() + 6).sum::<usize>()
}

fn file(ids: &[&str], models: &[Smoothed]) -> Vec<u8> {
    let tables: Vec<Vec<u8>> = models.iter().map(tables).collect();
    let mut out = b"BKM2".to_vec();
    for v in [2u32, A as u32, models.len() as u32] {
        out.extend(v.to_le_bytes());
    }
    for ((id, m), t) in ids.iter().zip(models).zip(&tables) {
        out.push(id.len() as u8);
        out.extend(id.as_bytes());
        out.push(m.levels.len() as u8 + 1);
        out.extend((t.len() as u32).to_le_bytes());
    }
    tables.iter().for_each(|t| out.extend(t));
    out
}

/// The models pruned with one threshold for all, the lowest that keeps the file within `bytes`.
fn fit(ids: &[&str], full: &[Smoothed], bytes: usize) -> (Vec<Smoothed>, f64) {
    let total = |t: f64| header(ids) + parallel(full, |m| size(m, t)).iter().sum::<usize>();
    let (mut low, mut high) = (0.0f64, 1e-3f64);
    if total(low) > bytes {
        while high / low.max(1e-30) > 1.01 {
            let mid = if low == 0.0 { high * 1e-3 } else { (low * high).sqrt() };
            if total(mid) <= bytes {
                high = mid
            } else {
                low = mid
            }
            if mid < 1e-30 {
                break;
            }
        }
        low = high;
    }
    (parallel(full, |m| prune(m, low)), low)
}

// ---------- the report ----------

/// How the held-out runs of each model are read against the PROFILE's layouts of another language:
/// the share (by weight) its own model explains better than all of them as a whole word, and at
/// each key as it is typed (as the engine weighs a word that may go on).
fn held_out(models: &KeyModels, runs: &[Run]) {
    let lang = |id: &str| layout(id).file.lang.clone();
    let rows = parallel(&(0..MODELS.len()).collect::<Vec<_>>(), |&m| {
        let id = MODELS[m].0;
        let others: Vec<&str> = PROFILE.iter().copied().filter(|o| lang(o) != lang(id)).collect();
        let (mut whole, mut keys, mut early, mut total, mut early_total, mut bits, mut pressed) = (0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
        for run in runs.iter().filter(|r| r.test && r.model == m) {
            let n = run.symbols.len();
            let score = |id: &str, k: usize, ends: bool| {
                let (keys, end) = models.score(id, &run.symbols[..k]).unwrap();
                if ends { keys + end } else { keys + (end.exp() * (1.0 - GOES_ON) + GOES_ON).ln() }
            };
            let wins = |k: usize, ends: bool| {
                let own = score(id, k, ends);
                others.iter().all(|o| own > score(o, k, ends))
            };
            whole += run.weight * wins(n, true) as u8 as f64;
            for k in 1..=n {
                let won = wins(k, false) as u8 as f64;
                keys += run.weight / n as f64 * won;
                if k <= 3 {
                    early += run.weight / n.min(3) as f64 * won;
                }
            }
            total += run.weight;
            early_total += run.weight;
            bits -= run.weight * score(id, n, true) / std::f64::consts::LN_2;
            pressed += run.weight * (n + 1) as f64;
        }
        (id, 100.0 * whole / total, 100.0 * keys / total, 100.0 * early / early_total, bits / pressed)
    });
    eprintln!("held out, read as its own layout against those of another language (% of weight):");
    eprintln!("{:>14}{:>9}{:>12}{:>12}{:>10}", "", "whole", "every key", "keys 1-3", "bits/key");
    for (id, whole, keys, early, bits) in rows {
        eprintln!("{id:>14}{whole:>9.3}{keys:>12.3}{early:>12.3}{bits:>10.3}");
    }
}

fn main() {
    let started = std::time::Instant::now();
    let args: Vec<String> = std::env::args().collect();
    let flag = |name: &str| args.iter().position(|a| a == name).and_then(|i| args.get(i + 1).cloned());
    let per = |name: &str| -> Vec<(String, String)> {
        args.windows(2).filter(|w| w[0] == name).filter_map(|w| w[1].split_once('=')).map(|(a, b)| (a.to_string(), b.to_string())).collect()
    };
    let setting = |name: &str, id: &str| per(name).into_iter().rev().find(|(k, _)| k == id || k == "all").map(|(_, v)| v);
    let out = flag("--out").unwrap_or_else(|| root("engine/data/key-models.bin"));
    let bytes: usize = flag("--size").map_or(SIZE, |s| s.parse().unwrap());
    let report_only = args.iter().any(|a| a == "--report-only");
    let ids: Vec<&str> = MODELS.iter().map(|m| m.0).collect();
    let orders: Vec<usize> = MODELS.iter().map(|m| setting("--order", m.0).map_or(m.1, |v| v.parse().unwrap())).collect();
    let betas: Vec<f64> = MODELS.iter().map(|m| setting("--beta", m.0).map_or(m.2, |v| v.parse().unwrap())).collect();
    assert!(orders.iter().all(|o| (1..=MAX_ORDER).contains(o)), "an order is 1 to {MAX_ORDER}");
    eprintln!("orders {orders:?}, backoff strengths {betas:?}, {bytes} bytes");

    let mut items = items();
    if let Some(lang) = flag("--only") {
        items.retain(|i| i.group.0 == lang);
    }
    let mut runs = cached_runs(&items, flag("--only").is_none());
    let weights = weights(&items);
    runs.iter_mut().for_each(|r| r.weight *= weights[r.item]);
    runs.retain(|r| r.weight > 0.0);
    eprintln!("{} items typed as {} runs of keys ({:.0} s)", items.len(), runs.len(), started.elapsed().as_secs_f64());

    // Without the held-out items first, for the report; then with everything, for the file.
    for with_test in [false, true] {
        if with_test && report_only {
            break;
        }
        let full: Vec<Smoothed> = parallel(&(0..MODELS.len()).collect::<Vec<_>>(), |&m| smooth(&count(&runs, m, orders[m], with_test), betas[m]));
        let (models, threshold) = fit(&ids, &full, bytes);
        let written = file(&ids, &models);
        let parsed = KeyModels::parse(&written).expect("the file parses");
        if !with_test {
            held_out(&parsed, &runs);
            continue;
        }
        for ((id, f), m) in ids.iter().zip(&full).zip(&models) {
            let n = |s: &Smoothed| s.levels.iter().map(|l| l.values().map(|v| v.1.len()).sum::<usize>()).collect::<Vec<_>>();
            eprintln!("{id:>14}: n-grams {:?} of {:?}, {} bytes", n(m), n(f), tables(m).len());
        }
        std::fs::write(&out, &written).unwrap();
        eprintln!("{out}: {} bytes (threshold {threshold:.3e} bits per item), {:.0} s", written.len(), started.elapsed().as_secs_f64());
    }
}
