//! Device state, screens and the constants the firmware hard-codes.

/// Firmware version these ports track (`FIRMWARE_VERSION` in the .ino).
pub const FIRMWARE_VERSION: &str = "0.9.0";
/// Text/UDP command port.
pub const UDP_PORT: u16 = 4210;
/// Speaker PCM port.
pub const SPEAKER_UDP_PORT: u16 = 4211;

/// `EgoState` from the firmware. Each state pulls one expression (see `setState`).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum EgoState {
    Booting,
    Idle,
    Listening,
    Thinking,
    Speaking,
    Focus,
    Music,
    Offline,
    Error,
}

impl EgoState {
    /// Names accepted by `STATE <NAME>` on the wire.
    pub fn as_wire(&self) -> &'static str {
        match self {
            EgoState::Booting => "BOOTING",
            EgoState::Idle => "IDLE",
            EgoState::Listening => "LISTENING",
            EgoState::Thinking => "THINKING",
            EgoState::Speaking => "SPEAKING",
            EgoState::Focus => "FOCUS",
            EgoState::Music => "MUSIC",
            EgoState::Offline => "OFFLINE",
            EgoState::Error => "ERROR",
        }
    }

    /// `stateName()` in the firmware: the label the status screen prints.
    pub fn as_label(&self) -> &'static str {
        match self {
            EgoState::Booting => "BOOTING",
            EgoState::Idle => "IDLE",
            EgoState::Listening => "LISTENING",
            EgoState::Thinking => "THINKING",
            EgoState::Speaking => "SPEAKING",
            EgoState::Focus => "FOCUS",
            EgoState::Music => "MUSIC",
            EgoState::Offline => "OFFLINE",
            EgoState::Error => "ERROR_STATE",
        }
    }

    pub fn parse(s: &str) -> Option<EgoState> {
        Some(match s {
            "BOOTING" => EgoState::Booting,
            "IDLE" => EgoState::Idle,
            "LISTENING" => EgoState::Listening,
            "THINKING" => EgoState::Thinking,
            "SPEAKING" => EgoState::Speaking,
            "FOCUS" => EgoState::Focus,
            "MUSIC" => EgoState::Music,
            "OFFLINE" => EgoState::Offline,
            "ERROR" => EgoState::Error,
            _ => return None,
        })
    }

    /// The expression `setState()` applies, and the emotion intensity it forces.
    pub fn expression(&self) -> &'static str {
        match self {
            EgoState::Booting => "curious",
            EgoState::Idle => "calm",
            EgoState::Listening => "listening",
            EgoState::Thinking => "thinking",
            EgoState::Speaking => "speaking",
            EgoState::Focus => "focused",
            EgoState::Music => "happy",
            EgoState::Offline => "concerned",
            EgoState::Error => "worried",
        }
    }

    pub fn intensity(&self) -> u8 {
        match self {
            EgoState::Booting => 100,
            EgoState::Idle => 82,
            EgoState::Listening => 92,
            EgoState::Thinking => 92,
            EgoState::Speaking => 100,
            EgoState::Focus => 88,
            EgoState::Music => 100,
            EgoState::Offline => 90,
            EgoState::Error => 100,
        }
    }
}

/// `ScreenMode` from the firmware.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Screen {
    Face,
    Clock,
    Status,
    Media,
}

impl Screen {
    pub fn as_wire(&self) -> &'static str {
        match self {
            Screen::Face => "FACE",
            Screen::Clock => "CLOCK",
            Screen::Status => "STATUS",
            Screen::Media => "MEDIA",
        }
    }

    pub fn parse(s: &str) -> Option<Screen> {
        Some(match s {
            "FACE" => Screen::Face,
            "CLOCK" => Screen::Clock,
            "STATUS" => Screen::Status,
            "MEDIA" => Screen::Media,
            _ => return None,
        })
    }
}
