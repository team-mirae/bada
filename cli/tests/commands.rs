//! The commands of §10.2 on a settings folder of their own (no file of the user's is read).

use bada_cli::folder::Folder;
use bada_cli::{commands, layouts, typing};

fn folder(name: &str) -> Folder {
    let dir = std::env::temp_dir().join(format!("bada-cli-commands-{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&dir);
    std::fs::create_dir_all(&dir).unwrap();
    Folder::at(dir)
}

#[test]
fn profiles_and_keys_are_written_checked() {
    let f = folder("profiles");
    assert!(commands::profile_add(&f, "ko", &["ko-2-set".into(), "en-qwerty".into()], Some("한국어")).ok);
    assert!(commands::profile_add(&f, "ja", &["ja-romaji".into()], None).ok);
    assert!(!commands::profile_add(&f, "ko", &["ko-2-set".into()], None).ok, "a second ko");
    assert!(!commands::profile_add(&f, "Bad Id", &["ko-2-set".into()], None).ok);
    assert!(commands::profile_move(&f, "ja", 0).ok);
    let list = commands::profile_list(&f).value;
    assert_eq!(list["profiles"][0]["id"], "ja");
    assert!(commands::keys_bind(&f, "shift+Lang1", &["menu.prev".into()], Some("henkan")).ok);
    assert!(!commands::keys_bind(&f, "Lang1", &["nope".into()], None).ok, "an action that isn't one");
    assert!(!commands::keys_bind(&f, "lang1", &["menu.next".into()], None).ok, "a key that isn't one");
    assert!(commands::keys_unbind(&f, "shift+Lang1", None).ok);
    assert!(!commands::keys_unbind(&f, "shift+Lang1", None).ok, "nothing left to unbind");
    assert!(commands::settings_set(&f, "engine.muhenkan.layout", "\"en-qwerty\"").ok);
    assert_eq!(commands::settings_get(&f, "engine.muhenkan.layout").value["value"], "en-qwerty");
    // A value the engine refuses is not written.
    assert!(!commands::settings_set(&f, "engine.muhenkan.layout", "42").ok);
    assert_eq!(commands::settings_get(&f, "engine.muhenkan.layout").value["value"], "en-qwerty");
    assert!(commands::settings_undo(&f).ok);
}

#[test]
fn stock_layouts_are_changed_only_when_asked() {
    let f = folder("layouts");
    let refused = layouts::set(&f, "en-qwerty", "name.en", "\"Mine\"", false);
    assert!(!refused.ok && refused.problems[0].code == "stock-layout" && refused.problems[0].message.contains("§7.7"));
    let done = layouts::set(&f, "en-qwerty", "name.en", "\"Mine\"", true);
    assert!(done.ok && done.problems.iter().any(|p| p.code == "modified-stock"));
    assert_eq!(layouts::list(&f).value["layouts"][0]["modified"], true);
    assert!(layouts::reset(&f, "en-qwerty").ok);
    assert!(layouts::copy(&f, "en-dvorak", "en-mine").ok);
    assert!(!layouts::remove(&f, "en-dvorak").ok, "a stock layout can't be removed");
    assert!(layouts::remove(&f, "en-mine").ok);
    assert_eq!(layouts::missing(&f, "en-qwerty").value["missing"], serde_json::json!([]));
}

#[test]
fn type_composes_on_the_engine() {
    let f = folder("type");
    assert!(commands::profile_add(&f, "ko", &["ko-2-set".into()], None).ok);
    let a = typing::run(&f, Some("ko"), "dkssud");
    assert!(a.ok, "{:?}", a.problems);
    assert_eq!(a.value["staged"], "안녕");
    assert_eq!(a.value["flushed"], "안녕");
    let direct = typing::run(&f, None, "hello!");
    assert!(direct.ok, "{:?}", direct.problems);
}

#[test]
fn the_dictionary_keeps_a_word_on_one_side() {
    let f = folder("dict");
    assert!(commands::dict_add(&f, "데이터센터", false, Some("korean")).ok);
    assert!(commands::dict_add(&f, "데이터센터", true, None).ok);
    let d = commands::dict_show(&f).value;
    assert_eq!(d["dictionary"]["positive"], serde_json::json!([]));
    assert_eq!(d["dictionary"]["negative"][0]["word"], "데이터센터");
    assert!(commands::dict_remove(&f, "데이터센터").ok);
    assert!(!commands::dict_remove(&f, "데이터센터").ok);
}

#[test]
fn what_was_learned_is_shown_and_forgotten() {
    let f = folder("learned");
    let none = commands::learned_show(&f);
    assert!(none.ok && none.value["learned"].is_null() && none.text == "Nothing was learned.");
    let counts = serde_json::json!({"format": "bada-learned/1", "profiles": {"work": {"choices": 12.5,
        "layouts": {"ko-2-set": {"top": 9, "passed": 1, "below": 3, "chosen": 2},
                    "en-qwerty": {"top": 3, "passed": 2, "below": 9, "chosen": 1}}}}});
    std::fs::write(f.dir.join("learned.json"), counts.to_string()).unwrap();
    let shown = commands::learned_show(&f);
    assert!(shown.ok, "{:?}", shown.problems);
    assert_eq!(shown.value["learned"], counts);
    let weight = shown.value["weights"]["work"]["ko-2-set"].as_f64().unwrap();
    assert!(weight > 1.0 && weight <= 1.1, "{weight}");
    assert!(shown.text.contains("ko-2-set: weight"), "{}", shown.text);
    // A file that isn't bada-learned/1 is said, not shown.
    std::fs::write(f.dir.join("learned.json"), r#"{"format": "something-else", "profiles": {}}"#).unwrap();
    assert!(!commands::learned_show(&f).ok);
    assert!(commands::learned_forget(&f).ok);
    assert!(!f.dir.join("learned.json").exists());
    assert!(commands::learned_forget(&f).ok, "nothing to forget is forgotten already");
    assert!(commands::learned_show(&f).value["learned"].is_null());
}

#[test]
fn learning_is_a_setting() {
    let f = folder("learn");
    assert!(commands::settings_set(&f, "engine.henkan.learn", "true").ok);
    assert_eq!(commands::settings_get(&f, "engine.henkan.learn").value["value"], true);
    assert!(!commands::settings_set(&f, "engine.henkan.learn", "\"yes\"").ok, "learn is a boolean");
}
