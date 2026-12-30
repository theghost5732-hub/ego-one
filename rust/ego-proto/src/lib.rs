//! `ego-proto` — the EGO One wire protocol, ported out of the Arduino firmware so a
//! host program (the router, a test rig, a phone) can speak it without the board.
//!
//! Everything here mirrors `firmware/EGO_One_Alpha_v0_9_0/EGO_One_Alpha_v0_9_0.ino`:
//! the text command grammar (`processHostCommand`, `processUdpCommand`), the host
//! pairing/token rules, and the two UDP packet formats (`EGA1` mic capture, `EGT1`
//! speaker playback). No dependencies, no std-only tricks — it builds for a host and
//! for `no_std` targets that have `alloc`.
//!
//! ```
//! use ego_proto::{Command, EgoState, HostBinding, Verdict};
//!
//! let cmd = ego_proto::parse_host_command("STATE THINKING").unwrap();
//! assert_eq!(cmd, Command::State(EgoState::Thinking));
//! assert_eq!(EgoState::Thinking.expression(), "thinking");
//!
//! // A paired device with a token: only the bound IP, and only with AUTH.
//! let binding = HostBinding::paired("192.168.1.7", 4210, Some("s3cret".into()));
//! assert!(matches!(binding.authorize("10.0.0.9", "FACE happy"), Verdict::Drop(_)));
//! assert!(matches!(
//!     binding.authorize("192.168.1.7", "AUTH s3cret FACE happy"),
//!     Verdict::Deliver(_)
//! ));
//! ```

pub mod auth;
pub mod command;
pub mod packet;
pub mod state;

pub use auth::{DropReason, HostBinding, Verdict};
pub use command::{parse_host_command, parse_serial_command, Command, ProtoError, MAX_COMMAND_LEN};
pub use packet::{
    MicPacket, PacketError, SeqEvent, SeqTracker, SpeakerPacket, MIC_MAGIC, SPEAKER_MAGIC,
};
pub use state::{EgoState, Screen, FIRMWARE_VERSION, SPEAKER_UDP_PORT, UDP_PORT};

/// Reply the firmware sends back over UDP for `PING` (see the firmware's PING branch).
pub fn pong(ip: &str, mic: bool, spk: bool, sec: bool) -> String {
    format!(
        "PONG EGO_ONE {} {} MIC={} SPK={} SEC={}",
        FIRMWARE_VERSION,
        ip,
        mic as u8,
        spk as u8,
        sec as u8
    )
}
