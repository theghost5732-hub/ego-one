//! The text command grammar, ported line-for-line from the firmware's
//! `processHostCommand()` and `processSerialCommand()`.
//!
//! The grammar is deliberately dumb and whitespace-split: it is what the ESP32
//! parses in 128 bytes of RAM, so the host side has to match it exactly rather
//! than invent a nicer one.

use crate::state::{EgoState, Screen, UDP_PORT};

/// `static char serialBuffer[128]` / `udpTextBuffer[128]`: 127 usable bytes.
pub const MAX_COMMAND_LEN: usize = 127;

/// Expression name length cap from the firmware's `char name[40]`.
pub const MAX_EXPRESSION_NAME: usize = 39;
/// `char token[24]`.
pub const MAX_TOKEN_LEN: usize = 23;
/// `char ipText[16]`.
pub const MAX_IP_LEN: usize = 15;

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Command {
    Face(String),
    Emotion { name: String, intensity: u8 },
    Intensity(u8),
    Gaze { x: i8, y: i8 },
    Level(u8),
    State(EgoState),
    Screen(Screen),
    AudioHost { ip: String, port: u16, token: Option<String> },
    AudioHostRelease,
    AudioStart,
    AudioStop,
    TtsStart,
    TtsEnd,
    TtsAbort,
    SecurityOn,
    SecurityOff,
    SecurityStatus,
    SecurityReset,
    SecurityThreshold(u8),
    /// Serial-only: `WIFI <ssid>|<password>`.
    Wifi { ssid: String, password: String },
    /// Serial-only: `WIFI CLEAR`.
    WifiClear,
    Ping,
    Info,
    Help,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ProtoError {
    Empty,
    TooLong(usize),
    /// `ERR unknown command; send HELP`
    UnknownCommand(String),
    /// `ERR <detail>` — bad arity or out-of-range argument.
    BadArgs(&'static str),
}

impl std::fmt::Display for ProtoError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ProtoError::Empty => write!(f, "ERR empty command"),
            ProtoError::TooLong(n) => write!(f, "ERR command too long ({n} > {MAX_COMMAND_LEN})"),
            ProtoError::UnknownCommand(c) => write!(f, "ERR unknown command; send HELP ({c})"),
            ProtoError::BadArgs(d) => write!(f, "ERR {d}"),
        }
    }
}

impl std::error::Error for ProtoError {}

/// Parse a command the host sends to the device (`processHostCommand`).
pub fn parse_host_command(text: &str) -> Result<Command, ProtoError> {
    let text = text.trim_end_matches(['\r', '\n']);
    if text.is_empty() {
        return Err(ProtoError::Empty);
    }
    if text.len() > MAX_COMMAND_LEN {
        return Err(ProtoError::TooLong(text.len()));
    }

    // Exact matches first: the firmware compares these with strcmp().
    let exact = match text {
        "AUDIOHOST RELEASE" => Some(Command::AudioHostRelease),
        "AUDIO START" => Some(Command::AudioStart),
        "AUDIO STOP" => Some(Command::AudioStop),
        "TTS START" => Some(Command::TtsStart),
        "TTS END" => Some(Command::TtsEnd),
        "TTS ABORT" => Some(Command::TtsAbort),
        "SECURITY ON" => Some(Command::SecurityOn),
        "SECURITY OFF" => Some(Command::SecurityOff),
        "SECURITY STATUS" => Some(Command::SecurityStatus),
        "SECURITY RESET" => Some(Command::SecurityReset),
        "PING" => Some(Command::Ping),
        "INFO" => Some(Command::Info),
        "HELP" => Some(Command::Help),
        _ => None,
    };
    if let Some(cmd) = exact {
        return Ok(cmd);
    }

    if let Some(rest) = text.strip_prefix("FACE ") {
        return Ok(Command::Face(rest.to_string()));
    }

    if let Some(rest) = text.strip_prefix("EMOTION ") {
        let mut parts = rest.split_whitespace();
        let name = parts
            .next()
            .ok_or(ProtoError::BadArgs("unknown emotion"))?
            .to_string();
        if name.len() > MAX_EXPRESSION_NAME {
            return Err(ProtoError::BadArgs("unknown emotion"));
        }
        let intensity = match parts.next() {
            Some(v) => v
                .parse::<i32>()
                .map_err(|_| ProtoError::BadArgs("unknown emotion"))?
                .clamp(0, 100) as u8,
            None => 100,
        };
        return Ok(Command::Emotion { name, intensity });
    }

    if let Some(rest) = text.strip_prefix("INTENSITY ") {
        let v: i32 = rest
            .trim()
            .parse()
            .map_err(|_| ProtoError::BadArgs("use INTENSITY <0-100>"))?;
        return Ok(Command::Intensity(v.clamp(0, 100) as u8));
    }

    if let Some(rest) = text.strip_prefix("GAZE ") {
        let (x, y) = parse_int_pair(rest)
            .ok_or(ProtoError::BadArgs("use GAZE <x -8..8> <y -6..6>"))?;
        return Ok(Command::Gaze { x, y });
    }

    if let Some(rest) = text.strip_prefix("LEVEL ") {
        let v: i32 = rest
            .trim()
            .parse()
            .map_err(|_| ProtoError::BadArgs("use LEVEL <0-100>"))?;
        return Ok(Command::Level(v.clamp(0, 100) as u8));
    }

    if let Some(rest) = text.strip_prefix("STATE ") {
        let state = EgoState::parse(rest.trim())
            .ok_or(ProtoError::BadArgs("unknown state"))?;
        return Ok(Command::State(state));
    }

    if let Some(rest) = text.strip_prefix("SCREEN ") {
        let screen = Screen::parse(rest.trim()).ok_or(ProtoError::BadArgs("unknown screen"))?;
        return Ok(Command::Screen(screen));
    }

    if let Some(rest) = text.strip_prefix("AUDIOHOST ") {
        let mut parts = rest.split_whitespace();
        let ip = parts.next().ok_or(ProtoError::BadArgs(
            "use AUDIOHOST <IPv4> <port> [token]",
        ))?;
        let port_text = parts.next().ok_or(ProtoError::BadArgs(
            "use AUDIOHOST <IPv4> <port> [token]",
        ))?;
        let token = parts.next();
        let port: i32 = port_text
            .parse()
            .map_err(|_| ProtoError::BadArgs("use AUDIOHOST <IPv4> <port> [token]"))?;
        if !(1..=65535).contains(&port) || !is_ipv4(ip) || ip.len() > MAX_IP_LEN {
            return Err(ProtoError::BadArgs("use AUDIOHOST <IPv4> <port> [token]"));
        }
        if let Some(t) = token {
            if t.len() > MAX_TOKEN_LEN {
                return Err(ProtoError::BadArgs("use AUDIOHOST <IPv4> <port> [token]"));
            }
        }
        return Ok(Command::AudioHost {
            ip: ip.to_string(),
            port: port as u16,
            token: token.map(|t| t.to_string()),
        });
    }

    if let Some(rest) = text.strip_prefix("SECURITY THRESHOLD ") {
        let v: i32 = rest
            .trim()
            .parse()
            .map_err(|_| ProtoError::BadArgs("threshold range is 1..100"))?;
        if !(1..=100).contains(&v) {
            return Err(ProtoError::BadArgs("threshold range is 1..100"));
        }
        return Ok(Command::SecurityThreshold(v as u8));
    }

    Err(ProtoError::UnknownCommand(text.to_string()))
}

/// Parse a command from the serial console: `WIFI` is serial-only, everything
/// else falls through to the host grammar.
pub fn parse_serial_command(text: &str) -> Result<Command, ProtoError> {
    let text = text.trim_end_matches(['\r', '\n']);
    if let Some(rest) = text.strip_prefix("WIFI ") {
        if rest == "CLEAR" {
            return Ok(Command::WifiClear);
        }
        let (ssid, password) = rest
            .split_once('|')
            .ok_or(ProtoError::BadArgs("use WIFI <ssid>|<password> (password min 8 chars)"))?;
        if ssid.is_empty() || password.len() < 8 {
            return Err(ProtoError::BadArgs(
                "use WIFI <ssid>|<password> (password min 8 chars)",
            ));
        }
        return Ok(Command::Wifi {
            ssid: ssid.to_string(),
            password: password.to_string(),
        });
    }
    parse_host_command(text)
}

impl Command {
    /// Canonical wire form. `parse_host_command(cmd.to_wire())` round-trips.
    pub fn to_wire(&self) -> String {
        match self {
            Command::Face(name) => format!("FACE {name}"),
            Command::Emotion { name, intensity } => format!("EMOTION {name} {intensity}"),
            Command::Intensity(v) => format!("INTENSITY {v}"),
            Command::Gaze { x, y } => format!("GAZE {x} {y}"),
            Command::Level(v) => format!("LEVEL {v}"),
            Command::State(s) => format!("STATE {}", s.as_wire()),
            Command::Screen(s) => format!("SCREEN {}", s.as_wire()),
            Command::AudioHost { ip, port, token } => match token {
                Some(t) => format!("AUDIOHOST {ip} {port} {t}"),
                None => format!("AUDIOHOST {ip} {port}"),
            },
            Command::AudioHostRelease => "AUDIOHOST RELEASE".into(),
            Command::AudioStart => "AUDIO START".into(),
            Command::AudioStop => "AUDIO STOP".into(),
            Command::TtsStart => "TTS START".into(),
            Command::TtsEnd => "TTS END".into(),
            Command::TtsAbort => "TTS ABORT".into(),
            Command::SecurityOn => "SECURITY ON".into(),
            Command::SecurityOff => "SECURITY OFF".into(),
            Command::SecurityStatus => "SECURITY STATUS".into(),
            Command::SecurityReset => "SECURITY RESET".into(),
            Command::SecurityThreshold(v) => format!("SECURITY THRESHOLD {v}"),
            Command::Wifi { ssid, password } => format!("WIFI {ssid}|{password}"),
            Command::WifiClear => "WIFI CLEAR".into(),
            Command::Ping => "PING".into(),
            Command::Info => "INFO".into(),
            Command::Help => "HELP".into(),
        }
    }
}

/// `parseIntPair()`: exactly two integers separated by spaces, clamped.
fn parse_int_pair(text: &str) -> Option<(i8, i8)> {
    let mut it = text.split(' ');
    let a: i32 = it.next()?.parse().ok()?;
    let b: i32 = it.next()?.parse().ok()?;
    if it.next().is_some() {
        return None;
    }
    Some((a.clamp(-8, 8) as i8, b.clamp(-6, 6) as i8))
}

fn is_ipv4(text: &str) -> bool {
    let mut parts = text.split('.');
    let mut count = 0;
    for part in &mut parts {
        count += 1;
        if count > 4 || part.is_empty() || part.len() > 3 {
            return false;
        }
        if !part.bytes().all(|b| b.is_ascii_digit()) {
            return false;
        }
        match part.parse::<u16>() {
            Ok(v) if v <= 255 => {}
            _ => return false,
        }
    }
    count == 4
}

/// Default port for a bare `AUDIOHOST <ip>` claim, kept next to the parser so the
/// default and the firmware constant cannot drift apart.
pub const AUDIO_HOST_DEFAULT_PORT: u16 = UDP_PORT;

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_face() {
        assert_eq!(
            parse_host_command("FACE very_happy").unwrap(),
            Command::Face("very_happy".into())
        );
    }

    #[test]
    fn parses_emotion_with_and_without_intensity() {
        assert_eq!(
            parse_host_command("EMOTION love 55").unwrap(),
            Command::Emotion { name: "love".into(), intensity: 55 }
        );
        assert_eq!(
            parse_host_command("EMOTION love").unwrap(),
            Command::Emotion { name: "love".into(), intensity: 100 }
        );
    }

    #[test]
    fn clamps_intensity_and_level() {
        assert_eq!(parse_host_command("INTENSITY 400").unwrap(), Command::Intensity(100));
        assert_eq!(parse_host_command("INTENSITY -3").unwrap(), Command::Intensity(0));
        assert_eq!(parse_host_command("LEVEL 250").unwrap(), Command::Level(100));
    }

    #[test]
    fn gaze_clamps_to_the_firmware_ranges() {
        assert_eq!(
            parse_host_command("GAZE 12 -9").unwrap(),
            Command::Gaze { x: 8, y: -6 }
        );
        assert_eq!(parse_host_command("GAZE 3 2").unwrap(), Command::Gaze { x: 3, y: 2 });
    }

    #[test]
    fn gaze_rejects_a_single_number() {
        assert_eq!(
            parse_host_command("GAZE 3").unwrap_err(),
            ProtoError::BadArgs("use GAZE <x -8..8> <y -6..6>")
        );
    }

    #[test]
    fn parses_states_and_screens() {
        assert_eq!(
            parse_host_command("STATE SPEAKING").unwrap(),
            Command::State(EgoState::Speaking)
        );
        assert_eq!(
            parse_host_command("STATE NAP").unwrap_err(),
            ProtoError::BadArgs("unknown state")
        );
        assert_eq!(
            parse_host_command("SCREEN STATUS").unwrap(),
            Command::Screen(Screen::Status)
        );
    }

    #[test]
    fn parses_audiohost_forms() {
        assert_eq!(
            parse_host_command("AUDIOHOST 192.168.1.7 4210 s3cret").unwrap(),
            Command::AudioHost {
                ip: "192.168.1.7".into(),
                port: 4210,
                token: Some("s3cret".into())
            }
        );
        assert_eq!(
            parse_host_command("AUDIOHOST 192.168.1.7").unwrap_err(),
            ProtoError::BadArgs("use AUDIOHOST <IPv4> <port> [token]")
        );
        assert!(parse_host_command("AUDIOHOST 300.1.1.1 4210").is_err());
        assert_eq!(
            parse_host_command("AUDIOHOST RELEASE").unwrap(),
            Command::AudioHostRelease
        );
    }

    #[test]
    fn security_threshold_range_is_enforced() {
        assert_eq!(
            parse_host_command("SECURITY THRESHOLD 9").unwrap(),
            Command::SecurityThreshold(9)
        );
        assert!(parse_host_command("SECURITY THRESHOLD 0").is_err());
        assert!(parse_host_command("SECURITY THRESHOLD 101").is_err());
    }

    #[test]
    fn unknown_and_oversized_commands_are_rejected() {
        assert_eq!(
            parse_host_command("DANCE").unwrap_err(),
            ProtoError::UnknownCommand("DANCE".into())
        );
        let long = "FACE ".to_string() + &"a".repeat(200);
        assert!(matches!(parse_host_command(&long), Err(ProtoError::TooLong(_))));
        assert_eq!(parse_host_command("").unwrap_err(), ProtoError::Empty);
        // Whitespace-only text is not empty to the firmware: it reports an
        // unknown command, which is what the host should surface too.
        assert!(matches!(
            parse_host_command("   ").unwrap_err(),
            ProtoError::UnknownCommand(_)
        ));
    }

    #[test]
    fn wifi_is_serial_only() {
        assert!(parse_host_command("WIFI home|hunter22").is_err());
        assert_eq!(
            parse_serial_command("WIFI home|hunter22").unwrap(),
            Command::Wifi { ssid: "home".into(), password: "hunter22".into() }
        );
        assert!(parse_serial_command("WIFI home|short").is_err());
        assert_eq!(parse_serial_command("WIFI CLEAR").unwrap(), Command::WifiClear);
    }

    #[test]
    fn wire_round_trip() {
        let cmds = [
            Command::Face("silly".into()),
            Command::Emotion { name: "shy".into(), intensity: 42 },
            Command::Gaze { x: -4, y: 3 },
            Command::State(EgoState::Focus),
            Command::AudioHost { ip: "10.0.0.2".into(), port: 5000, token: None },
            Command::SecurityThreshold(12),
            Command::TtsEnd,
            Command::Ping,
        ];
        for cmd in cmds {
            let wire = cmd.to_wire();
            assert_eq!(parse_host_command(&wire).unwrap(), cmd, "wire={wire}");
        }
    }
}
