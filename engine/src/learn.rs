//! Learning from the user's choices (the standard, §8.4): counts per profile and layout of the
//! choices made between rows of different layouts, and the weight they make. Only the weights:
//! nothing here adds, removes or ranks a word. Stored as `bada-learned/1`: counts, nothing else.

use std::collections::BTreeMap;

use bada_compat::Problem;
use serde::{Deserialize, Serialize};
use serde_json::Value;

pub const FORMAT: &str = "bada-learned/1";
/// The pseudo-counts and the rate they start at.
const PRIOR: f64 = 100.0;
const RATE: f64 = 5.0;
/// How far the log-odds move the weight, and the weight's bounds.
const GAIN: f64 = 0.035;
pub const MIN: f64 = 0.9;
pub const MAX: f64 = 1.1;
/// A profile's counts halve every so many choices.
const HALF_LIFE: f64 = 400.0;
/// What Backspace right after a choice of the top row takes back.
const REGRET: f64 = 0.5;
/// No count grows past this, whatever a file says.
const MAX_COUNT: f64 = 1e6;

#[derive(Clone, Copy, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Counts {
    pub top: f64,
    pub passed: f64,
    pub below: f64,
    pub chosen: f64,
}

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct ProfileCounts {
    pub choices: f64,
    pub layouts: BTreeMap<String, Counts>,
}

#[derive(Clone, Debug, Default, PartialEq, Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct File {
    format: String,
    profiles: BTreeMap<String, ProfileCounts>,
}

/// What a session has learned.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct Learned {
    profiles: BTreeMap<String, ProfileCounts>,
}

fn logit(p: f64) -> f64 {
    (p / (1.0 - p)).ln()
}

fn count_ok(c: f64) -> bool {
    c.is_finite() && (0.0..=MAX_COUNT).contains(&c)
}

impl Learned {
    pub fn parse(value: &Value) -> Result<Learned, Vec<Problem>> {
        let file: File = serde_json::from_value(value.clone()).map_err(|e| {
            let message = e.to_string();
            let code = if message.starts_with("unknown field") { "unknown-field" } else { "bad-value" };
            vec![Problem::error("", code, message)]
        })?;
        if file.format != FORMAT {
            return Err(vec![Problem::error("format", "bad-format", format!("not {FORMAT}"))]);
        }
        for (id, p) in &file.profiles {
            let bad = !count_ok(p.choices)
                || p.layouts.values().any(|c| ![c.top, c.passed, c.below, c.chosen].into_iter().all(count_ok));
            if bad {
                return Err(vec![Problem::error(&format!("profiles.{id}"), "bad-value", "a count is 0 to 1000000")]);
            }
        }
        Ok(Learned { profiles: file.profiles })
    }

    pub fn to_value(&self) -> Value {
        serde_json::to_value(File { format: FORMAT.into(), profiles: self.profiles.clone() }).unwrap_or_default()
    }

    /// The learned weight of a layout in a profile: 1 with nothing learned.
    pub fn weight(&self, profile: &str, layout: &str) -> f64 {
        let Some(c) = self.profiles.get(profile).and_then(|p| p.layouts.get(layout)) else { return 1.0 };
        let up = (c.chosen.min(c.below) + RATE) / (c.below + PRIOR);
        let down = (c.passed.min(c.top) + RATE) / (c.top + PRIOR);
        (GAIN * (logit(up) - logit(down))).exp().clamp(MIN, MAX)
    }

    /// A choice in `profile` between the rows of `shown`, the layouts of the menu in order (the
    /// first is the top row's, each once): the row of `chosen` was committed.
    pub fn choice(&mut self, profile: &str, shown: &[String], chosen: &str) {
        if shown.len() < 2 || !shown.iter().any(|l| l == chosen) {
            return;
        }
        let p = self.profiles.entry(profile.to_string()).or_default();
        p.choices += 1.0;
        for (i, layout) in shown.iter().enumerate() {
            let c = p.layouts.entry(layout.clone()).or_default();
            if i == 0 {
                c.top += 1.0;
                if layout != chosen {
                    c.passed += 1.0;
                }
            } else {
                c.below += 1.0;
                if layout == chosen {
                    c.chosen += 1.0;
                }
            }
        }
        if p.choices >= HALF_LIFE {
            p.choices /= 2.0;
            for c in p.layouts.values_mut() {
                for n in [&mut c.top, &mut c.passed, &mut c.below, &mut c.chosen] {
                    *n /= 2.0;
                }
            }
        }
    }

    /// Backspace right after the top row of `layout` was chosen: half a pass.
    pub fn regret(&mut self, profile: &str, layout: &str) {
        if let Some(c) = self.profiles.get_mut(profile).and_then(|p| p.layouts.get_mut(layout)) {
            c.passed = (c.passed + REGRET).min(c.top);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn layouts(ids: &[&str]) -> Vec<String> {
        ids.iter().map(|s| s.to_string()).collect()
    }

    #[test]
    fn nothing_learned_is_one() {
        assert_eq!(Learned::default().weight("work", "ko-2-set"), 1.0);
    }

    #[test]
    fn a_layout_chosen_from_below_gains_and_the_top_loses() {
        let mut l = Learned::default();
        l.choice("work", &layouts(&["en-qwerty", "ko-2-set"]), "ko-2-set");
        let (ko, en) = (l.weight("work", "ko-2-set"), l.weight("work", "en-qwerty"));
        assert!(ko > 1.0 && ko < 1.02, "{ko}");
        assert!(en < 1.0 && en > 0.98, "{en}");
        for _ in 0..200 {
            l.choice("work", &layouts(&["en-qwerty", "ko-2-set"]), "ko-2-set");
        }
        assert_eq!(l.weight("work", "ko-2-set"), MAX);
        assert_eq!(l.weight("work", "en-qwerty"), MIN);
        assert_eq!(l.weight("other", "ko-2-set"), 1.0, "profiles learn apart");
    }

    #[test]
    fn one_layout_says_nothing() {
        let mut l = Learned::default();
        l.choice("work", &layouts(&["ko-2-set"]), "ko-2-set");
        l.choice("work", &layouts(&["ko-2-set", "en-qwerty"]), "ja-kana");
        assert_eq!(l, Learned::default());
    }

    #[test]
    fn counts_halve_and_round_trip() {
        let mut l = Learned::default();
        for _ in 0..450 {
            l.choice("work", &layouts(&["ko-2-set", "en-qwerty"]), "ko-2-set");
        }
        let p = &l.profiles["work"];
        assert!(p.choices < HALF_LIFE && p.layouts["ko-2-set"].top < HALF_LIFE);
        l.regret("work", "ko-2-set");
        assert_eq!(Learned::parse(&l.to_value()).unwrap(), l);
    }

    #[test]
    fn refuses_what_isnt_counts() {
        let bad = serde_json::json!({"format": FORMAT, "profiles": {"w": {"layouts": {"ko-2-set": {"top": -1}}}}});
        assert!(Learned::parse(&bad).is_err());
        assert!(Learned::parse(&serde_json::json!({"format": "x", "profiles": {}})).is_err());
        assert!(Learned::parse(&serde_json::json!({"format": FORMAT, "profiles": {}, "words": []})).is_err());
    }
}
