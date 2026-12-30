//! The v1.0.0 expression library, transcribed field for field from `kPresets[]`.

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum Mouth {
    Neutral = 0,
    Flat,
    Smile,
    SmallSmile,
    Frown,
    Open,
    Grin,
    OShape,
    Wave,
    Smirk,
}

pub const MOUTH_NAMES: [&str; 10] = [
    "neutral", "flat", "smile", "small_smile", "frown", "open", "grin", "o_shape", "wave", "smirk",
];

#[derive(Debug, Clone, Copy)]
pub struct Preset {
    pub name: &'static str,
    pub lid_open: i8,
    pub eye_width: i8,
    pub gaze_x: i8,
    pub gaze_y: i8,
    pub brow_raise: i8,
    pub brow_angle: i8,
    pub squint: i8,
    pub upper_lid: i8,
    pub pupil: i8,
    pub mouth_curve: i8,
    pub mouth_open: i8,
    pub mouth_width: i8,
    pub asym: i8,
    pub flags: u8,
    pub mouth: Mouth,
}

pub const FLAG_HEART_EYES: u8 = 0x01;
pub const FLAG_CLOSED_HAPPY: u8 = 0x02;
pub const FLAG_WINK_LEFT: u8 = 0x04;
pub const FLAG_WINK_RIGHT: u8 = 0x08;

macro_rules! p {
    ($name:literal, $lid:expr, $w:expr, $gx:expr, $gy:expr, $br:expr, $ba:expr, $sq:expr,
     $ul:expr, $pu:expr, $mc:expr, $mo:expr, $mw:expr, $as:expr, $flags:expr, $mouth:ident) => {
        Preset {
            name: $name,
            lid_open: $lid,
            eye_width: $w,
            gaze_x: $gx,
            gaze_y: $gy,
            brow_raise: $br,
            brow_angle: $ba,
            squint: $sq,
            upper_lid: $ul,
            pupil: $pu,
            mouth_curve: $mc,
            mouth_open: $mo,
            mouth_width: $mw,
            asym: $as,
            flags: $flags,
            mouth: Mouth::$mouth,
        }
    };
}

pub const PRESETS: [Preset; 50] = [
    p!("neutral", 84, 26, 0, 0, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0, Neutral),
    p!("happy", 74, 28, 0, -1, 4, 1, 2, 0, 2, 6, 1, 19, 0, 0, Smile),
    p!("very_happy", 62, 30, 0, -1, 6, 2, 3, 0, 3, 8, 2, 21, 1, 0, Grin),
    p!("excited", 100, 28, 0, -2, 7, 2, 0, 0, 5, 7, 3, 19, 1, 0, Open),
    p!("delighted", 84, 28, 3, -1, 6, 2, 2, 0, 3, 7, 2, 19, 3, 0, Grin),
    p!("curious", 94, 24, 5, -1, 5, 3, 1, 0, 2, 4, 0, 16, 4, 0, SmallSmile),
    p!("very_curious", 100, 26, 7, -3, 7, 4, 0, 0, 4, 0, 3, 13, 5, 0, OShape),
    p!("thinking", 62, 23, 4, -4, 2, -2, 2, 1, 0, 0, 0, 15, 2, 0, Flat),
    p!("deep_thinking", 46, 21, -4, -4, -1, -3, 4, 2, -2, -2, 0, 14, 1, 0, Flat),
    p!("listening", 98, 27, 0, 0, 4, 0, 0, 0, 3, 1, 0, 16, 0, 0, Neutral),
    p!("attentive", 96, 26, 2, -1, 5, 1, 1, 0, 2, 3, 0, 16, 1, 0, SmallSmile),
    p!("speaking", 84, 26, 0, 0, 1, 0, 0, 0, 0, 3, 3, 15, 0, 0, Open),
    p!("whispering", 58, 22, 2, 1, 0, -1, 2, 1, -1, 2, 1, 12, 1, 0, OShape),
    p!("confused", 74, 24, -5, 0, 6, 4, 1, 0, 0, -3, 0, 16, 6, 0, Wave),
    p!("very_confused", 54, 23, 5, 1, -3, -4, 4, 2, 2, 0, 2, 13, 7, 0, OShape),
    p!("surprised", 100, 28, 0, -1, 8, 3, 0, 0, 6, 2, 3, 14, 0, 0, OShape),
    p!("shocked", 100, 31, 0, 0, 9, 4, 0, 0, 7, 0, 4, 16, 0, 0, Open),
    p!("sad", 58, 25, 0, 3, -6, -3, 3, 2, -2, -6, 0, 16, 1, 0, Frown),
    p!("very_sad", 40, 24, -1, 4, -8, -4, 5, 3, -3, -8, 0, 16, 2, 0, Frown),
    p!("worried", 66, 23, 0, 2, 4, 3, 3, 1, -1, -4, 0, 14, 2, 0, Frown),
    p!("concerned", 74, 24, -2, 1, 3, 2, 2, 1, -1, -3, 0, 15, 2, 0, Wave),
    p!("sleepy", 24, 26, 0, 3, -2, -1, 6, 4, -2, 0, 0, 13, 0, 0, Neutral),
    p!("very_sleepy", 8, 25, 0, 4, -4, -2, 8, 6, -2, -1, 0, 13, 0, 0, Flat),
    p!("waking_up", 48, 25, 0, 2, 3, 1, 3, 2, 2, 0, 2, 13, 0, 0, OShape),
    p!("focused", 56, 29, 0, 0, -6, -5, 3, 2, 2, 0, 0, 14, 0, 0, Flat),
    p!("determined", 64, 29, 0, -1, -6, -6, 2, 1, 2, 2, 0, 16, 0, 0, Flat),
    p!("playful", 80, 26, 5, -1, 5, 2, 1, 0, 3, 6, 1, 17, 4, 0, Smile),
    p!("mischievous", 52, 27, 6, 1, -2, 3, 4, 2, 2, 5, 1, 16, 6, 0, Smirk),
    p!("shy", 48, 22, -5, 3, 2, 2, 3, 1, 0, 4, 0, 13, 3, 0, SmallSmile),
    p!("proud", 72, 28, 0, -3, 6, 1, 1, 0, 3, 7, 2, 19, 0, 0, Grin),
    p!("love", 84, 27, 0, 0, 4, 1, 1, 0, 4, 7, 1, 19, 0, FLAG_HEART_EYES, Smile),
    p!("grateful", 76, 25, 0, 2, 3, 1, 2, 0, 1, 6, 1, 16, 0, 0, Smile),
    p!("relieved", 66, 25, 0, 1, 2, 1, 3, 1, 1, 5, 0, 16, 0, 0, SmallSmile),
    p!("bored", 38, 27, 3, 2, -2, -1, 5, 3, -1, 0, 0, 14, 0, 0, Flat),
    p!("unimpressed", 46, 28, -3, 1, -4, -5, 4, 3, 0, -1, 0, 16, 0, 0, Flat),
    p!("annoyed", 58, 26, 0, 0, -5, -6, 3, 2, 1, -3, 0, 14, 0, 0, Frown),
    p!("angry", 62, 28, 0, 1, -8, -8, 3, 2, 2, -4, 0, 14, 0, 0, Frown),
    p!("furious", 54, 31, 0, 1, -9, -9, 3, 3, 3, 0, 4, 15, 1, 0, Open),
    p!("suspicious", 50, 23, 6, 0, -3, 2, 4, 2, 1, 0, 0, 13, 5, 0, Flat),
    p!("skeptical", 52, 25, 5, 0, 3, 3, 3, 1, 1, -1, 0, 14, 7, 0, Wave),
    p!("embarrassed", 44, 23, -4, 3, 3, 2, 3, 1, 0, 4, 1, 14, 5, 0, SmallSmile),
    p!("nervous", 56, 23, -5, -1, 4, 2, 3, 1, 1, -2, 1, 14, 5, 0, Wave),
    p!("scared", 98, 25, 0, 2, 7, 4, 0, 0, 6, 2, 3, 13, 2, 0, OShape),
    p!("tired", 36, 25, 1, 3, -3, -1, 6, 4, -2, -2, 0, 14, 1, 0, Frown),
    p!("calm", 86, 26, 0, 0, 1, 0, 1, 0, 0, 2, 0, 15, 0, 0, SmallSmile),
    p!("serious", 66, 23, 0, 0, -3, -4, 2, 1, 0, 0, 0, 14, 0, 0, Flat),
    p!("silly", 92, 25, -5, -2, 5, 3, 1, 0, 3, 5, 2, 14, 6, 0, OShape),
    p!("laughing", 26, 28, 0, 1, 6, 2, 0, 0, 3, 8, 4, 22, 0, FLAG_CLOSED_HAPPY, Grin),
    p!("wink_left", 78, 27, 0, 0, 4, 1, 1, 0, 2, 6, 1, 16, 0, FLAG_WINK_LEFT, Smile),
    p!("wink_right", 78, 27, 0, 0, 4, 1, 1, 0, 2, 6, 1, 16, 0, FLAG_WINK_RIGHT, Smile),
];

pub const PRESET_COUNT: usize = PRESETS.len();

pub fn find_expression(name: &str) -> Option<usize> {
    PRESETS.iter().position(|p| p.name == name)
}

pub fn expression_name(index: u8) -> &'static str {
    PRESETS.get(index as usize).map(|p| p.name).unwrap_or("unknown")
}

pub fn mouth_name(mouth: Mouth) -> &'static str {
    MOUTH_NAMES.get(mouth as usize).copied().unwrap_or("neutral")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fifty_presets_with_unique_names() {
        assert_eq!(PRESET_COUNT, 50);
        let mut names: Vec<&str> = PRESETS.iter().map(|p| p.name).collect();
        names.sort_unstable();
        names.dedup();
        assert_eq!(names.len(), 50);
    }

    #[test]
    fn lookup_round_trips() {
        assert_eq!(find_expression("neutral"), Some(0));
        assert_eq!(find_expression("wink_right"), Some(49));
        assert_eq!(find_expression("nope"), None);
        assert_eq!(expression_name(0), "neutral");
        assert_eq!(expression_name(99), "unknown");
    }

    #[test]
    fn flag_presets_are_the_expected_ones() {
        let love = find_expression("love").unwrap();
        assert_eq!(PRESETS[love].flags & FLAG_HEART_EYES, FLAG_HEART_EYES);
        let laughing = find_expression("laughing").unwrap();
        assert_eq!(PRESETS[laughing].flags & FLAG_CLOSED_HAPPY, FLAG_CLOSED_HAPPY);
    }
}
