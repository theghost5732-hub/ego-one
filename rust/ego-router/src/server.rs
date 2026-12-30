//! The HTTP surface: an OpenAI-compatible chat endpoint, the bridge endpoints a tab
//! talks to, and a status page.

use std::sync::Arc;
use std::time::{Duration, Instant};

use serde_json::json;
use tiny_http::{Header, Method, Request, Response, Server};

use crate::bridge::BridgeHub;
use crate::provider::{ChatRequest, Router, RouterError};
use crate::robot::RobotHandle;
use ego_proto::EgoState;

pub struct AppState {
    pub router: Router,
    pub hub: Arc<BridgeHub>,
    pub robot: Option<RobotHandle>,
    pub started: Instant,
}

/// The bridge is called from a page on another origin (chatgpt.com calling
/// 127.0.0.1:8080), so every response carries permissive CORS headers. The bridge
/// is a local loopback tool; it has no cookies or credentials to protect.
fn cors_headers() -> Vec<Header> {
    vec![
        Header::from_bytes(&b"Access-Control-Allow-Origin"[..], &b"*"[..]).unwrap(),
        Header::from_bytes(
            &b"Access-Control-Allow-Headers"[..],
            &b"Content-Type, Authorization"[..],
        )
        .unwrap(),
        Header::from_bytes(
            &b"Access-Control-Allow-Methods"[..],
            &b"GET, POST, OPTIONS"[..],
        )
        .unwrap(),
    ]
}

fn json_header() -> Header {
    Header::from_bytes(&b"Content-Type"[..], &b"application/json"[..]).unwrap()
}

fn html_header() -> Header {
    Header::from_bytes(&b"Content-Type"[..], &b"text/html; charset=utf-8"[..]).unwrap()
}

fn js_header() -> Header {
    Header::from_bytes(&b"Content-Type"[..], &b"application/javascript"[..]).unwrap()
}

fn respond_json(request: Request, code: u16, value: serde_json::Value) {
    let mut response = Response::from_string(value.to_string())
        .with_status_code(code)
        .with_header(json_header());
    for header in cors_headers() {
        response.add_header(header);
    }
    let _ = request.respond(response);
}

fn respond_cors(request: Request, code: u16, body: &str, header: Header) {
    let mut response = Response::from_string(body).with_status_code(code).with_header(header);
    for h in cors_headers() {
        response.add_header(h);
    }
    let _ = request.respond(response);
}

pub fn serve(state: Arc<AppState>, addr: &str) -> Result<Arc<Server>, String> {
    let server = Server::http(addr).map_err(|e| format!("listening on {addr}: {e}"))?;
    let actual = server.server_addr().to_string();
    eprintln!("ego-router listening on http://{actual}");
    let server = Arc::new(server);
    let workers: Vec<_> = (0..4)
        .map(|_| {
            let server = server.clone();
            let state = state.clone();
            std::thread::spawn(move || loop {
                match server.recv() {
                    Ok(request) => handle(state.clone(), request),
                    Err(_) => break,
                }
            })
        })
        .collect();
    // The workers live as long as the process; the server handle goes back to the
    // caller so it can report the address it actually bound.
    std::mem::forget(workers);
    Ok(server)
}

fn handle(state: Arc<AppState>, mut request: Request) {
    let url = request.url().to_string();
    let (path, query) = match url.split_once('?') {
        Some((p, q)) => (p.to_string(), q.to_string()),
        None => (url.clone(), String::new()),
    };
    let param = |name: &str| -> Option<String> {
        query.split('&').find_map(|kv| {
            let (k, v) = kv.split_once('=')?;
            if k == name {
                Some(v.replace("%20", " ").replace("%2F", "/"))
            } else {
                None
            }
        })
    };

    match (request.method(), path.as_str()) {
        (&Method::Options, _) => {
            // CORS preflight from the bridge tab.
            let mut response = Response::empty(204);
            for header in cors_headers() {
                response.add_header(header);
            }
            let _ = request.respond(response);
        }
        (&Method::Get, "/") => {
            let providers = state
                .router
                .provider_ids()
                .iter()
                .map(|(id, kind)| format!("<li><code>{id}</code> <em>{kind}</em></li>"))
                .collect::<Vec<_>>()
                .join("");
            let html = format!(
                "<!doctype html><meta charset=utf-8><title>ego-router</title>\
                 <h1>ego-router</h1>\
                 <p>OpenAI-compatible: <code>POST /v1/chat/completions</code></p>\
                 <p>Bridge: <code>GET /bridge/next?site=NAME</code>, \
                 <code>POST /bridge/reply</code>, script at <code>/bridge.js</code></p>\
                 <ul>{providers}</ul>\
                 <p>Uptime {}s</p>",
                state.started.elapsed().as_secs()
            );
            respond_cors(request, 200, &html, html_header());
        }
        (&Method::Get, "/health") => respond_json(
            request,
            200,
            json!({
                "status": "ok",
                "uptime_s": state.started.elapsed().as_secs(),
                "providers": state.router.provider_ids(),
                "bridge": state.hub.stats(),
                "robot": state.robot.as_ref().map(|r| r.addr().to_string()),
            }),
        ),
        (&Method::Get, "/providers") => {
            let list: Vec<serde_json::Value> = state
                .router
                .provider_ids()
                .into_iter()
                .map(|(id, kind)| json!({"id": id, "kind": kind}))
                .collect();
            respond_json(request, 200, json!({"providers": list}));
        }
        (&Method::Get, "/bridge.js") => {
            let script = BRIDGE_JS.replace("__EGO_ROUTER__", "");
            respond_cors(request, 200, &script, js_header());
        }
        (&Method::Get, "/bridge/next") => {
            let site = param("site").unwrap_or_else(|| "*".to_string());
            let wait: u64 = param("wait").and_then(|w| w.parse().ok()).unwrap_or(20).min(60);
            match state.hub.take_next(&site, Duration::from_secs(wait)) {
                Some(job) => respond_json(
                    request,
                    200,
                    json!({"id": job.id, "site": job.site, "prompt": job.prompt}),
                ),
                None => respond_json(request, 204, json!({"id": null})),
            }
        }
        (&Method::Post, "/bridge/reply") => {
            let mut body = String::new();
            if request.as_reader().read_to_string(&mut body).is_err() {
                respond_json(request, 400, json!({"error": "unreadable body"}));
                return;
            }
            let parsed: serde_json::Value = match serde_json::from_str(&body) {
                Ok(v) => v,
                Err(e) => {
                    respond_json(request, 400, json!({"error": format!("bad JSON: {e}")}));
                    return;
                }
            };
            let id = parsed.get("id").and_then(|v| v.as_u64());
            let text = parsed.get("text").and_then(|v| v.as_str()).map(|s| s.to_string());
            let error = parsed.get("error").and_then(|v| v.as_str()).map(|s| s.to_string());
            match id {
                Some(id) => {
                    let accepted = state.hub.submit(id, text, error);
                    respond_json(request, 200, json!({"ok": accepted}));
                }
                None => respond_json(request, 400, json!({"error": "missing id"})),
            }
        }
        (&Method::Post, "/v1/chat/completions") => {
            let mut body = String::new();
            if request.as_reader().read_to_string(&mut body).is_err() {
                respond_json(request, 400, json!({"error": "unreadable body"}));
                return;
            }
            let chat: ChatRequest = match serde_json::from_str(&body) {
                Ok(c) => c,
                Err(e) => {
                    respond_json(
                        request,
                        400,
                        json!({"error": {"message": format!("bad request: {e}")}}),
                    );
                    return;
                }
            };
            if chat.messages.is_empty() {
                respond_json(
                    request,
                    400,
                    json!({"error": {"message": "messages must not be empty"}}),
                );
                return;
            }
            if chat.stream == Some(true) {
                respond_json(
                    request,
                    400,
                    json!({"error": {"message": "stream=true is not supported; send stream=false"}}),
                );
                return;
            }
            if let Some(robot) = &state.robot {
                let _ = robot.set_state(EgoState::Thinking);
            }
            match state.router.complete(&chat) {
                Ok(routed) => {
                    if let Some(robot) = &state.robot {
                        let _ = robot.set_state(EgoState::Speaking);
                    }
                    let attempts: Vec<serde_json::Value> = routed
                        .attempts
                        .iter()
                        .map(|a| json!({"provider": a.provider, "kind": a.kind, "error": a.error}))
                        .collect();
                    respond_json(
                        request,
                        200,
                        json!({
                            "id": format!("ego-{}", Instant::now().elapsed().as_nanos()),
                            "object": "chat.completion",
                            "created": 0,
                            "model": routed.response.model,
                            "choices": [{
                                "index": 0,
                                "message": {"role": "assistant", "content": routed.response.content},
                                "finish_reason": "stop"
                            }],
                            "ego": {
                                "provider": routed.response.provider,
                                "latency_ms": routed.response.latency_ms,
                                "attempts": attempts
                            }
                        }),
                    );
                }
                Err(RouterError::AllFailed(attempts)) => {
                    if let Some(robot) = &state.robot {
                        let _ = robot.set_state(EgoState::Error);
                    }
                    let detail: Vec<serde_json::Value> = attempts
                        .iter()
                        .map(|a| json!({"provider": a.provider, "kind": a.kind, "error": a.error}))
                        .collect();
                    respond_json(
                        request,
                        502,
                        json!({"error": {"message": "every provider failed", "attempts": detail}}),
                    );
                }
                Err(e) => respond_json(request, 400, json!({"error": {"message": e.to_string()}})),
            }
        }
        _ => respond_json(request, 404, json!({"error": "not found"})),
    }
}

pub const BRIDGE_JS: &str = include_str!("../assets/bridge.js");

#[cfg(test)]
mod tests {
    use super::*;
    use crate::bridge::BridgeHub;
    use crate::config::RouterConfig;
    use std::io::{Read, Write};
    use std::net::TcpStream;

    fn start() -> (String, Arc<AppState>) {
        let cfg = RouterConfig::from_json(
            r#"{"listen":"127.0.0.1:0","providers":[{"kind":"mock","id":"offline"}],"routes":[{"pattern":"*","chain":["offline"]}]}"#,
        )
        .unwrap();
        let hub = BridgeHub::new();
        let router = Router::build(cfg, hub.clone()).unwrap();
        let state = Arc::new(AppState {
            router,
            hub,
            robot: None,
            started: Instant::now(),
        });
        // Bind an ephemeral port ourselves so the test knows the address.
        let probe = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
        let addr = probe.local_addr().unwrap().to_string();
        drop(probe);
        let server = serve(state.clone(), &addr).unwrap();
        let real = server.server_addr().to_string();
        (real, state)
    }

    fn http(addr: &str, request: &str) -> String {
        let mut stream = TcpStream::connect(addr).unwrap();
        stream.write_all(request.as_bytes()).unwrap();
        let mut out = String::new();
        stream.read_to_string(&mut out).unwrap();
        out
    }

    #[test]
    fn the_health_endpoint_answers() {
        let (addr, _state) = start();
        let out = http(&addr, &format!("GET /health HTTP/1.1\r\nHost: {addr}\r\nConnection: close\r\n\r\n"));
        assert!(out.contains("200 OK"), "{out}");
        assert!(out.contains("\"status\":\"ok\""));
    }

    #[test]
    fn a_chat_completion_round_trips_through_the_mock_provider() {
        let (addr, _state) = start();
        let body = r#"{"model":"anything","messages":[{"role":"user","content":"hello robot"}]}"#;
        let request = format!(
            "POST /v1/chat/completions HTTP/1.1\r\nHost: {addr}\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
            body.len()
        );
        let out = http(&addr, &request);
        assert!(out.contains("200 OK"), "{out}");
        assert!(out.contains("hello robot"));
        assert!(out.contains("\"provider\":\"offline\""));
    }

    #[test]
    fn streaming_requests_are_rejected_with_a_reason() {
        let (addr, _state) = start();
        let body = r#"{"messages":[{"role":"user","content":"hi"}],"stream":true}"#;
        let request = format!(
            "POST /v1/chat/completions HTTP/1.1\r\nHost: {addr}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
            body.len()
        );
        let out = http(&addr, &request);
        assert!(out.contains("400"), "{out}");
        assert!(out.contains("stream=true is not supported"));
    }

    #[test]
    fn an_empty_message_list_is_rejected() {
        let (addr, _state) = start();
        let body = r#"{"messages":[]}"#;
        let request = format!(
            "POST /v1/chat/completions HTTP/1.1\r\nHost: {addr}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
            body.len()
        );
        let out = http(&addr, &request);
        assert!(out.contains("400"), "{out}");
        assert!(out.contains("messages must not be empty"));
    }

    #[test]
    fn the_bridge_script_is_served() {
        let (addr, _state) = start();
        let out = http(&addr, &format!("GET /bridge.js HTTP/1.1\r\nHost: {addr}\r\nConnection: close\r\n\r\n"));
        assert!(out.contains("200 OK"));
        assert!(out.contains("__EGO_BRIDGE__") || out.contains("egoBridge"));
    }
}
