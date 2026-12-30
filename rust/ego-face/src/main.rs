//! `ego-face` CLI: render the EGO One face on a computer.
//!
//! ```text
//! ego-face list
//! ego-face render love --ascii
//! ego-face render silly --png /tmp/silly.png --scale 3
//! ego-face sheet --out /tmp/all-faces.png --all --scale 2
//! ego-face anim --state idle --seconds 3 --fps 30 --outdir /tmp/idle
//! ego-face demo --outdir /tmp/ego-demo
//! ego-face bench --frames 2000
//! ```

use std::path::PathBuf;
use std::process::ExitCode;

use ego_face::expr::{find, EXPRESSIONS, EXPRESSION_COUNT};
use ego_face::face::{Face, WINK_DURATION_MS};
use ego_face::fb::{Canvas, Framebuffer, HEIGHT, WIDTH};
use ego_face::png;
use ego_proto::EgoState;

fn usage() -> &'static str {
    "ego-face — EGO One face engine (Rust)\n\
     \n\
     USAGE:\n\
     \x20 ego-face list\n\
     \x20 ego-face render <expression> [--ascii] [--png PATH] [--scale N] [--intensity 0-100]\n\
     \x20 ego-face sheet [--out PATH] [--scale N] [--cols N] [--exprs a,b,c] [--all]\n\
     \x20 ego-face anim [--state IDLE|LISTENING|THINKING|SPEAKING|FOCUS|MUSIC|OFFLINE|ERROR]\n\
     \x20                [--seconds N] [--fps N] [--outdir DIR] [--every N]\n\
     \x20 ego-face demo [--outdir DIR] [--scale N]\n\
     \x20 ego-face bench [--frames N]\n\
     \n\
     The framebuffer is 128x64 1-bit, the same layout the SSD1306 gets over I2C."
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.is_empty() {
        println!("{}", usage());
        return ExitCode::SUCCESS;
    }
    let result = match args[0].as_str() {
        "list" => cmd_list(),
        "render" => cmd_render(&args[1..]),
        "sheet" => cmd_sheet(&args[1..]),
        "anim" => cmd_anim(&args[1..]),
        "demo" => cmd_demo(&args[1..]),
        "bench" => cmd_bench(&args[1..]),
        "-h" | "--help" | "help" => {
            println!("{}", usage());
            Ok(())
        }
        other => Err(format!("unknown subcommand: {other}\n\n{}", usage())),
    };
    match result {
        Ok(()) => ExitCode::SUCCESS,
        Err(msg) => {
            eprintln!("ego-face: {msg}");
            ExitCode::FAILURE
        }
    }
}

fn flag(args: &[String], name: &str) -> Option<String> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).cloned()
}

fn has(args: &[String], name: &str) -> bool {
    args.iter().any(|a| a == name)
}

fn cmd_list() -> Result<(), String> {
    println!("{:>3}  {:<15} {:>3} {:>3} {:>3} {:>3} {:>3} {:>2}  {:<12} {:>3}",
        "#", "name", "open", "wid", "gx", "gy", "brw", "as", "mouth", "amt");
    for (i, p) in EXPRESSIONS.iter().enumerate() {
        println!("{:>3}  {:<15} {:>3} {:>3} {:>3} {:>3} {:>3} {:>2}  {:<12} {:>3}",
            i, p.name, p.openness, p.eye_width, p.gaze_x, p.gaze_y, p.brow,
            p.asymmetry, p.mouth.as_str(), p.mouth_amount);
    }
    println!("\n{EXPRESSION_COUNT} presets");
    Ok(())
}

fn cmd_render(args: &[String]) -> Result<(), String> {
    let name = args.first().ok_or("render needs an expression name")?;
    let intensity: u8 = flag(args, "--intensity")
        .map(|v| v.parse().map_err(|_| "--intensity wants 0-100".to_string()))
        .transpose()?
        .unwrap_or(100);
    let scale: usize = flag(args, "--scale")
        .map(|v| v.parse().map_err(|_| "--scale wants a number".to_string()))
        .transpose()?
        .unwrap_or(1);

    let idx = find(name).ok_or_else(|| format!("unknown expression: {name}"))?;
    let mut face = Face::new();
    face.intensity = intensity.min(100);
    face.set_expression(idx).map_err(|e| e.to_string())?;
    face.current = face.target;
    let mut fb = Framebuffer::new();
    face.render(&mut fb);

    if has(args, "--ascii") || !has(args, "--png") {
        print!("{}", fb.to_ascii());
    }
    println!("{name}: {} lit pixels", fb.lit());
    if let Some(path) = flag(args, "--png") {
        let (w, h, gray) = fb.to_gray(scale);
        let bytes = png::write_gray(std::path::Path::new(&path), w, h, &gray)
            .map_err(|e| format!("writing {path}: {e}"))?;
        println!("wrote {path} ({w}x{h}, {bytes} bytes)");
    }
    Ok(())
}

/// A larger canvas the contact sheet draws into, in device pixels before scaling.
struct Sheet {
    w: usize,
    h: usize,
    pixels: Vec<bool>,
}

impl Canvas for Sheet {
    fn put(&mut self, x: i16, y: i16, on: bool) {
        if x < 0 || y < 0 || x as usize >= self.w || y as usize >= self.h {
            return;
        }
        self.pixels[y as usize * self.w + x as usize] = on;
    }
}

impl Sheet {
    fn new(w: usize, h: usize) -> Self {
        Sheet { w, h, pixels: vec![false; w * h] }
    }

    fn blit(&mut self, fb: &Framebuffer, dx: i16, dy: i16) {
        for y in 0..HEIGHT {
            for x in 0..WIDTH {
                if fb.pixel(x as i16, y as i16) {
                    self.put(dx + x as i16, dy + y as i16, true);
                }
            }
        }
    }

    fn to_gray(&self, scale: usize) -> (usize, usize, Vec<u8>) {
        let (w, h) = (self.w * scale, self.h * scale);
        let mut data = vec![0u8; w * h];
        for y in 0..self.h {
            for x in 0..self.w {
                if self.pixels[y * self.w + x] {
                    for sy in 0..scale {
                        for sx in 0..scale {
                            data[(y * scale + sy) * w + x * scale + sx] = 255;
                        }
                    }
                }
            }
        }
        (w, h, data)
    }
}

const CELL_W: usize = 132;
const CELL_H: usize = 78;

fn compose_sheet(names: &[&str], cols: usize, intensity: u8) -> Result<Sheet, String> {
    let cols = cols.max(1);
    let rows = names.len().div_ceil(cols);
    let mut sheet = Sheet::new(cols * CELL_W + 4, rows * CELL_H + 4);
    for (i, name) in names.iter().enumerate() {
        let idx = find(name).ok_or_else(|| format!("unknown expression: {name}"))?;
        let mut face = Face::new();
        face.intensity = intensity.min(100);
        face.set_expression(idx).map_err(|e| e.to_string())?;
        face.current = face.target;
        let mut fb = Framebuffer::new();
        face.render(&mut fb);

        let col = i % cols;
        let row = i / cols;
        let dx = (col * CELL_W + 2) as i16;
        let dy = (row * CELL_H + 2) as i16;
        // Frame border so each cell reads as one screen.
        for x in -1..=WIDTH as i16 {
            sheet.put(dx + x, dy - 1, true);
            sheet.put(dx + x, dy + HEIGHT as i16, true);
        }
        for y in -1..=HEIGHT as i16 {
            sheet.put(dx - 1, dy + y, true);
            sheet.put(dx + WIDTH as i16, dy + y, true);
        }
        sheet.blit(&fb, dx, dy);
        ego_face::font::draw_text(
            &mut sheet,
            dx + 2,
            dy + HEIGHT as i16 + 2,
            name,
            1,
        );
    }
    Ok(sheet)
}

fn cmd_sheet(args: &[String]) -> Result<(), String> {
    let out = flag(args, "--out").unwrap_or_else(|| "faces.png".to_string());
    let scale: usize = flag(args, "--scale")
        .map(|v| v.parse().map_err(|_| "--scale wants a number".to_string()))
        .transpose()?
        .unwrap_or(2);
    let cols: usize = flag(args, "--cols")
        .map(|v| v.parse().map_err(|_| "--cols wants a number".to_string()))
        .transpose()?
        .unwrap_or(5);
    let intensity: u8 = flag(args, "--intensity")
        .map(|v| v.parse().map_err(|_| "--intensity wants 0-100".to_string()))
        .transpose()?
        .unwrap_or(100);

    let owned: Vec<String> = match flag(args, "--exprs") {
        Some(list) => list.split(',').map(|s| s.trim().to_string()).collect(),
        None => EXPRESSIONS.iter().map(|p| p.name.to_string()).collect(),
    };
    let names: Vec<&str> = owned.iter().map(|s| s.as_str()).collect();
    let sheet = compose_sheet(&names, cols, intensity)?;
    let (w, h, gray) = sheet.to_gray(scale);
    let bytes = png::write_gray(std::path::Path::new(&out), w, h, &gray)
        .map_err(|e| format!("writing {out}: {e}"))?;
    println!(
        "wrote {out} ({w}x{h}, {bytes} bytes) with {} faces, {} columns, intensity {intensity}",
        names.len(),
        cols
    );
    Ok(())
}

fn parse_state(name: &str) -> Result<EgoState, String> {
    EgoState::parse(&name.to_ascii_uppercase()).ok_or_else(|| format!("unknown state: {name}"))
}

fn cmd_anim(args: &[String]) -> Result<(), String> {
    let state = parse_state(&flag(args, "--state").unwrap_or_else(|| "IDLE".into()))?;
    let seconds: f32 = flag(args, "--seconds")
        .map(|v| v.parse().map_err(|_| "--seconds wants a number".to_string()))
        .transpose()?
        .unwrap_or(3.0);
    let fps: u32 = flag(args, "--fps")
        .map(|v| v.parse().map_err(|_| "--fps wants a number".to_string()))
        .transpose()?
        .unwrap_or(30);
    let every: u32 = flag(args, "--every")
        .map(|v| v.parse().map_err(|_| "--every wants a number".to_string()))
        .transpose()?
        .unwrap_or(1);
    let outdir = PathBuf::from(flag(args, "--outdir").unwrap_or_else(|| "frames".into()));

    let mut face = Face::with_seed(1);
    face.apply_state(state);
    let total = (seconds * fps as f32).round() as u32;
    let step = 1000 / fps.max(1);
    let mut written = 0;
    let mut lit_total = 0usize;
    for i in 0..total {
        let mut fb = Framebuffer::new();
        face.render_at(&mut fb, i * step);
        lit_total += fb.lit();
        if i % every == 0 {
            let (w, h, gray) = fb.to_gray(1);
            let path = outdir.join(format!("frame_{i:04}.png"));
            png::write_gray(&path, w, h, &gray).map_err(|e| format!("writing {path:?}: {e}"))?;
            written += 1;
        }
    }
    println!(
        "state {}: {total} frames at {fps} fps ({seconds}s), {written} PNGs in {}, mean {} lit pixels",
        state.as_wire(),
        outdir.display(),
        lit_total / total.max(1) as usize
    );
    Ok(())
}

fn cmd_demo(args: &[String]) -> Result<(), String> {
    let outdir = PathBuf::from(flag(args, "--outdir").unwrap_or_else(|| "demo".into()));
    let scale: usize = flag(args, "--scale")
        .map(|v| v.parse().map_err(|_| "--scale wants a number".to_string()))
        .transpose()?
        .unwrap_or(1);

    // One PNG per state plus a wink, the way a host would drive the robot.
    let script: Vec<(&str, EgoState)> = vec![
        ("booting", EgoState::Booting),
        ("idle", EgoState::Idle),
        ("listening", EgoState::Listening),
        ("thinking", EgoState::Thinking),
        ("speaking", EgoState::Speaking),
        ("focus", EgoState::Focus),
        ("music", EgoState::Music),
        ("offline", EgoState::Offline),
        ("error", EgoState::Error),
    ];
    let mut face = Face::with_seed(5);
    let mut t = 0u32;
    let mut rows: Vec<(String, Vec<u8>)> = Vec::new();
    for (label, state) in &script {
        face.apply_state(*state);
        // Let the transition settle, then capture a representative frame.
        for _ in 0..8 {
            t += 33;
            let mut fb = Framebuffer::new();
            face.render_at(&mut fb, t);
        }
        let mut fb = Framebuffer::new();
        face.render(&mut fb);
        let (w, h, gray) = fb.to_gray(scale);
        let path = outdir.join(format!("{label}.png"));
        png::write_gray(&path, w, h, &gray).map_err(|e| format!("writing {path:?}: {e}"))?;
        rows.push(((*state).expression().to_string(), fb.pages().to_vec()));
    }
    // Wink gesture.
    face.apply_state(EgoState::Idle);
    t += 33;
    face.set_expression_by_name("wink_left").map_err(|e| e.to_string())?;
    for _ in 0..8 {
        t += 33;
        let mut fb = Framebuffer::new();
        face.render_at(&mut fb, t);
    }
    let mut fb = Framebuffer::new();
    face.render(&mut fb);
    let (w, h, gray) = fb.to_gray(scale);
    let path = outdir.join("wink_left.png");
    png::write_gray(&path, w, h, &gray).map_err(|e| format!("writing {path:?}: {e}"))?;
    rows.push(("wink_left".to_string(), fb.pages().to_vec()));

    let labels: Vec<&str> = rows.iter().map(|(l, _)| l.as_str()).collect();
    let sheet = compose_sheet(&labels, 5, 100)?;
    let (w, h, gray) = sheet.to_gray(scale);
    let path = outdir.join("states.png");
    png::write_gray(&path, w, h, &gray).map_err(|e| format!("writing {path:?}: {e}"))?;
    println!(
        "wrote {} state PNGs + states.png to {} (wink window {} ms)",
        rows.len(),
        outdir.display(),
        WINK_DURATION_MS
    );
    Ok(())
}

fn cmd_bench(args: &[String]) -> Result<(), String> {
    let frames: u32 = flag(args, "--frames")
        .map(|v| v.parse().map_err(|_| "--frames wants a number".to_string()))
        .transpose()?
        .unwrap_or(2000);
    let mut face = Face::with_seed(11);
    face.apply_state(EgoState::Idle);
    let mut fb = Framebuffer::new();
    let start = std::time::Instant::now();
    for i in 0..frames {
        face.render_at(&mut fb, i * 33);
    }
    let elapsed = start.elapsed();
    let per = elapsed.as_secs_f64() / frames as f64;
    println!(
        "{frames} frames in {:.1} ms: {:.1} us/frame ({:.0} fps headroom on this host)",
        elapsed.as_secs_f64() * 1000.0,
        per * 1e6,
        1.0 / per
    );
    println!("last frame lit {} pixels", fb.lit());
    Ok(())
}
