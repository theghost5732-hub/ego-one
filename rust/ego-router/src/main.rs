//! `ego-router` CLI: one bridge over API providers and browser tabs.

use std::sync::Arc;
use std::time::{Duration, Instant};
use std::process::ExitCode;

use ego_router::bridge::BridgeHub;
use ego_router::config::{example_json, RouterConfig};
use ego_router::provider::{ChatMessage, ChatRequest, Router};
use ego_router::robot::RobotHandle;
use ego_router::server::{serve, AppState};

fn usage() -> &'static str {
    "ego-router — EGO One host bridge\n\
     \n\
     USAGE:\n\
     \x20 ego-router serve [--config router.json] [--listen ADDR] [--robot IP:PORT] [--robot-token T]\n\
     \x20 ego-router ask \"prompt\" [--config router.json] [--model NAME]\n\
     \x20 ego-router providers [--config router.json]\n\
     \x20 ego-router bridge-js\n\
     \x20 ego-router example-config\n\
     \x20 ego-router mock-site [--listen 127.0.0.1:8099]\n\
     \x20 ego-router selftest\n\
     \n\
     Endpoints: POST /v1/chat/completions (OpenAI-compatible), GET /health,\n\
     GET /providers, GET /bridge.js, GET /bridge/next?site=NAME, POST /bridge/reply."
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.is_empty() {
        println!("{}", usage());
        return ExitCode::SUCCESS;
    }
    let result = match args[0].as_str() {
        "serve" => cmd_serve(&args[1..]),
        "ask" => cmd_ask(&args[1..]),
        "providers" => cmd_providers(&args[1..]),
        "bridge-js" => {
            print!("{}", ego_router::server::BRIDGE_JS);
            Ok(())
        }
        "example-config" => {
            println!("{}", example_json());
            Ok(())
        }
        "mock-site" => cmd_mock_site(&args[1..]),
        "selftest" => cmd_selftest(),
        "-h" | "--help" | "help" => {
            println!("{}", usage());
            Ok(())
        }
        other => Err(format!("unknown subcommand: {other}\n\n{}", usage())),
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(msg) => {
            eprintln!("ego-router: {msg}");
            ExitCode::FAILURE
        }
    }
}

fn flag(args: &[String], name: &str) -> Option<String> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).cloned()
}

fn load_config(args: &[String]) -> Result<RouterConfig, String> {
    match flag(args, "--config") {
        Some(path) => RouterConfig::load(std::path::Path::new(&path)),
        None => RouterConfig::from_json(&example_json()),
    }
}

fn cmd_serve(args: &[String]) -> Result<(), String> {
    let mut config = load_config(args)?;
    if let Some(listen) = flag(args, "--listen") {
        config.listen = listen;
    }
    if let Some(robot) = flag(args, "--robot") {
        config.robot = Some(robot);
    }
    if let Some(token) = flag(args, "--robot-token") {
        config.robot_token = Some(token);
    }
    let hub = BridgeHub::new();
    let router = Router::build(config.clone(), hub.clone())?;
    let robot = match &config.robot {
        Some(addr) => Some(RobotHandle::connect(addr, config.robot_token.clone())?),
        None => None,
    };
    let state = Arc::new(AppState { router, hub, robot, started: Instant::now() });
    let server = serve(state, &config.listen)?;
    println!("ego-router on http://{}", server.server_addr());
    println!("bridge script: http://{}/bridge.js", server.server_addr());
    if let Some(r) = &config.robot {
        println!("driving the robot at {r} (STATE + FACE on each request)");
    }
    loop {
        std::thread::park();
    }
}

fn cmd_ask(args: &[String]) -> Result<(), String> {
    let prompt = args.first().ok_or("ask needs a prompt")?;
    let config = load_config(args)?;
    let hub = BridgeHub::new();
    let router = Router::build(config, hub)?;
    let req = ChatRequest {
        model: flag(args, "--model"),
        messages: vec![ChatMessage { role: "user".into(), content: prompt.clone() }],
        temperature: None,
        stream: None,
    };
    let routed = router.complete(&req).map_err(|e| e.to_string())?;
    for attempt in &routed.attempts {
        eprintln!("(fell through {}: {})", attempt.provider, attempt.error);
    }
    println!("{}", routed.response.content);
    eprintln!(
        "[provider={} model={} {}ms]",
        routed.response.provider, routed.response.model, routed.response.latency_ms
    );
    Ok(())
}

fn cmd_providers(args: &[String]) -> Result<(), String> {
    let config = load_config(args)?;
    let hub = BridgeHub::new();
    let router = Router::build(config.clone(), hub)?;
    for (id, kind) in router.provider_ids() {
        println!("{id:<16} {kind}");
    }
    println!("\nroutes:");
    for route in &config.routes {
        println!("  {:<12} -> {}", route.pattern, route.chain.join(" -> "));
    }
    Ok(())
}

fn cmd_mock_site(args: &[String]) -> Result<(), String> {
    let listen = flag(args, "--listen").unwrap_or_else(|| "127.0.0.1:8099".to_string());
    let page = include_str!("../assets/mock-chat.html");
    let server = tiny_http::Server::http(&listen).map_err(|e| format!("{listen}: {e}"))?;
    println!("mock chat site on http://{}", server.server_addr());
    println!("open it, paste /bridge.js in the console, then POST /v1/chat/completions");
    for request in server.incoming_requests() {
        let header = tiny_http::Header::from_bytes(
            &b"Content-Type"[..],
            &b"text/html; charset=utf-8"[..],
        )
        .unwrap();
        let _ = request.respond(tiny_http::Response::from_string(page).with_header(header));
    }
    Ok(())
}

/// A loopback proof that needs no browser: a fake tab answers the bridge while a
/// real HTTP request goes through the router.
fn cmd_selftest() -> Result<(), String> {
    let cfg = RouterConfig::from_json(
        r#"{
          "listen": "127.0.0.1:0",
          "providers": [{"kind": "browser", "id": "web", "site": "mock", "timeout_secs": 10}],
          "routes": [{"pattern": "*", "chain": ["web"]}]
        }"#,
    )?;
    let hub = BridgeHub::new();
    let router = Router::build(cfg, hub.clone())?;
    let state = Arc::new(AppState { router, hub: hub.clone(), robot: None, started: Instant::now() });

    let probe = std::net::TcpListener::bind("127.0.0.1:0").map_err(|e| e.to_string())?;
    let addr = probe.local_addr().map_err(|e| e.to_string())?.to_string();
    drop(probe);
    let server = serve(state, &addr)?;
    let addr = server.server_addr().to_string();

    // The stand-in tab: takes the job and answers like a chat site would.
    let tab_hub = hub.clone();
    let tab = std::thread::spawn(move || {
        if let Some(job) = tab_hub.take_next("mock", Duration::from_secs(10)) {
            tab_hub.submit(job.id, Some(format!("tab answer to: {}", job.prompt)), None);
            true
        } else {
            false
        }
    });

    let body = r#"{"model":"web","messages":[{"role":"user","content":"selftest"}]}"#;
    let mut stream = std::net::TcpStream::connect(&addr).map_err(|e| e.to_string())?;
    use std::io::{Read, Write};
    write!(
        stream,
        "POST /v1/chat/completions HTTP/1.1\r\nHost: {addr}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
        body.len()
    )
    .map_err(|e| e.to_string())?;
    let mut response = String::new();
    stream.read_to_string(&mut response).map_err(|e| e.to_string())?;
    let answered = tab.join().map_err(|_| "tab thread panicked".to_string())?;

    println!("router: {addr}");
    println!("tab took a job: {answered}");
    println!("response: {}", response.lines().last().unwrap_or(""));
    if !response.contains("tab answer to: selftest") || !answered {
        return Err("selftest failed: the browser bridge did not deliver the answer".into());
    }
    println!("selftest OK: request -> bridge -> tab -> answer -> response");
    Ok(())
}
