//! `ego-router` — the EGO One host bridge.
//!
//! One interface (`Provider::complete`) over two very different kinds of model:
//! an API endpoint, or a browser tab with no API at all. `Router` maps a model name
//! to an ordered chain and walks it, so a local mock can answer when the network or
//! the tab is not there.

pub mod bridge;
pub mod config;
pub mod provider;
pub mod robot;
pub mod server;

pub use bridge::{BridgeError, BridgeHub};
pub use config::{ProviderConfig, RouterConfig};
pub use provider::{
    ApiProvider, BrowserProvider, ChatMessage, ChatRequest, ChatResponse, MockProvider, Provider,
    ProviderError, Router, RouterError,
};
pub use robot::RobotHandle;
pub use server::{serve, AppState};
