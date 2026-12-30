//! `ego-faces` CLI: hash the 50 presets and an animation script so the port can
//! be compared byte for byte with the C++ engine, and render PNGs to look at.

use std::io::BufRead;
use std::process::ExitCode;

use ego_faces::engine::Engine;
use ego_faces::presets::{find_expression, PRESETS};
use ego_faces::png;
use ego_faces::raster::FRAME_BYTES;

fn fnv1a(data: &[u8]) -> u32 {
    let mut h: u32 = 2166136261;
    for b in data {
        h ^= *b as u32;
        h = h.wrapping_mul(16777619);
    }
    h
}

fn settled_frame(index: u8) -> (u32, Engine) {
    let mut engine = Engine::new(0, 1);
    engine.set_expression(index);
    engine.set_intensity(100);
    let mut t = 0u32;
    for _ in 0..180 {
        t += 33;
        engine.update(t);
    }
    let mut frame = [0u8; FRAME_BYTES];
    engine.render(t, &mut frame);
    (fnv1a(&frame), engine)
}

fn cmd_hash() -> Result<(), String> {
    for i in 0..PRESETS.len() as u8 {
        let (hash, engine) = settled_frame(i);
        let s = engine.snapshot();
        println!(
            "{:02} {:<15} {:08x} lid={:.4} gx={:.4} gy={:.4} brow={:.4} curve={:.4} open={:.4} width={:.4}",
            i, PRESETS[i as usize].name, hash, s.lid_open, s.gaze_x, s.gaze_y, s.brow_raise,
            s.mouth_curve, s.mouth_open, s.mouth_width
        );
    }
    Ok(())
}

fn cmd_anim() -> Result<(), String> {
    let mut engine = Engine::new(0, 7);
    engine.set_mood(ego_faces::Mood::Idle);
    let mut t = 0u32;
    let mut frame = [0u8; FRAME_BYTES];
    for i in 0..240 {
        t += 33;
        match i {
            20 => engine.blink_now(false),
            40 => engine.blink_now(true),
            60 => engine.set_gaze(3, -2),
            80 => engine.set_mood(ego_faces::Mood::Speaking),
            90 => engine.set_speech_level(80),
            120 => engine.set_mood(ego_faces::Mood::Thinking),
            160 => engine.wink(true),
            200 => engine.set_mood(ego_faces::Mood::Idle),
            _ => {}
        }
        engine.update(t);
        engine.render(t, &mut frame);
        println!("f{:03} {:08x}", i, fnv1a(&frame));
    }
    Ok(())
}

fn cmd_compare(path: &str) -> Result<(), String> {
    let file = std::fs::File::open(path).map_err(|e| format!("{path}: {e}"))?;
    let ours: Vec<String> = (0..PRESETS.len() as u8)
        .map(|i| format!("{:08x}", settled_frame(i).0))
        .collect();
    let (mut matched, mut differed) = (0usize, 0usize);
    let mut first_diff: Option<String> = None;
    let mut idx = 0usize;
    for line in std::io::BufReader::new(file).lines() {
        let line = line.map_err(|e| e.to_string())?;
        let fields: Vec<&str> = line.split_whitespace().collect();
        if fields.len() < 3 {
            continue;
        }
        let cpp = fields[2];
        let mine = ours.get(idx).map(|s| s.as_str()).unwrap_or("");
        if cpp == mine {
            matched += 1;
        } else {
            differed += 1;
            if first_diff.is_none() {
                first_diff = Some(format!("line {} ({}): cpp={} rust={}", idx + 1, fields[1], cpp, mine));
            }
        }
        idx += 1;
    }
    println!("presets compared: {idx}  matched: {matched}  differed: {differed}");
    if let Some(d) = first_diff {
        println!("first difference: {d}");
    }
    Ok(())
}

fn cmd_render(args: &[String]) -> Result<(), String> {
    let name = args.first().ok_or("render needs an expression name")?;
    let index = find_expression(name).ok_or_else(|| format!("unknown expression: {name}"))?;
    let (hash, _) = settled_frame(index as u8);
    let mut engine = Engine::new(0, 1);
    engine.set_expression(index as u8);
    let mut t = 0u32;
    for _ in 0..180 {
        t += 33;
        engine.update(t);
    }
    let mut frame = [0u8; FRAME_BYTES];
    engine.render(t, &mut frame);
    println!("{}", png::frame_to_ascii(&frame));
    println!("{name}: hash {hash:08x}");
    if let Some(pos) = args.iter().position(|a| a == "--png") {
        let path = args.get(pos + 1).ok_or("--png needs a path")?;
        let scale: usize = args
            .iter()
            .position(|a| a == "--scale")
            .and_then(|i| args.get(i + 1))
            .and_then(|v| v.parse().ok())
            .unwrap_or(2);
        let (w, h, gray) = png::frame_to_gray(&frame, scale);
        png::write_gray(std::path::Path::new(path), w, h, &gray)
            .map_err(|e| format!("writing {path}: {e}"))?;
        println!("wrote {path} ({w}x{h})");
    }
    Ok(())
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let result = match args.first().map(|s| s.as_str()) {
        Some("hash") => cmd_hash(),
        Some("anim") => cmd_anim(),
        Some("compare") => match args.get(1) {
            Some(path) => cmd_compare(path),
            None => Err("compare needs the C++ harness output file".into()),
        },
        Some("render") => cmd_render(&args[1..]),
        _ => {
            println!("ego-faces — EGO One face engine v1.0.0 (Rust port)\n\n  hash | anim | compare <file> | render <name> [--png PATH] [--scale N]");
            Ok(())
        }
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(msg) => {
            eprintln!("ego-faces: {msg}");
            ExitCode::FAILURE
        }
    }
}
