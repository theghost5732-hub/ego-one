//! The 50 expression presets, copied parameter-for-parameter from the firmware's
//! `EXPRESSIONS[]` table so the ports draw the same faces the board draws.

/// `MouthStyle` from the firmware.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MouthStyle {
    Neutral,
    Smile,
    Frown,
    Open,
    Grin,
    OShape,
    SmallSmile,
    Flat,
    Wave,
}

impl MouthStyle {
    pub fn as_str(&self) -> &'static str {
        match self {
            MouthStyle::Neutral => "neutral",
            MouthStyle::Smile => "smile",
            MouthStyle::Frown => "frown",
            MouthStyle::Open => "open",
            MouthStyle::Grin => "grin",
            MouthStyle::OShape => "o_shape",
            MouthStyle::SmallSmile => "small_smile",
            MouthStyle::Flat => "flat",
            MouthStyle::Wave => "wave",
        }
    }
}

/// `ExpressionPreset` from the firmware.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct ExpressionPreset {
    pub name: &'static str,
    pub openness: u8,
    pub eye_width: u8,
    pub gaze_x: i8,
    pub gaze_y: i8,
    pub brow: i8,
    pub asymmetry: u8,
    pub mouth: MouthStyle,
    pub mouth_amount: i8,
}

macro_rules! preset {
    ($name:literal, $open:expr, $w:expr, $gx:expr, $gy:expr, $brow:expr, $asym:expr, $mouth:ident, $amt:expr) => {
        ExpressionPreset {
            name: $name,
            openness: $open,
            eye_width: $w,
            gaze_x: $gx,
            gaze_y: $gy,
            brow: $brow,
            asymmetry: $asym,
            mouth: MouthStyle::$mouth,
            mouth_amount: $amt,
        }
    };
}

/// Index 0 is the neutral preset every other preset blends against.
pub const EXPRESSIONS: [ExpressionPreset; 50] = [
    preset!("neutral", 22, 24, 0, 0, 0, 0, Neutral, 0),
    preset!("happy", 20, 27, 0, -1, 3, 0, Smile, 5),
    preset!("very_happy", 16, 29, 0, -1, 4, 0, Grin, 5),
    preset!("excited", 28, 27, 0, -2, 3, 0, Open, 4),
    preset!("delighted", 24, 26, 2, -1, 3, 2, Grin, 4),
    preset!("curious", 25, 22, 4, -1, 2, 5, SmallSmile, 2),
    preset!("very_curious", 29, 24, 5, -3, 3, 7, OShape, 3),
    preset!("thinking", 16, 22, 3, -4, -2, 0, Flat, 0),
    preset!("deep_thinking", 12, 20, -3, -4, -3, 0, Flat, -2),
    preset!("listening", 27, 26, 0, 0, 2, 0, Neutral, 0),
    preset!("attentive", 26, 25, 2, -1, 3, 0, SmallSmile, 2),
    preset!("speaking", 22, 24, 0, 0, 0, 0, Open, 3),
    preset!("whispering", 17, 21, 2, 1, -1, 0, OShape, 1),
    preset!("confused", 20, 23, -4, 0, 3, 7, Wave, -3),
    preset!("very_confused", 14, 22, 4, 1, -4, 7, OShape, 2),
    preset!("surprised", 30, 26, 0, -1, 4, 0, OShape, 5),
    preset!("shocked", 30, 29, 0, 0, 4, 0, Open, 5),
    preset!("sad", 15, 24, 0, 3, -4, 0, Frown, -4),
    preset!("very_sad", 9, 23, -1, 4, -4, 1, Frown, -5),
    preset!("worried", 17, 22, 0, 2, 3, 3, Frown, -3),
    preset!("concerned", 19, 23, -2, 1, 2, 2, Wave, -2),
    preset!("sleepy", 8, 25, 0, 3, -1, 0, Neutral, 0),
    preset!("very_sleepy", 5, 24, 0, 4, -2, 0, Flat, -1),
    preset!("waking_up", 13, 24, 0, 2, 2, 0, OShape, 2),
    preset!("focused", 13, 28, 0, 0, -4, 0, Flat, 0),
    preset!("determined", 15, 28, 0, -1, -4, 0, Flat, 2),
    preset!("playful", 21, 25, 4, -1, 3, 7, Smile, 4),
    preset!("mischievous", 14, 26, 5, 1, -2, 6, SmallSmile, 5),
    preset!("shy", 13, 21, -4, 3, 1, 3, SmallSmile, 2),
    preset!("proud", 18, 27, 0, -3, 4, 0, Grin, 4),
    preset!("love", 24, 26, 0, 0, 2, 0, Smile, 5),
    preset!("grateful", 20, 24, 0, 2, 2, 0, Smile, 4),
    preset!("relieved", 18, 24, 0, 1, 1, 0, SmallSmile, 3),
    preset!("bored", 9, 26, 3, 2, -1, 0, Flat, 0),
    preset!("unimpressed", 10, 27, -3, 1, -3, 0, Flat, -1),
    preset!("annoyed", 13, 25, 0, 0, -3, 0, Frown, -2),
    preset!("angry", 12, 27, 0, 1, -4, 0, Frown, -4),
    preset!("furious", 10, 29, 0, 1, -4, 1, Open, 5),
    preset!("suspicious", 12, 22, 5, 0, -2, 6, Flat, -1),
    preset!("skeptical", 16, 24, 4, 0, 2, 7, Wave, -1),
    preset!("embarrassed", 13, 22, -3, 3, 2, 5, SmallSmile, 3),
    preset!("nervous", 16, 22, -4, -1, 3, 5, Wave, -3),
    preset!("scared", 28, 24, 0, 2, 4, 2, OShape, 4),
    preset!("tired", 9, 24, 1, 3, -2, 0, Frown, -1),
    preset!("calm", 20, 25, 0, 0, 0, 0, SmallSmile, 2),
    preset!("serious", 17, 22, 0, 0, -2, 0, Flat, 0),
    preset!("silly", 24, 24, -4, -2, 3, 7, OShape, 3),
    preset!("laughing", 8, 27, 0, 1, 3, 0, Grin, 5),
    preset!("wink_left", 24, 26, 0, 0, 2, 0, Smile, 3),
    preset!("wink_right", 24, 26, 0, 0, 2, 0, Smile, 3),
];

pub const EXPRESSION_COUNT: usize = EXPRESSIONS.len();
pub const NEUTRAL_INDEX: usize = 0;

/// `findExpression()`: -1 when the name is unknown.
pub fn find(name: &str) -> Option<usize> {
    EXPRESSIONS.iter().position(|p| p.name == name)
}

pub fn by_index(index: usize) -> Option<&'static ExpressionPreset> {
    EXPRESSIONS.get(index)
}

pub fn is_wink(name: &str) -> bool {
    name == "wink_left" || name == "wink_right"
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn there_are_fifty_distinct_presets() {
        assert_eq!(EXPRESSION_COUNT, 50);
        let mut names: Vec<&str> = EXPRESSIONS.iter().map(|p| p.name).collect();
        names.sort_unstable();
        names.dedup();
        assert_eq!(names.len(), 50, "expression names must be unique");
    }

    #[test]
    fn lookup_works_both_ways() {
        assert_eq!(find("neutral"), Some(0));
        assert_eq!(find("love"), Some(30));
        assert_eq!(find("nope"), None);
        assert_eq!(by_index(0).unwrap().name, "neutral");
        assert!(by_index(50).is_none());
    }

    #[test]
    fn parameters_stay_inside_the_firmware_ranges() {
        for p in &EXPRESSIONS {
            assert!((5..=30).contains(&p.openness), "{} openness", p.name);
            assert!((17..=29).contains(&p.eye_width), "{} eye_width", p.name);
            assert!((-5..=5).contains(&p.gaze_x), "{} gaze_x", p.name);
            assert!((-4..=4).contains(&p.gaze_y), "{} gaze_y", p.name);
            assert!((-4..=4).contains(&p.brow), "{} brow", p.name);
            assert!(p.asymmetry <= 7, "{} asymmetry", p.name);
            assert!((-5..=5).contains(&p.mouth_amount), "{} mouth_amount", p.name);
        }
    }

    #[test]
    fn winks_are_the_only_transient_gestures() {
        assert!(is_wink("wink_left") && is_wink("wink_right"));
        assert!(!is_wink("happy"));
    }
}
