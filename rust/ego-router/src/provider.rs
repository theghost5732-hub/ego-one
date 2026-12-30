//! One interface, three kinds of model provider.
//!
//! `Provider::complete()` is the only method the router knows about. An API
//! provider speaks OpenAI-compatible HTTP; a browser provider waits for a tab to
//! answer; the mock provider answers locally. The caller of the HTTP server never
//! learns which one ran.

use std::collections::HashMap;
use std::sync::Arc;
use std::time::{Duration, Instant};

use serde::{Deserialize, Serialize};

use crate::bridge::{BridgeError, BridgeHub};
use crate::config::{ProviderConfig, RouterConfig};

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ChatMessage {
    pub role: String,
    pub content: String,
}

#[derive(Debug, Clone, Serialize, Deserialize, Default)]
pub struct ChatRequest {
    #[serde(default)]
    pub model: Option<String>,
    pub messages: Vec<ChatMessage>,
    #[serde(default)]
    pub temperature: Option<f32>,
    #[serde(default)]
    pub stream: Option<bool>,
}

#[derive(Debug, Clone)]
pub struct ChatResponse {
    pub content: String,
    pub model: String,
    pub provider: String,
    pub latency_ms: u128,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ProviderError {
    /// This provider cannot serve right now: fall through to the next one.
    Unavailable(String),
    /// The provider answered, but not with something usable.
    BadResponse(String),
}

impl std::fmt::Display for ProviderError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ProviderError::Unavailable(m) => write!(f, "unavailable: {m}"),
            ProviderError::BadResponse(m) => write!(f, "bad response: {m}"),
        }
    }
}

impl std::error::Error for ProviderError {}

pub trait Provider: Send + Sync {
    fn id(&self) -> &str;
    fn kind(&self) -> &'static str;
    fn complete(&self, req: &ChatRequest) -> Result<ChatResponse, ProviderError>;
}

/// Answers without any network. It exists so the whole pipeline (HTTP in, router,
/// HTTP out) can be tested and demoed with no key, no tab and no internet.
pub struct MockProvider {
    id: String,
}

impl MockProvider {
    pub fn new(id: impl Into<String>) -> Self {
        MockProvider { id: id.into() }
    }
}

impl Provider for MockProvider {
    fn id(&self) -> &str {
        &self.id
    }

    fn kind(&self) -> &'static str {
        "mock"
    }

    fn complete(&self, req: &ChatRequest) -> Result<ChatResponse, ProviderError> {
        let started = Instant::now();
        let last_user = req
            .messages
            .iter()
            .rev()
            .find(|m| m.role == "user")
            .ok_or_else(|| ProviderError::BadResponse("no user message".into()))?;
        let head: String = last_user.content.chars().take(48).collect();
        Ok(ChatResponse {
            content: format!(
                "mock reply from {} ({} chars in, {} messages): {}",
                self.id,
                last_user.content.chars().count(),
                req.messages.len(),
                head
            ),
            model: req.model.clone().unwrap_or_else(|| "mock".into()),
            provider: self.id.clone(),
            latency_ms: started.elapsed().as_millis(),
        })
    }
}

/// A model reached through a browser tab. No key, no API: the tab does the work.
pub struct BrowserProvider {
    id: String,
    site: String,
    timeout: Duration,
    hub: Arc<BridgeHub>,
}

impl BrowserProvider {
    pub fn new(id: impl Into<String>, site: impl Into<String>, timeout: Duration, hub: Arc<BridgeHub>) -> Self {
        BrowserProvider { id: id.into(), site: site.into(), timeout, hub }
    }
}

impl Provider for BrowserProvider {
    fn id(&self) -> &str {
        &self.id
    }

    fn kind(&self) -> &'static str {
        "browser"
    }

    fn complete(&self, req: &ChatRequest) -> Result<ChatResponse, ProviderError> {
        let started = Instant::now();
        let pairs: Vec<(String, String)> = req
            .messages
            .iter()
            .map(|m| (m.role.clone(), m.content.clone()))
            .collect();
        let prompt = BridgeHub::flatten(&pairs);
        if prompt.is_empty() {
            return Err(ProviderError::BadResponse("empty prompt".into()));
        }
        match self.hub.enqueue(&self.site, &prompt, self.timeout) {
            Ok(text) => Ok(ChatResponse {
                content: text,
                model: req.model.clone().unwrap_or_else(|| self.site.clone()),
                provider: self.id.clone(),
                latency_ms: started.elapsed().as_millis(),
            }),
            Err(BridgeError::Timeout(_)) => Err(ProviderError::Unavailable(format!(
                "no {} tab answered within {}s",
                self.site,
                self.timeout.as_secs()
            ))),
            Err(BridgeError::TabFailed(e)) => Err(ProviderError::BadResponse(e)),
        }
    }
}

/// Any OpenAI-compatible HTTP endpoint.
pub struct ApiProvider {
    id: String,
    base_url: String,
    model: String,
    api_key_env: Option<String>,
    timeout: Duration,
}

impl ApiProvider {
    pub fn new(
        id: impl Into<String>,
        base_url: impl Into<String>,
        model: impl Into<String>,
        api_key_env: Option<String>,
        timeout: Duration,
    ) -> Self {
        ApiProvider {
            id: id.into(),
            base_url: base_url.into().trim_end_matches('/').to_string(),
            model: model.into(),
            api_key_env,
            timeout,
        }
    }

    fn endpoint(&self) -> String {
        format!("{}/chat/completions", self.base_url)
    }

    fn request_body(&self, req: &ChatRequest) -> serde_json::Value {
        serde_json::json!({
            "model": self.model,
            "messages": req.messages,
            "temperature": req.temperature.unwrap_or(0.7),
            "stream": false
        })
    }

    fn api_key(&self) -> Option<String> {
        self.api_key_env
            .as_ref()
            .and_then(|name| std::env::var(name).ok())
            .filter(|v| !v.is_empty())
    }
}

impl Provider for ApiProvider {
    fn id(&self) -> &str {
        &self.id
    }

    fn kind(&self) -> &'static str {
        "api"
    }

    fn complete(&self, req: &ChatRequest) -> Result<ChatResponse, ProviderError> {
        let started = Instant::now();
        let mut call = ureq::post(&self.endpoint())
            .timeout(self.timeout)
            .set("Content-Type", "application/json");
        if let Some(key) = self.api_key() {
            call = call.set("Authorization", &format!("Bearer {key}"));
        }
        let response = call.send_json(self.request_body(req));
        let value: serde_json::Value = match response {
            Ok(resp) => resp
                .into_json()
                .map_err(|e| ProviderError::BadResponse(format!("JSON: {e}")))?,
            Err(ureq::Error::Status(code, resp)) => {
                let body = resp.into_string().unwrap_or_default();
                return Err(ProviderError::Unavailable(format!(
                    "HTTP {code}: {}",
                    body.chars().take(200).collect::<String>()
                )));
            }
            Err(e) => return Err(ProviderError::Unavailable(e.to_string())),
        };
        let content = value
            .pointer("/choices/0/message/content")
            .and_then(|c| c.as_str())
            .ok_or_else(|| ProviderError::BadResponse("no choices[0].message.content".into()))?;
        Ok(ChatResponse {
            content: content.to_string(),
            model: value
                .get("model")
                .and_then(|m| m.as_str())
                .unwrap_or(&self.model)
                .to_string(),
            provider: self.id.clone(),
            latency_ms: started.elapsed().as_millis(),
        })
    }
}

/// One failed attempt, kept so the response can explain what was tried.
#[derive(Debug, Clone, Serialize, PartialEq, Eq)]
pub struct Attempt {
    pub provider: String,
    pub kind: String,
    pub error: String,
}

#[derive(Debug, Clone)]
pub struct RoutedResponse {
    pub response: ChatResponse,
    pub attempts: Vec<Attempt>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum RouterError {
    NoRoute(String),
    AllFailed(Vec<Attempt>),
}

impl std::fmt::Display for RouterError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            RouterError::NoRoute(m) => write!(f, "no provider route for model {m}"),
            RouterError::AllFailed(attempts) => {
                let parts: Vec<String> = attempts
                    .iter()
                    .map(|a| format!("{} ({})", a.provider, a.error))
                    .collect();
                write!(f, "every provider failed: {}", parts.join("; "))
            }
        }
    }
}

impl std::error::Error for RouterError {}

/// The router: maps a model name to an ordered chain and walks it.
pub struct Router {
    config: RouterConfig,
    providers: HashMap<String, Arc<dyn Provider>>,
}

impl Router {
    pub fn build(config: RouterConfig, hub: Arc<BridgeHub>) -> Result<Self, String> {
        let mut providers: HashMap<String, Arc<dyn Provider>> = HashMap::new();
        for p in &config.providers {
            let provider: Arc<dyn Provider> = match p {
                ProviderConfig::Api { id, base_url, model, api_key_env, timeout_secs } => {
                    Arc::new(ApiProvider::new(
                        id.clone(),
                        base_url.clone(),
                        model.clone(),
                        api_key_env.clone(),
                        Duration::from_secs(timeout_secs.unwrap_or(90)),
                    ))
                }
                ProviderConfig::Browser { id, site, timeout_secs } => Arc::new(BrowserProvider::new(
                    id.clone(),
                    site.clone(),
                    Duration::from_secs(timeout_secs.unwrap_or(120)),
                    hub.clone(),
                )),
                ProviderConfig::Mock { id } => Arc::new(MockProvider::new(id.clone())),
            };
            providers.insert(p.id().to_string(), provider);
        }
        Ok(Router { config, providers })
    }

    pub fn provider_ids(&self) -> Vec<(String, &'static str)> {
        let mut out: Vec<(String, &'static str)> = self
            .providers
            .iter()
            .map(|(id, p)| (id.clone(), p.kind()))
            .collect();
        out.sort();
        out
    }

    pub fn complete(&self, req: &ChatRequest) -> Result<RoutedResponse, RouterError> {
        let model = req.model.clone().unwrap_or_else(|| "*".into());
        let chain = self
            .config
            .chain_for(&model)
            .ok_or_else(|| RouterError::NoRoute(model.clone()))?
            .to_vec();
        let mut attempts = Vec::new();
        for id in chain {
            let provider = match self.providers.get(&id) {
                Some(p) => p,
                None => {
                    attempts.push(Attempt {
                        provider: id.clone(),
                        kind: "missing".into(),
                        error: "provider not built".into(),
                    });
                    continue;
                }
            };
            match provider.complete(req) {
                Ok(response) => return Ok(RoutedResponse { response, attempts }),
                Err(e) => attempts.push(Attempt {
                    provider: id.clone(),
                    kind: provider.kind().to_string(),
                    error: e.to_string(),
                }),
            }
        }
        Err(RouterError::AllFailed(attempts))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::config::RouterConfig;

    fn hub() -> Arc<BridgeHub> {
        BridgeHub::new()
    }

    fn request(model: &str, text: &str) -> ChatRequest {
        ChatRequest {
            model: Some(model.into()),
            messages: vec![ChatMessage { role: "user".into(), content: text.into() }],
            temperature: None,
            stream: None,
        }
    }

    #[test]
    fn the_mock_provider_answers_offline() {
        let p = MockProvider::new("offline");
        let r = p.complete(&request("m", "hello there")).unwrap();
        assert!(r.content.contains("hello there"));
        assert_eq!(r.provider, "offline");
    }

    #[test]
    fn the_mock_provider_needs_a_user_message() {
        let p = MockProvider::new("offline");
        let req = ChatRequest { messages: vec![], ..Default::default() };
        assert!(matches!(p.complete(&req), Err(ProviderError::BadResponse(_))));
    }

    #[test]
    fn the_browser_provider_gets_its_answer_from_a_tab() {
        let hub = hub();
        let tab = hub.clone();
        std::thread::spawn(move || {
            if let Some(job) = tab.take_next("chatgpt", Duration::from_secs(5)) {
                tab.submit(job.id, Some("from the tab".into()), None);
            }
        });
        let p = BrowserProvider::new("web", "chatgpt", Duration::from_secs(5), hub);
        let r = p.complete(&request("web", "ping")).unwrap();
        assert_eq!(r.content, "from the tab");
        assert_eq!(p.kind(), "browser");
    }

    #[test]
    fn the_api_provider_speaks_openai_over_http() {
        // A real HTTP round trip against a local stand-in, so the request shape and
        // the response parsing are both exercised.
        let server = tiny_http::Server::http("127.0.0.1:0").unwrap();
        let addr = format!("http://{}", server.server_addr());
        let handle = std::thread::spawn(move || {
            let mut seen_body = String::new();
            if let Ok(mut req) = server.recv() {
                use std::io::Read;
                req.as_reader().read_to_string(&mut seen_body).unwrap();
                let body = serde_json::json!({
                    "model": "stub-model",
                    "choices": [{"index": 0, "message": {"role": "assistant", "content": "api answer"}}]
                })
                .to_string();
                let header =
                    tiny_http::Header::from_bytes(&b"Content-Type"[..], &b"application/json"[..])
                        .unwrap();
                let _ = req.respond(
                    tiny_http::Response::from_string(body).with_header(header),
                );
            }
            seen_body
        });
        let p = ApiProvider::new("stub", format!("{addr}/v1"), "stub-model", None, Duration::from_secs(10));
        let r = p.complete(&request("stub-model", "question")).unwrap();
        assert_eq!(r.content, "api answer");
        let body = handle.join().unwrap();
        assert!(body.contains("\"model\":\"stub-model\""), "body={body}");
        assert!(body.contains("\"stream\":false"));
    }

    #[test]
    fn the_router_walks_the_chain_until_something_works() {
        let cfg = RouterConfig::from_json(
            r#"{
              "providers": [
                {"kind": "browser", "id": "web", "site": "chatgpt", "timeout_secs": 1},
                {"kind": "mock", "id": "offline"}
              ],
              "routes": [{"pattern": "*", "chain": ["web", "offline"]}]
            }"#,
        )
        .unwrap();
        let router = Router::build(cfg, hub()).unwrap();
        let routed = router.complete(&request("anything", "hi")).unwrap();
        // No tab is listening, so the browser provider times out and the mock answers.
        assert_eq!(routed.response.provider, "offline");
        assert_eq!(routed.attempts.len(), 1);
        assert_eq!(routed.attempts[0].provider, "web");
        assert!(routed.attempts[0].error.contains("no chatgpt tab"));
    }

    #[test]
    fn the_router_reports_every_attempt_when_all_fail() {
        let cfg = RouterConfig::from_json(
            r#"{
              "providers": [{"kind": "browser", "id": "web", "site": "chatgpt", "timeout_secs": 1}],
              "routes": [{"pattern": "*", "chain": ["web"]}]
            }"#,
        )
        .unwrap();
        let router = Router::build(cfg, hub()).unwrap();
        match router.complete(&request("x", "hi")) {
            Err(RouterError::AllFailed(attempts)) => {
                assert_eq!(attempts.len(), 1);
                assert_eq!(attempts[0].kind, "browser");
            }
            other => panic!("expected AllFailed, got {other:?}"),
        }
    }

    #[test]
    fn an_unknown_model_is_a_no_route_error() {
        let cfg = RouterConfig::from_json(
            r#"{"providers":[{"kind":"mock","id":"m"}],"routes":[{"pattern":"gpt-*","chain":["m"]}]}"#,
        )
        .unwrap();
        let router = Router::build(cfg, hub()).unwrap();
        assert_eq!(
            router.complete(&request("llama", "hi")).unwrap_err(),
            RouterError::NoRoute("llama".into())
        );
    }
}
