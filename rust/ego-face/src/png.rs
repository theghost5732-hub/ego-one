//! A dependency-free PNG writer for 8-bit grayscale images.
//!
//! `ego-face` has no crates.io dependencies on purpose: the face engine should
//! build anywhere Rust builds, offline included. PNG allows uncompressed deflate
//! blocks, so a valid image needs only CRC-32, Adler-32 and the chunk layout.

pub fn crc32(bytes: &[u8]) -> u32 {
    let mut crc = 0xFFFF_FFFFu32;
    for &b in bytes {
        crc ^= b as u32;
        for _ in 0..8 {
            let mask = (crc & 1).wrapping_neg();
            crc = (crc >> 1) ^ (0xEDB8_8320 & mask);
        }
    }
    !crc
}

pub fn adler32(bytes: &[u8]) -> u32 {
    let (mut a, mut b) = (1u32, 0u32);
    for &byte in bytes {
        a = (a + byte as u32) % 65521;
        b = (b + a) % 65521;
    }
    (b << 16) | a
}

fn chunk(out: &mut Vec<u8>, kind: &[u8; 4], data: &[u8]) {
    out.extend_from_slice(&(data.len() as u32).to_be_bytes());
    let mut body = Vec::with_capacity(4 + data.len());
    body.extend_from_slice(kind);
    body.extend_from_slice(data);
    out.extend_from_slice(&body);
    out.extend_from_slice(&crc32(&body).to_be_bytes());
}

/// Wrap raw bytes in a zlib stream of uncompressed deflate blocks.
fn zlib_stored(raw: &[u8]) -> Vec<u8> {
    let mut out = vec![0x78, 0x01];
    let mut offset = 0usize;
    while offset < raw.len() {
        let take = (raw.len() - offset).min(65535);
        let last = offset + take >= raw.len();
        out.push(if last { 1 } else { 0 });
        let len = take as u16;
        out.extend_from_slice(&len.to_le_bytes());
        out.extend_from_slice(&(!len).to_le_bytes());
        out.extend_from_slice(&raw[offset..offset + take]);
        offset += take;
    }
    if raw.is_empty() {
        out.extend_from_slice(&[1, 0, 0, 0xFF, 0xFF]);
    }
    out.extend_from_slice(&adler32(raw).to_be_bytes());
    out
}

/// Encode 8-bit grayscale pixels (row-major, no padding) as a PNG.
pub fn encode_gray(width: usize, height: usize, pixels: &[u8]) -> Vec<u8> {
    assert_eq!(pixels.len(), width * height, "pixel buffer size mismatch");
    let mut out = vec![0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];

    let mut ihdr = Vec::with_capacity(13);
    ihdr.extend_from_slice(&(width as u32).to_be_bytes());
    ihdr.extend_from_slice(&(height as u32).to_be_bytes());
    ihdr.push(8); // bit depth
    ihdr.push(0); // colour type: grayscale
    ihdr.push(0); // compression
    ihdr.push(0); // filter
    ihdr.push(0); // interlace
    chunk(&mut out, b"IHDR", &ihdr);

    let mut raw = Vec::with_capacity(height * (width + 1));
    for row in 0..height {
        raw.push(0); // filter type 0 (None)
        raw.extend_from_slice(&pixels[row * width..(row + 1) * width]);
    }
    chunk(&mut out, b"IDAT", &zlib_stored(&raw));
    chunk(&mut out, b"IEND", &[]);
    out
}

pub fn write_gray(
    path: &std::path::Path,
    width: usize,
    height: usize,
    pixels: &[u8],
) -> std::io::Result<usize> {
    let bytes = encode_gray(width, height, pixels);
    if let Some(dir) = path.parent() {
        if !dir.as_os_str().is_empty() {
            std::fs::create_dir_all(dir)?;
        }
    }
    std::fs::write(path, &bytes)?;
    Ok(bytes.len())
}

/// Read back a PNG this module wrote: checks the signature, every chunk CRC, and
/// inflates the stored-block deflate stream. Used by tests and by `ego-face --verify`.
pub fn decode_gray(bytes: &[u8]) -> Result<(usize, usize, Vec<u8>), String> {
    const SIG: [u8; 8] = [0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A];
    if bytes.len() < 8 || bytes[0..8] != SIG {
        return Err("bad PNG signature".into());
    }
    let mut pos = 8;
    let (mut width, mut height) = (0usize, 0usize);
    let mut idat: Vec<u8> = Vec::new();
    while pos + 8 <= bytes.len() {
        let len = u32::from_be_bytes(bytes[pos..pos + 4].try_into().unwrap()) as usize;
        let kind: [u8; 4] = bytes[pos + 4..pos + 8].try_into().unwrap();
        let data_start = pos + 8;
        let data_end = data_start + len;
        if data_end + 4 > bytes.len() {
            return Err("truncated chunk".into());
        }
        let data = &bytes[data_start..data_end];
        let stored_crc =
            u32::from_be_bytes(bytes[data_end..data_end + 4].try_into().unwrap());
        let mut body = Vec::with_capacity(4 + len);
        body.extend_from_slice(&kind);
        body.extend_from_slice(data);
        if crc32(&body) != stored_crc {
            return Err(format!("CRC mismatch in {:?}", String::from_utf8_lossy(&kind)));
        }
        match &kind {
            b"IHDR" => {
                width = u32::from_be_bytes(data[0..4].try_into().unwrap()) as usize;
                height = u32::from_be_bytes(data[4..8].try_into().unwrap()) as usize;
                if data[8] != 8 || data[9] != 0 {
                    return Err("only 8-bit grayscale is supported".into());
                }
            }
            b"IDAT" => idat.extend_from_slice(data),
            b"IEND" => break,
            _ => {}
        }
        pos = data_end + 4;
    }
    if idat.len() < 6 {
        return Err("missing IDAT".into());
    }
    // zlib header
    let mut p = 2usize;
    let mut raw: Vec<u8> = Vec::new();
    loop {
        if p + 5 > idat.len() {
            return Err("truncated deflate stream".into());
        }
        let header = idat[p];
        let last = header & 1 == 1;
        let btype = (header >> 1) & 0b11;
        if btype != 0 {
            return Err("only stored deflate blocks are supported".into());
        }
        let len = u16::from_le_bytes([idat[p + 1], idat[p + 2]]) as usize;
        let nlen = u16::from_le_bytes([idat[p + 3], idat[p + 4]]);
        if nlen != !(len as u16) {
            return Err("bad stored-block length".into());
        }
        p += 5;
        if p + len > idat.len() {
            return Err("truncated stored block".into());
        }
        raw.extend_from_slice(&idat[p..p + len]);
        p += len;
        if last {
            break;
        }
    }
    let adler = u32::from_be_bytes(
        idat[p..p + 4]
            .try_into()
            .map_err(|_| "missing adler32".to_string())?,
    );
    if adler != adler32(&raw) {
        return Err("adler32 mismatch".into());
    }
    if raw.len() != height * (width + 1) {
        return Err(format!(
            "raw size {} does not match {}x{}",
            raw.len(),
            width,
            height
        ));
    }
    let mut pixels = Vec::with_capacity(width * height);
    for row in 0..height {
        let start = row * (width + 1);
        if raw[start] != 0 {
            return Err("unexpected row filter".into());
        }
        pixels.extend_from_slice(&raw[start + 1..start + 1 + width]);
    }
    Ok((width, height, pixels))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn known_crc32_values() {
        assert_eq!(crc32(b""), 0);
        assert_eq!(crc32(b"123456789"), 0xCBF4_3926);
    }

    #[test]
    fn known_adler32_value() {
        assert_eq!(adler32(b""), 1);
        assert_eq!(adler32(b"Wikipedia"), 0x11E6_0398);
    }

    #[test]
    fn png_round_trips_through_its_own_decoder() {
        let (w, h) = (7usize, 5usize);
        let pixels: Vec<u8> = (0..w * h).map(|i| if i % 3 == 0 { 255 } else { 0 }).collect();
        let bytes = encode_gray(w, h, &pixels);
        assert_eq!(&bytes[0..8], &[0x89, b'P', b'N', b'G', 0x0D, 0x0A, 0x1A, 0x0A]);
        let (dw, dh, got) = decode_gray(&bytes).unwrap();
        assert_eq!((dw, dh), (w, h));
        assert_eq!(got, pixels);
    }

    #[test]
    fn large_images_span_several_stored_blocks() {
        let (w, h) = (128usize, 600usize); // raw is bigger than one 64 KB block
        let pixels = vec![0u8; w * h];
        let bytes = encode_gray(w, h, &pixels);
        assert!(bytes.len() > 70_000);
        let (dw, dh, got) = decode_gray(&bytes).unwrap();
        assert_eq!((dw, dh), (w, h));
        assert_eq!(got.len(), w * h);
    }

    #[test]
    fn a_corrupted_chunk_is_caught() {
        let mut bytes = encode_gray(4, 4, &[0u8; 16]);
        let idx = bytes.len() / 2;
        bytes[idx] ^= 0xFF;
        assert!(decode_gray(&bytes).is_err());
    }
}
