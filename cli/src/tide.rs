//! `bada tide pair`, `erase`, `forget` and `cancel` (bada-tide §3): ask the running input method to
//! pair a keyboard, erase every pairing on it, forget its key, or cancel a forget that waits, as its
//! own menu commands would, and pass on what it says. A forget waits until the keyboard can free its
//! slot: the input method says why (`done` false) until it ends. The command line never opens the
//! keyboard and never sees the key. On Linux the request goes on the input method's socket,
//! `$XDG_RUNTIME_DIR/bada/tide.sock`: one JSON line, answered with JSON lines until `done`.

use serde_json::{Value, json};

use crate::edit::Answer;

/// What the command line can ask for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Do {
    Pair,
    Erase,
    Forget,
    /// Cancels a pending forget: the key is kept.
    Cancel,
}

impl Do {
    pub fn parse(word: &str) -> Option<Do> {
        match word {
            "pair" => Some(Do::Pair),
            "erase" => Some(Do::Erase),
            "forget" => Some(Do::Forget),
            "cancel" => Some(Do::Cancel),
            _ => None,
        }
    }

    fn word(self) -> &'static str {
        match self {
            Do::Pair => "pair",
            Do::Erase => "erase",
            Do::Forget => "forget",
            Do::Cancel => "cancel",
        }
    }
}

/// Does `what` for `translator`, or for the one keyboard the input method would pick. `say` gets
/// each message that comes before the last (what to do on the keyboard, or why a forget waits); the
/// answer has the last.
pub fn request(what: Do, translator: Option<&str>, say: impl FnMut(&str)) -> Answer {
    #[cfg(all(unix, not(target_os = "macos")))]
    {
        ask(&crate::state::runtime_dir().join("tide.sock"), what, translator, say)
    }
    #[cfg(not(all(unix, not(target_os = "macos"))))]
    {
        let _ = (what, translator, say);
        Answer::failed(
            "unsupported",
            "The input method takes no requests on this platform yet: use its menu.",
        )
    }
}

/// The request on the socket at `path`, and its answers.
#[cfg(unix)]
pub fn ask(path: &std::path::Path, what: Do, translator: Option<&str>, mut say: impl FnMut(&str)) -> Answer {
    use std::io::{BufRead, BufReader, Write};
    use std::os::unix::net::UnixStream;

    let mut stream = match UnixStream::connect(path) {
        Ok(stream) => stream,
        Err(_) => {
            return Answer::failed(
                "not-running",
                "The input method isn't running, or takes no requests: is bada the input method in Fcitx5 or IBus, \
                 at 0.4.2 or later?",
            );
        }
    };
    let mut request = json!({"do": what.word()});
    if let Some(id) = translator {
        request["translator"] = json!(id);
    }
    if writeln!(stream, "{request}").is_err() {
        return Answer::failed("not-running", "The input method closed the connection.");
    }
    let mut messages = Vec::new();
    for line in BufReader::new(stream).lines() {
        let Ok(line) = line else { break };
        let Ok(said) = serde_json::from_str::<Value>(&line) else { continue };
        let message = said["message"].as_str().unwrap_or_default().to_string();
        messages.push(message.clone());
        if said["done"].as_bool() != Some(true) {
            say(&message);
            continue;
        }
        let value = json!({"do": what.word(), "translator": translator, "messages": messages});
        return if said["ok"].as_bool() == Some(true) {
            Answer::ok(value, message)
        } else {
            let mut answer = Answer::failed("not-done", message);
            answer.value = value;
            answer
        };
    }
    let mut answer = Answer::failed("not-running", "The input method stopped answering before it was done.");
    answer.value = json!({"do": what.word(), "translator": translator, "messages": messages});
    answer
}

#[cfg(all(test, unix))]
mod tests {
    use std::io::{BufRead, BufReader, Write};
    use std::os::unix::net::UnixListener;

    use super::*;

    /// An input method of the test's own: it reads the request, then sends `lines`.
    fn answering(lines: &'static [&'static str]) -> (std::path::PathBuf, std::thread::JoinHandle<String>) {
        static NEXT: std::sync::atomic::AtomicUsize = std::sync::atomic::AtomicUsize::new(0);
        let n = NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let dir = std::env::temp_dir().join(format!("bada-tide-test-{}-{n}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("tide.sock");
        let listener = UnixListener::bind(&path).unwrap();
        let server = std::thread::spawn(move || {
            let (mut stream, _) = listener.accept().unwrap();
            let mut request = String::new();
            BufReader::new(stream.try_clone().unwrap()).read_line(&mut request).unwrap();
            for line in lines {
                writeln!(stream, "{line}").unwrap();
            }
            let _ = std::fs::remove_dir_all(&dir);
            request
        });
        (path, server)
    }

    #[test]
    fn a_pairing_prints_the_prompt_then_ends_with_the_outcome() {
        let (path, server) = answering(&[
            r#"{"message":"Pairing with HHKB-Hybrid. Hold A S D F.","done":false}"#,
            r#"{"message":"Paired with HHKB-Hybrid, in slot 1.","done":true,"ok":true}"#,
        ]);
        let mut said = Vec::new();
        let answer = ask(&path, Do::Pair, Some("ikarosu"), |m| said.push(m.to_string()));
        let request: Value = serde_json::from_str(&server.join().unwrap()).unwrap();
        assert_eq!(request, json!({"do": "pair", "translator": "ikarosu"}));
        assert_eq!(said, ["Pairing with HHKB-Hybrid. Hold A S D F."]);
        assert!(answer.ok);
        assert_eq!(answer.text, "Paired with HHKB-Hybrid, in slot 1.");
        assert_eq!(answer.value["messages"].as_array().unwrap().len(), 2);
    }

    #[test]
    fn a_pairing_that_fails_is_an_error_with_the_input_methods_words() {
        let (path, server) = answering(&[r#"{"message":"No keyboard that can be paired is connected.","done":true,"ok":false}"#]);
        let answer = ask(&path, Do::Pair, None, |_| panic!("nothing comes before the outcome"));
        let request: Value = serde_json::from_str(&server.join().unwrap()).unwrap();
        assert_eq!(request, json!({"do": "pair"}), "no translator: the input method picks the one keyboard");
        assert!(!answer.ok);
        assert_eq!(answer.problems[0].code, "not-done");
        assert_eq!(answer.problems[0].message, "No keyboard that can be paired is connected.");
    }

    #[test]
    fn an_input_method_that_ends_without_an_outcome_is_an_error() {
        let (path, server) = answering(&[r#"{"message":"Pairing. Hold A S D F.","done":false}"#]);
        let answer = ask(&path, Do::Pair, None, |_| {});
        server.join().unwrap();
        assert!(!answer.ok);
        assert_eq!(answer.problems[0].code, "not-running");
    }

    #[test]
    fn erase_and_forget_are_asked_for_by_name() {
        let (path, server) = answering(&[r#"{"message":"bada forgot its key for HHKB-Hybrid.","done":true,"ok":true}"#]);
        let answer = ask(&path, Do::Forget, None, |_| {});
        let request: Value = serde_json::from_str(&server.join().unwrap()).unwrap();
        assert_eq!(request, json!({"do": "forget"}));
        assert!(answer.ok);
        assert_eq!(answer.value["do"], "forget");
        let (path, server) = answering(&[r#"{"message":"Every pairing on HHKB-Hybrid is erased.","done":true,"ok":true}"#]);
        assert!(ask(&path, Do::Erase, Some("ikarosu"), |_| {}).ok);
        let request: Value = serde_json::from_str(&server.join().unwrap()).unwrap();
        assert_eq!(request, json!({"do": "erase", "translator": "ikarosu"}));
        assert_eq!(Do::parse("forget"), Some(Do::Forget));
        assert_eq!(Do::parse("unpair"), None);
    }

    #[test]
    fn a_forget_that_waits_says_why_until_it_ends() {
        let (path, server) = answering(&[
            r#"{"message":"Freeing bada's slot on HHKB-Hybrid…","done":false}"#,
            r#"{"message":"Forget is waiting: HHKB Keymap Tool is running. Quit it to free the keyboard's slot.","done":false}"#,
            r#"{"message":"bada forgot its key for HHKB-Hybrid, and the keyboard freed its slot.","done":true,"ok":true}"#,
        ]);
        let mut said = Vec::new();
        let answer = ask(&path, Do::Forget, Some("ikarosu"), |m| said.push(m.to_string()));
        server.join().unwrap();
        assert_eq!(said.len(), 2);
        assert!(said[1].starts_with("Forget is waiting: "));
        assert!(answer.ok);
        assert_eq!(answer.text, "bada forgot its key for HHKB-Hybrid, and the keyboard freed its slot.");
        assert_eq!(answer.value["messages"].as_array().unwrap().len(), 3);
    }

    #[test]
    fn a_forget_cancelled_while_it_waits_is_not_done() {
        let (path, server) = answering(&[
            r#"{"message":"Forget is waiting: HHKB-Hybrid isn't connected. Connect it to free its slot.","done":false}"#,
            r#"{"message":"Forgetting HHKB-Hybrid is cancelled: bada keeps its key.","done":true,"ok":false}"#,
        ]);
        let answer = ask(&path, Do::Forget, None, |_| {});
        server.join().unwrap();
        assert!(!answer.ok);
        assert_eq!(answer.problems[0].code, "not-done");
    }

    #[test]
    fn cancel_is_asked_for_by_name() {
        let (path, server) = answering(&[r#"{"message":"Forgetting HHKB-Hybrid is cancelled: bada keeps its key.","done":true,"ok":true}"#]);
        let answer = ask(&path, Do::Cancel, None, |_| panic!("cancel says only how it ended"));
        let request: Value = serde_json::from_str(&server.join().unwrap()).unwrap();
        assert_eq!(request, json!({"do": "cancel"}));
        assert!(answer.ok);
        assert_eq!(Do::parse("cancel"), Some(Do::Cancel));
    }

    #[test]
    fn no_input_method_is_an_error() {
        let answer = ask(std::path::Path::new("/nonexistent/bada/tide.sock"), Do::Pair, None, |_| {});
        assert!(!answer.ok);
        assert_eq!(answer.problems[0].code, "not-running");
    }
}
