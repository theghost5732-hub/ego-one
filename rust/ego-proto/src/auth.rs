//! Host pairing and the `AUTH <token>` prefix, ported from the firmware's
//! `processUdpCommand()`.
//!
//! The rules, in the firmware's own order:
//! 1. The first `AUDIOHOST` claim binds a host IP (and optional token). After
//!    that, anything from another LAN source is dropped except `PING`.
//! 2. When a token is bound, every command must arrive as `AUTH <token> <cmd>`,
//!    except `AUDIOHOST ...` (it carries its token inline) and `PING`.
//! 3. Serial is physical access and is always allowed.

use crate::command::{parse_host_command, Command, ProtoError};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HostBinding {
    /// `audioHostIp`: `None` means unpaired.
    pub ip: Option<String>,
    /// `audioHostPort`.
    pub port: u16,
    /// `audioHostToken`: `None` or `Some("")` means no token.
    pub token: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum DropReason {
    /// `[NET] command from unpaired sender ignored`
    UnpairedSender,
    /// `[NET] command missing AUTH prefix ignored`
    MissingAuth,
    /// `[NET] command with bad token ignored`
    BadToken,
    /// The text itself did not parse.
    Malformed(ProtoError),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Verdict {
    Deliver(Command),
    Drop(DropReason),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ClaimError {
    /// `ERR token mismatch`
    TokenMismatch,
    /// `ERR cannot re-pair during speaker playback`
    SpeakerBusy,
    /// `ERR use AUDIOHOST <IPv4> <port> [token]`
    Malformed,
}

impl HostBinding {
    pub fn unpaired() -> Self {
        HostBinding { ip: None, port: crate::state::UDP_PORT, token: None }
    }

    pub fn paired(ip: impl Into<String>, port: u16, token: Option<String>) -> Self {
        HostBinding { ip: Some(ip.into()), port, token }
    }

    pub fn is_paired(&self) -> bool {
        self.ip.is_some()
    }

    fn has_token(&self) -> bool {
        matches!(&self.token, Some(t) if !t.is_empty())
    }

    /// Decide what to do with one UDP datagram's command text.
    pub fn authorize(&self, source_ip: &str, text: &str) -> Verdict {
        // 1. Sender must be the bound host, unless it is just saying hello.
        if let Some(bound) = &self.ip {
            if bound != source_ip && text != "PING" {
                return Verdict::Drop(DropReason::UnpairedSender);
            }
        }

        // 2. Token gate.
        if self.has_token() {
            if let Some(rest) = text.strip_prefix("AUTH ") {
                let (token, command) = match rest.split_once(' ') {
                    Some((t, c)) => (t, c),
                    None => return Verdict::Drop(DropReason::BadToken),
                };
                if Some(token) != self.token.as_deref() {
                    return Verdict::Drop(DropReason::BadToken);
                }
                return match parse_host_command(command) {
                    Ok(cmd) => Verdict::Deliver(cmd),
                    Err(e) => Verdict::Drop(DropReason::Malformed(e)),
                };
            }
            let exempt = text.starts_with("AUDIOHOST ") || text == "PING";
            if !exempt {
                return Verdict::Drop(DropReason::MissingAuth);
            }
        }

        match parse_host_command(text) {
            Ok(cmd) => Verdict::Deliver(cmd),
            Err(e) => Verdict::Drop(DropReason::Malformed(e)),
        }
    }

    /// Apply an `AUDIOHOST` claim. Mirrors the firmware's guards: a bound token
    /// must be presented again, and pairing is refused mid-playback.
    pub fn claim(
        &mut self,
        ip: &str,
        port: u16,
        token: Option<&str>,
        speaker_active: bool,
    ) -> Result<(), ClaimError> {
        if speaker_active {
            return Err(ClaimError::SpeakerBusy);
        }
        if self.has_token() {
            let presented = token.unwrap_or("");
            if Some(presented) != self.token.as_deref() {
                return Err(ClaimError::TokenMismatch);
            }
        }
        self.ip = Some(ip.to_string());
        self.port = port;
        self.token = match token {
            Some(t) if !t.is_empty() => Some(t.to_string()),
            _ => None,
        };
        Ok(())
    }

    /// `AUDIOHOST RELEASE`.
    pub fn release(&mut self) {
        self.ip = None;
        self.port = crate::state::UDP_PORT;
        self.token = None;
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::state::EgoState;

    fn paired_with_token() -> HostBinding {
        HostBinding::paired("192.168.1.7", 4210, Some("s3cret".into()))
    }

    #[test]
    fn unpaired_accepts_commands_from_anyone() {
        let b = HostBinding::unpaired();
        assert_eq!(
            b.authorize("10.0.0.9", "FACE happy"),
            Verdict::Deliver(Command::Face("happy".into()))
        );
    }

    #[test]
    fn other_senders_may_only_ping_once_paired() {
        let b = paired_with_token();
        assert_eq!(
            b.authorize("10.0.0.9", "PING"),
            Verdict::Deliver(Command::Ping)
        );
        assert_eq!(
            b.authorize("10.0.0.9", "TTS ABORT"),
            Verdict::Drop(DropReason::UnpairedSender)
        );
    }

    #[test]
    fn bound_host_needs_the_auth_prefix() {
        let b = paired_with_token();
        assert_eq!(
            b.authorize("192.168.1.7", "FACE love"),
            Verdict::Drop(DropReason::MissingAuth)
        );
        assert_eq!(
            b.authorize("192.168.1.7", "AUTH s3cret FACE love"),
            Verdict::Deliver(Command::Face("love".into()))
        );
    }

    #[test]
    fn wrong_token_is_dropped() {
        let b = paired_with_token();
        assert_eq!(
            b.authorize("192.168.1.7", "AUTH hunter2 FACE love"),
            Verdict::Drop(DropReason::BadToken)
        );
        // A bare "AUTH" has no prefix space, so the firmware never treats it as
        // an auth attempt at all: it falls through to "missing AUTH prefix".
        assert_eq!(
            b.authorize("192.168.1.7", "AUTH"),
            Verdict::Drop(DropReason::MissingAuth)
        );
    }

    #[test]
    fn audiohost_and_ping_skip_the_auth_prefix() {
        let b = paired_with_token();
        assert!(matches!(
            b.authorize("192.168.1.7", "AUDIOHOST 192.168.1.7 4210 s3cret"),
            Verdict::Deliver(Command::AudioHost { .. })
        ));
        assert_eq!(b.authorize("192.168.1.7", "PING"), Verdict::Deliver(Command::Ping));
    }

    #[test]
    fn malformed_text_inside_auth_is_reported() {
        let b = paired_with_token();
        assert!(matches!(
            b.authorize("192.168.1.7", "AUTH s3cret STATE NAP"),
            Verdict::Drop(DropReason::Malformed(_))
        ));
    }

    #[test]
    fn claim_binds_and_then_guards_the_token() {
        let mut b = HostBinding::unpaired();
        b.claim("192.168.1.7", 4210, Some("s3cret"), false).unwrap();
        assert_eq!(b.ip.as_deref(), Some("192.168.1.7"));
        assert_eq!(
            b.claim("192.168.1.8", 4210, Some("other"), false),
            Err(ClaimError::TokenMismatch)
        );
        b.claim("192.168.1.8", 5000, Some("s3cret"), false).unwrap();
        assert_eq!(b.ip.as_deref(), Some("192.168.1.8"));
        assert_eq!(b.port, 5000);
    }

    #[test]
    fn claim_refused_while_speaking() {
        let mut b = HostBinding::unpaired();
        assert_eq!(
            b.claim("192.168.1.7", 4210, None, true),
            Err(ClaimError::SpeakerBusy)
        );
    }

    #[test]
    fn release_clears_the_binding() {
        let mut b = paired_with_token();
        b.release();
        assert!(!b.is_paired());
        assert_eq!(b.token, None);
        assert_eq!(
            b.authorize("10.0.0.9", "STATE IDLE"),
            Verdict::Deliver(Command::State(EgoState::Idle))
        );
    }
}
