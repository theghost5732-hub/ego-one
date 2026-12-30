//! The browser bridge: the half of the router that has no API key.
//!
//! A tab running the site's normal web UI loads `bridge.js`. That script long-polls
//! this hub for work, types the prompt into the site's own composer, waits for the
//! answer to finish streaming, and posts the text back. The router then answers the
//! caller exactly as it would for an API provider, so callers never know which one
//! served the request.
//!
//! Nothing here drives a browser from the router's side: no extension, no CDP, no
//! headless Chrome. The tab is the client, which is why it works with a logged-in
//! site the user is already signed into.

use std::collections::{HashMap, HashSet, VecDeque};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Job {
    pub id: u64,
    pub site: String,
    pub prompt: String,
}

#[derive(Debug, Clone, Default)]
struct Reply {
    text: Option<String>,
    error: Option<String>,
}

#[derive(Debug, Clone, Default, serde::Serialize)]
pub struct BridgeStats {
    pub queued: u64,
    pub answered: u64,
    pub failed: u64,
    pub timed_out: u64,
    pub connected_polls: u64,
}

#[derive(Default)]
struct HubState {
    next_id: u64,
    pending: VecDeque<Job>,
    replies: HashMap<u64, Reply>,
    abandoned: HashSet<u64>,
    stats: BridgeStats,
}

pub struct BridgeHub {
    state: Mutex<HubState>,
    cv: Condvar,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum BridgeError {
    /// No tab answered within the timeout.
    Timeout(Duration),
    /// The tab reported an error instead of an answer.
    TabFailed(String),
}

impl std::fmt::Display for BridgeError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            BridgeError::Timeout(d) => write!(f, "browser bridge timed out after {}s", d.as_secs()),
            BridgeError::TabFailed(e) => write!(f, "browser tab reported: {e}"),
        }
    }
}

impl std::error::Error for BridgeError {}

impl BridgeHub {
    pub fn new() -> Arc<Self> {
        Arc::new(BridgeHub { state: Mutex::new(HubState::default()), cv: Condvar::new() })
    }

    /// Queue a prompt for `site` and block until a tab answers or the timeout hits.
    pub fn enqueue(&self, site: &str, prompt: &str, timeout: Duration) -> Result<String, BridgeError> {
        let id = {
            let mut st = self.state.lock().unwrap();
            st.next_id += 1;
            let id = st.next_id;
            st.pending.push_back(Job { id, site: site.to_string(), prompt: prompt.to_string() });
            st.stats.queued += 1;
            self.cv.notify_all();
            id
        };

        let deadline = Instant::now() + timeout;
        let mut st = self.state.lock().unwrap();
        loop {
            if let Some(reply) = st.replies.remove(&id) {
                return match (reply.text, reply.error) {
                    (Some(text), _) => {
                        st.stats.answered += 1;
                        Ok(text)
                    }
                    (None, Some(err)) => {
                        st.stats.failed += 1;
                        Err(BridgeError::TabFailed(err))
                    }
                    (None, None) => {
                        st.stats.failed += 1;
                        Err(BridgeError::TabFailed("empty reply".into()))
                    }
                };
            }
            let now = Instant::now();
            if now >= deadline {
                st.abandoned.insert(id);
                st.pending.retain(|j| j.id != id);
                st.stats.timed_out += 1;
                return Err(BridgeError::Timeout(timeout));
            }
            let (next, _) = self.cv.wait_timeout(st, deadline - now).unwrap();
            st = next;
        }
    }

    /// A tab asking for work. Blocks up to `wait` for a prompt for its site.
    pub fn take_next(&self, site: &str, wait: Duration) -> Option<Job> {
        let deadline = Instant::now() + wait;
        let mut st = self.state.lock().unwrap();
        st.stats.connected_polls += 1;
        loop {
            // A tab registered as "*" accepts any site's work; a job queued for "*"
            // is accepted by any tab.
            if let Some(pos) = st
                .pending
                .iter()
                .position(|j| site == "*" || j.site == site || j.site == "*")
            {
                return st.pending.remove(pos);
            }
            let now = Instant::now();
            if now >= deadline {
                return None;
            }
            let (next, _) = self.cv.wait_timeout(st, deadline - now).unwrap();
            st = next;
        }
    }

    /// A tab posting an answer back.
    pub fn submit(&self, id: u64, text: Option<String>, error: Option<String>) -> bool {
        let mut st = self.state.lock().unwrap();
        if st.abandoned.remove(&id) {
            return false;
        }
        st.replies.insert(id, Reply { text, error });
        self.cv.notify_all();
        true
    }

    pub fn stats(&self) -> BridgeStats {
        self.state.lock().unwrap().stats.clone()
    }

    /// Prompt text handed to the tab: the conversation flattened into one message,
    /// because a web UI has one composer, not a message array.
    pub fn flatten(messages: &[(String, String)]) -> String {
        if messages.len() == 1 {
            return messages[0].1.clone();
        }
        let mut out = String::new();
        for (role, content) in messages {
            match role.as_str() {
                "system" => out.push_str(&format!("[system] {content}\n\n")),
                "assistant" => out.push_str(&format!("[previous answer] {content}\n\n")),
                _ => out.push_str(&format!("{content}\n\n")),
            }
        }
        out.trim_end().to_string()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::thread;

    #[test]
    fn a_tab_can_answer_a_queued_prompt() {
        let hub = BridgeHub::new();
        let tab_hub = hub.clone();
        let tab = thread::spawn(move || {
            let job = tab_hub
                .take_next("chatgpt", Duration::from_secs(5))
                .expect("a job should arrive");
            assert_eq!(job.prompt, "say hi");
            tab_hub.submit(job.id, Some("hi back".into()), None);
        });
        let answer = hub.enqueue("chatgpt", "say hi", Duration::from_secs(5)).unwrap();
        assert_eq!(answer, "hi back");
        tab.join().unwrap();
        assert_eq!(hub.stats().answered, 1);
    }

    #[test]
    fn a_tab_error_surfaces_as_an_error() {
        let hub = BridgeHub::new();
        let tab_hub = hub.clone();
        thread::spawn(move || {
            if let Some(job) = tab_hub.take_next("*", Duration::from_secs(5)) {
                tab_hub.submit(job.id, None, Some("login wall".into()));
            }
        });
        let err = hub.enqueue("any", "x", Duration::from_secs(5)).unwrap_err();
        assert_eq!(err, BridgeError::TabFailed("login wall".into()));
    }

    #[test]
    fn a_prompt_nobody_answers_times_out_and_is_not_leaked() {
        let hub = BridgeHub::new();
        let err = hub
            .enqueue("chatgpt", "hello", Duration::from_millis(120))
            .unwrap_err();
        assert!(matches!(err, BridgeError::Timeout(_)));
        assert_eq!(hub.stats().timed_out, 1);
        // The abandoned job must not be handed to a tab that shows up later.
        assert!(hub.take_next("chatgpt", Duration::from_millis(20)).is_none());
    }

    #[test]
    fn sites_do_not_steal_each_others_prompts() {
        let hub = BridgeHub::new();
        let h = hub.clone();
        let claude = thread::spawn(move || {
            h.take_next("claude", Duration::from_millis(150))
        });
        // A chatgpt prompt is queued while the claude tab waits: it must not take it.
        let h2 = hub.clone();
        thread::spawn(move || {
            let _ = h2.enqueue("chatgpt", "for chatgpt", Duration::from_millis(200));
        });
        assert!(claude.join().unwrap().is_none());
    }

    #[test]
    fn a_late_reply_to_an_abandoned_job_is_rejected() {
        let hub = BridgeHub::new();
        let _ = hub.enqueue("s", "q", Duration::from_millis(30));
        assert!(!hub.submit(1, Some("too late".into()), None));
    }

    #[test]
    fn conversations_are_flattened_for_a_single_composer() {
        let msgs = vec![
            ("system".to_string(), "be brief".to_string()),
            ("user".to_string(), "what is EGO?".to_string()),
            ("assistant".to_string(), "a desk robot".to_string()),
            ("user".to_string(), "and the OLED?".to_string()),
        ];
        let flat = BridgeHub::flatten(&msgs);
        assert!(flat.contains("[system] be brief"));
        assert!(flat.contains("[previous answer] a desk robot"));
        assert!(flat.ends_with("and the OLED?"));
        assert_eq!(BridgeHub::flatten(&[("user".into(), "solo".into())]), "solo");
    }
}
