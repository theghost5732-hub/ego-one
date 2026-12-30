//! Router configuration: which providers exist and which one a model name routes to.

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct RouterConfig {
    #[serde(default = "default_listen")]
    pub listen: String,
    /// Robot address for the optional face bridge, e.g. "192.168.1.50:4210".
    #[serde(default)]
    pub robot: Option<String>,
    /// Pairing token the robot was given, if any.
    #[serde(default)]
    pub robot_token: Option<String>,
    #[serde(default)]
    pub providers: Vec<ProviderConfig>,
    /// Ordered fallback chain per model pattern. The first pattern that matches
    /// the request's `model` wins; `*` is the catch-all.
    #[serde(default)]
    pub routes: Vec<Route>,
}

fn default_listen() -> String {
    "127.0.0.1:8080".to_string()
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Route {
    /// Model pattern: an exact name, a `prefix*` glob, or `*`.
    pub pattern: String,
    /// Provider ids, tried in order.
    pub chain: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(tag = "kind", rename_all = "snake_case")]
pub enum ProviderConfig {
    /// Any OpenAI-compatible HTTP endpoint (OpenAI, Ollama, llama.cpp, vLLM...).
    Api {
        id: String,
        /// Base URL including the version segment, e.g. "https://api.openai.com/v1".
        base_url: String,
        model: String,
        /// Name of the environment variable holding the key. Never the key itself.
        #[serde(default)]
        api_key_env: Option<String>,
        #[serde(default)]
        timeout_secs: Option<u64>,
    },
    /// A model reached through a browser tab: no API key, the tab does the work.
    Browser {
        id: String,
        /// Site name the bridge tab registers under ("chatgpt", "claude", ...).
        site: String,
        #[serde(default)]
        timeout_secs: Option<u64>,
    },
    /// Deterministic local provider: answers without any network at all.
    Mock { id: String },
}

impl ProviderConfig {
    pub fn id(&self) -> &str {
        match self {
            ProviderConfig::Api { id, .. } => id,
            ProviderConfig::Browser { id, .. } => id,
            ProviderConfig::Mock { id } => id,
        }
    }

    pub fn kind(&self) -> &'static str {
        match self {
            ProviderConfig::Api { .. } => "api",
            ProviderConfig::Browser { .. } => "browser",
            ProviderConfig::Mock { .. } => "mock",
        }
    }
}

impl RouterConfig {
    pub fn from_json(text: &str) -> Result<Self, String> {
        let cfg: RouterConfig =
            serde_json::from_str(text).map_err(|e| format!("config JSON: {e}"))?;
        cfg.validate()?;
        Ok(cfg)
    }

    pub fn load(path: &std::path::Path) -> Result<Self, String> {
        let text = std::fs::read_to_string(path)
            .map_err(|e| format!("reading {}: {e}", path.display()))?;
        Self::from_json(&text)
    }

    pub fn validate(&self) -> Result<(), String> {
        let mut ids = BTreeMap::new();
        for p in &self.providers {
            if ids.insert(p.id().to_string(), ()).is_some() {
                return Err(format!("duplicate provider id: {}", p.id()));
            }
        }
        for route in &self.routes {
            if route.chain.is_empty() {
                return Err(format!("route {} has an empty chain", route.pattern));
            }
            for id in &route.chain {
                if !ids.contains_key(id) {
                    return Err(format!(
                        "route {} references unknown provider {id}",
                        route.pattern
                    ));
                }
            }
        }
        if !self.providers.is_empty() && self.routes.is_empty() {
            return Err("providers configured but no routes: add a \"*\" route".into());
        }
        Ok(())
    }

    /// The ordered provider chain for a model name.
    pub fn chain_for(&self, model: &str) -> Option<&[String]> {
        let mut best: Option<(usize, &[String])> = None;
        for route in &self.routes {
            let score = match_rank(&route.pattern, model);
            if score == 0 {
                continue;
            }
            match best {
                Some((s, _)) if s >= score => {}
                _ => best = Some((score, &route.chain)),
            }
        }
        best.map(|(_, chain)| chain)
    }
}

/// 0 = no match, 1 = `*`, 2 = prefix glob, 3 = exact.
fn match_rank(pattern: &str, model: &str) -> usize {
    if pattern == "*" {
        return 1;
    }
    if let Some(prefix) = pattern.strip_suffix('*') {
        return if model.starts_with(prefix) { 2 } else { 0 };
    }
    if pattern == model {
        3
    } else {
        0
    }
}

/// The config the CLI writes out for a first run.
pub fn example_json() -> String {
    serde_json::to_string_pretty(&serde_json::json!({
        "listen": "127.0.0.1:8080",
        "robot": null,
        "robot_token": null,
        "providers": [
            {"kind": "browser", "id": "web", "site": "mock", "timeout_secs": 120},
            {"kind": "api", "id": "local", "base_url": "http://127.0.0.1:11434/v1", "model": "llama3.2", "api_key_env": null},
            {"kind": "mock", "id": "offline"}
        ],
        "routes": [
            {"pattern": "*", "chain": ["web", "local", "offline"]}
        ]
    }))
    .unwrap()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn cfg() -> RouterConfig {
        RouterConfig::from_json(
            r#"{
              "listen": "127.0.0.1:0",
              "providers": [
                {"kind": "mock", "id": "offline"},
                {"kind": "browser", "id": "web", "site": "chatgpt"},
                {"kind": "api", "id": "openai", "base_url": "https://api.openai.com/v1", "model": "gpt-4o-mini", "api_key_env": "OPENAI_API_KEY"}
              ],
              "routes": [
                {"pattern": "gpt-*", "chain": ["openai", "web"]},
                {"pattern": "web", "chain": ["web"]},
                {"pattern": "*", "chain": ["offline"]}
              ]
            }"#,
        )
        .unwrap()
    }

    #[test]
    fn parses_the_three_provider_kinds() {
        let c = cfg();
        assert_eq!(c.providers.len(), 3);
        assert_eq!(c.providers[0].kind(), "mock");
        assert_eq!(c.providers[1].kind(), "browser");
        assert_eq!(c.providers[2].kind(), "api");
    }

    #[test]
    fn routes_prefer_the_most_specific_pattern() {
        let c = cfg();
        assert_eq!(c.chain_for("gpt-4o").unwrap(), ["openai", "web"]);
        assert_eq!(c.chain_for("web").unwrap(), ["web"]);
        assert_eq!(c.chain_for("anything-else").unwrap(), ["offline"]);
    }

    #[test]
    fn validation_catches_the_usual_mistakes() {
        let dup = RouterConfig::from_json(
            r#"{"providers":[{"kind":"mock","id":"a"},{"kind":"mock","id":"a"}],"routes":[{"pattern":"*","chain":["a"]}]}"#,
        );
        assert!(dup.unwrap_err().contains("duplicate provider"));

        let unknown = RouterConfig::from_json(
            r#"{"providers":[{"kind":"mock","id":"a"}],"routes":[{"pattern":"*","chain":["b"]}]}"#,
        );
        assert!(unknown.unwrap_err().contains("unknown provider"));

        let no_route = RouterConfig::from_json(r#"{"providers":[{"kind":"mock","id":"a"}]}"#);
        assert!(no_route.unwrap_err().contains("no routes"));
    }

    #[test]
    fn the_example_config_is_valid() {
        let c = RouterConfig::from_json(&example_json()).unwrap();
        assert!(c.chain_for("anything").is_some());
    }
}
