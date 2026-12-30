//! The robot side of the bridge: send EGO One the same text commands the firmware
//! parses over UDP, so a chat request can drive the face.
//!
//! This is what makes `ego-router` a host bridge rather than a chat proxy: while a
//! model is thinking the face looks thoughtful, and when the answer arrives it
//! speaks.

use std::net::{SocketAddr, ToSocketAddrs, UdpSocket};
use std::sync::Mutex;

use ego_proto::{Command, EgoState, HostBinding};

pub struct RobotHandle {
    addr: SocketAddr,
    token: Option<String>,
    socket: Mutex<UdpSocket>,
}

impl RobotHandle {
    pub fn connect(addr: &str, token: Option<String>) -> Result<Self, String> {
        let addr: SocketAddr = addr
            .to_socket_addrs()
            .map_err(|e| format!("robot address {addr}: {e}"))?
            .next()
            .ok_or_else(|| format!("robot address {addr} did not resolve"))?;
        let socket = UdpSocket::bind("0.0.0.0:0").map_err(|e| format!("udp bind: {e}"))?;
        Ok(RobotHandle { addr, token, socket: Mutex::new(socket) })
    }

    pub fn addr(&self) -> SocketAddr {
        self.addr
    }

    /// Send raw command text, adding the `AUTH` prefix when a token is configured.
    pub fn send_text(&self, text: &str) -> std::io::Result<usize> {
        let payload = match &self.token {
            Some(t) if !t.is_empty() => format!("AUTH {t} {text}"),
            _ => text.to_string(),
        };
        self.socket.lock().unwrap().send_to(payload.as_bytes(), self.addr)
    }

    pub fn send(&self, cmd: &Command) -> std::io::Result<usize> {
        self.send_text(&cmd.to_wire())
    }

    /// `STATE <s>` plus the expression that state pulls, mirroring `setState()`.
    pub fn set_state(&self, state: EgoState) -> std::io::Result<()> {
        self.send_text(&format!("STATE {}", state.as_wire()))?;
        self.send_text(&format!("FACE {}", state.expression()))?;
        Ok(())
    }

    pub fn ping(&self) -> std::io::Result<()> {
        self.send_text("PING").map(|_| ())
    }

    /// The binding this host would have on the device, for `INFO`-style reporting.
    pub fn binding(&self) -> HostBinding {
        HostBinding::paired(self.addr.ip().to_string(), self.addr.port(), self.token.clone())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::Duration;

    fn listener() -> (UdpSocket, String) {
        let sock = UdpSocket::bind("127.0.0.1:0").unwrap();
        sock.set_read_timeout(Some(Duration::from_secs(2))).unwrap();
        let addr = sock.local_addr().unwrap().to_string();
        (sock, addr)
    }

    fn recv(sock: &UdpSocket) -> String {
        let mut buf = [0u8; 256];
        let n = sock.recv(&mut buf).unwrap();
        String::from_utf8_lossy(&buf[..n]).to_string()
    }

    #[test]
    fn set_state_sends_state_and_face() {
        let (sock, addr) = listener();
        let robot = RobotHandle::connect(&addr, None).unwrap();
        robot.set_state(EgoState::Thinking).unwrap();
        assert_eq!(recv(&sock), "STATE THINKING");
        assert_eq!(recv(&sock), "FACE thinking");
    }

    #[test]
    fn a_token_prefixes_every_command() {
        let (sock, addr) = listener();
        let robot = RobotHandle::connect(&addr, Some("s3cret".into())).unwrap();
        robot.set_state(EgoState::Speaking).unwrap();
        assert_eq!(recv(&sock), "AUTH s3cret STATE SPEAKING");
        assert_eq!(recv(&sock), "AUTH s3cret FACE speaking");
    }

    #[test]
    fn the_binding_matches_what_the_device_would_accept() {
        let (_sock, addr) = listener();
        let robot = RobotHandle::connect(&addr, Some("t".into())).unwrap();
        let b = robot.binding();
        assert!(b.is_paired());
        assert_eq!(b.token.as_deref(), Some("t"));
    }
}
