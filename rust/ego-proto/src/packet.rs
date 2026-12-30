//! The two UDP binary formats the firmware speaks.
//!
//! Both are little-endian, magic-prefixed, and carry a 16-bit sequence number:
//!
//! ```text
//! mic capture   (device -> host, port 4210):  "EGA1" | seq u16 | count u16 | count * i16 PCM
//! speaker audio (host -> device, port 4211):  "EGT1" | seq u16 | count u16 | count * u8 DAC
//! ```
//!
//! One mic packet is 10 ms of 16 kHz mono audio (160 samples); one speaker packet
//! is 320 samples of 16 kHz unsigned 8-bit DAC data.

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum PacketError {
    /// Fewer than 9 bytes: the firmware drops anything under 9.
    TooShort(usize),
    /// Magic bytes did not match the expected kind.
    BadMagic([u8; 4]),
    /// Header count disagrees with the datagram length.
    LengthMismatch { declared: usize, available: usize },
}

impl std::fmt::Display for PacketError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            PacketError::TooShort(n) => write!(f, "packet too short: {n} bytes"),
            PacketError::BadMagic(m) => write!(f, "bad magic {:?}", String::from_utf8_lossy(m)),
            PacketError::LengthMismatch { declared, available } => {
                write!(f, "declared {declared} samples but {available} available")
            }
        }
    }
}

impl std::error::Error for PacketError {}

pub const MIC_MAGIC: [u8; 4] = *b"EGA1";
pub const SPEAKER_MAGIC: [u8; 4] = *b"EGT1";
/// 24-byte 802.11 header + 2-byte reason + 4-byte FCS, the firmware's floor.
const HEADER_LEN: usize = 8;
/// `MIC_SAMPLES_PER_PACKET`
pub const MIC_SAMPLES_PER_PACKET: usize = 160;
/// `SPEAKER_SAMPLES_PER_PACKET`
pub const SPEAKER_SAMPLES_PER_PACKET: usize = 320;

/// `EGA1` mic capture packet.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct MicPacket {
    pub sequence: u16,
    pub samples: Vec<i16>,
}

impl MicPacket {
    pub fn encode(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(HEADER_LEN + self.samples.len() * 2);
        out.extend_from_slice(&MIC_MAGIC);
        out.extend_from_slice(&self.sequence.to_le_bytes());
        out.extend_from_slice(&(self.samples.len() as u16).to_le_bytes());
        for s in &self.samples {
            out.extend_from_slice(&s.to_le_bytes());
        }
        out
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, PacketError> {
        let (seq, count) = decode_header(bytes, &MIC_MAGIC)?;
        let available = (bytes.len() - HEADER_LEN) / 2;
        if count > available {
            return Err(PacketError::LengthMismatch { declared: count, available });
        }
        let samples = (0..count)
            .map(|i| {
                let o = HEADER_LEN + i * 2;
                i16::from_le_bytes([bytes[o], bytes[o + 1]])
            })
            .collect();
        Ok(MicPacket { sequence: seq, samples })
    }

    /// Peak absolute sample value, the cheapest loudness proxy for a mouth level.
    pub fn peak(&self) -> u16 {
        self.samples
            .iter()
            .map(|s| s.unsigned_abs())
            .max()
            .unwrap_or(0)
    }
}

/// `EGT1` speaker packet (unsigned 8-bit DAC samples).
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct SpeakerPacket {
    pub sequence: u16,
    pub samples: Vec<u8>,
}

impl SpeakerPacket {
    pub fn encode(&self) -> Vec<u8> {
        let mut out = Vec::with_capacity(HEADER_LEN + self.samples.len());
        out.extend_from_slice(&SPEAKER_MAGIC);
        out.extend_from_slice(&self.sequence.to_le_bytes());
        out.extend_from_slice(&(self.samples.len() as u16).to_le_bytes());
        out.extend_from_slice(&self.samples);
        out
    }

    pub fn decode(bytes: &[u8]) -> Result<Self, PacketError> {
        let (seq, count) = decode_header(bytes, &SPEAKER_MAGIC)?;
        let available = bytes.len() - HEADER_LEN;
        if count > available {
            return Err(PacketError::LengthMismatch { declared: count, available });
        }
        Ok(SpeakerPacket { sequence: seq, samples: bytes[HEADER_LEN..HEADER_LEN + count].to_vec() })
    }

    /// Build a packet from signed PCM by mapping to the DAC's 0..=255 range.
    pub fn from_pcm(sequence: u16, pcm: &[i16]) -> Self {
        let samples = pcm
            .iter()
            .map(|s| ((*s as i32 + 32768) >> 8).clamp(0, 255) as u8)
            .collect();
        SpeakerPacket { sequence, samples }
    }
}

fn decode_header(bytes: &[u8], magic: &[u8; 4]) -> Result<(u16, usize), PacketError> {
    if bytes.len() < 9 {
        return Err(PacketError::TooShort(bytes.len()));
    }
    let mut got = [0u8; 4];
    got.copy_from_slice(&bytes[0..4]);
    if &got != magic {
        return Err(PacketError::BadMagic(got));
    }
    let seq = u16::from_le_bytes([bytes[4], bytes[5]]);
    let count = u16::from_le_bytes([bytes[6], bytes[7]]);
    Ok((seq, count as usize))
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SeqEvent {
    /// First packet, or exactly the expected next one.
    InOrder,
    /// One or more packets never arrived.
    Gap(u16),
    /// A packet we already saw (a retransmit or a duplicated datagram).
    Duplicate,
    /// Older than the newest packet seen: the LAN reordered them.
    Reordered,
}

/// Tracks a 16-bit sequence stream and classifies each arrival. The firmware
/// keeps the same counters (`audioPacketsDropped`, `speakerPacketsDropped`).
#[derive(Debug, Default, Clone)]
pub struct SeqTracker {
    newest: Option<u16>,
    gaps: u32,
    duplicates: u32,
    reordered: u32,
    seen: u32,
}

impl SeqTracker {
    pub fn new() -> Self {
        SeqTracker::default()
    }

    pub fn observe(&mut self, seq: u16) -> SeqEvent {
        self.seen += 1;
        let event = match self.newest {
            None => {
                self.newest = Some(seq);
                SeqEvent::InOrder
            }
            Some(newest) => {
                let delta = seq.wrapping_sub(newest);
                if delta == 0 {
                    self.duplicates += 1;
                    SeqEvent::Duplicate
                } else if delta < 0x8000 {
                    self.newest = Some(seq);
                    if delta > 1 {
                        self.gaps += 1;
                        SeqEvent::Gap(delta - 1)
                    } else {
                        SeqEvent::InOrder
                    }
                } else {
                    self.reordered += 1;
                    SeqEvent::Reordered
                }
            }
        };
        event
    }

    pub fn gaps(&self) -> u32 {
        self.gaps
    }

    pub fn duplicates(&self) -> u32 {
        self.duplicates
    }

    pub fn reordered(&self) -> u32 {
        self.reordered
    }

    pub fn seen(&self) -> u32 {
        self.seen
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mic_packet_round_trip() {
        let pkt = MicPacket {
            sequence: 7,
            samples: (0..MIC_SAMPLES_PER_PACKET).map(|i| (i as i16 - 80) * 100).collect(),
        };
        let bytes = pkt.encode();
        assert_eq!(&bytes[0..4], b"EGA1");
        assert_eq!(bytes.len(), 8 + MIC_SAMPLES_PER_PACKET * 2);
        assert_eq!(MicPacket::decode(&bytes).unwrap(), pkt);
    }

    #[test]
    fn speaker_packet_round_trip_and_pcm_mapping() {
        let pcm: Vec<i16> = vec![0, 32767, -32768, 1000];
        let pkt = SpeakerPacket::from_pcm(3, &pcm);
        assert_eq!(pkt.samples, vec![128, 255, 0, 131]);
        let bytes = pkt.encode();
        assert_eq!(&bytes[0..4], b"EGT1");
        assert_eq!(SpeakerPacket::decode(&bytes).unwrap(), pkt);
    }

    #[test]
    fn short_and_wrong_magic_packets_are_rejected() {
        assert_eq!(MicPacket::decode(&[0u8; 8]).unwrap_err(), PacketError::TooShort(8));
        let mut bad = MicPacket { sequence: 1, samples: vec![0; 4] }.encode();
        bad[0] = b'X';
        assert!(matches!(MicPacket::decode(&bad), Err(PacketError::BadMagic(_))));
        // A mic packet is not a speaker packet.
        let mic = MicPacket { sequence: 1, samples: vec![0; 4] }.encode();
        assert!(matches!(SpeakerPacket::decode(&mic), Err(PacketError::BadMagic(_))));
    }

    #[test]
    fn declared_count_beyond_the_datagram_is_rejected() {
        let mut bytes = MicPacket { sequence: 1, samples: vec![0; 2] }.encode();
        bytes[6] = 9; // claim 9 samples, ship 2
        assert_eq!(
            MicPacket::decode(&bytes).unwrap_err(),
            PacketError::LengthMismatch { declared: 9, available: 2 }
        );
    }

    #[test]
    fn sequence_tracker_classifies_arrivals() {
        let mut t = SeqTracker::new();
        assert_eq!(t.observe(10), SeqEvent::InOrder);
        assert_eq!(t.observe(11), SeqEvent::InOrder);
        assert_eq!(t.observe(14), SeqEvent::Gap(2));
        assert_eq!(t.observe(14), SeqEvent::Duplicate);
        assert_eq!(t.observe(13), SeqEvent::Reordered);
        assert_eq!(t.gaps(), 1);
        assert_eq!(t.duplicates(), 1);
        assert_eq!(t.reordered(), 1);
        assert_eq!(t.seen(), 5);
    }

    #[test]
    fn sequence_wraps_at_16_bits() {
        let mut t = SeqTracker::new();
        assert_eq!(t.observe(65534), SeqEvent::InOrder);
        assert_eq!(t.observe(65535), SeqEvent::InOrder);
        assert_eq!(t.observe(0), SeqEvent::InOrder);
        assert_eq!(t.observe(2), SeqEvent::Gap(1));
    }

    #[test]
    fn peak_tracks_loudness() {
        let pkt = MicPacket { sequence: 0, samples: vec![10, -300, 40] };
        assert_eq!(pkt.peak(), 300);
    }
}
