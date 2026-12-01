//! Compresses a headless WASM for the Rust crate, against its ROM.
//!
//!     sm64-zstd-payload <wasm> <rom> <dict id> <out.wasm.zst>
//!
//! The payload is a zstd frame whose dictionary is a zstd dictionary header
//! (its id, entropy tables and repeat offsets: about 150 bytes) followed by
//! the whole ROM as the dictionary's content. Most of the WASM is the ROM's
//! assets, so the frame is mostly references into the ROM: it is small, and
//! decoding it needs the ROM. Only the header is shipped; the crate appends
//! the user's ROM to it (`rust/src/sm64/payload.rs`).
//!
//! The file is the header's length (u32, little endian), the header, then
//! the frame.
//!
//! The result is checked by decoding it with ruzstd, the decoder the crate
//! uses.

use anyhow::{Context, Result, bail, ensure};
use std::io::Read;
use zstd::zstd_safe::CParameter;

/// zstd's level: the payload is made once, so the slowest is fine.
const LEVEL: i32 = 19;
/// 2^25 = 32 MB: more than the WASM, so the whole ROM stays reachable.
const WINDOW_LOG: u32 = 25;
/// The WASM is split into samples of this size for the entropy statistics.
const SAMPLE: usize = 64 * 1024;

fn main() -> Result<()> {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 5 {
        bail!("usage: {} <wasm> <rom> <dict id> <out.wasm.zst>", args[0]);
    }
    let wasm = std::fs::read(&args[1]).with_context(|| args[1].clone())?;
    let rom = std::fs::read(&args[2]).with_context(|| args[2].clone())?;
    let dict_id: u32 = args[3].parse().context("dict id")?;

    // The dictionary: a header made for this WASM, then the ROM.
    let sizes: Vec<usize> = wasm.chunks(SAMPLE).map(|c| c.len()).collect();
    let mut dict = vec![0u8; rom.len() + 64 * 1024];
    let params = zstd_sys::ZDICT_params_t {
        compressionLevel: LEVEL,
        notificationLevel: 0,
        dictID: dict_id,
    };
    // SAFETY: every buffer is valid for the lengths given.
    let n = unsafe {
        zstd_sys::ZDICT_finalizeDictionary(
            dict.as_mut_ptr().cast(),
            dict.len(),
            rom.as_ptr().cast(),
            rom.len(),
            wasm.as_ptr().cast(),
            sizes.as_ptr(),
            sizes.len() as u32,
            params,
        )
    };
    // SAFETY: plain function of the return code.
    ensure!(unsafe { zstd_sys::ZDICT_isError(n) } == 0, "ZDICT_finalizeDictionary failed");
    dict.truncate(n);
    ensure!(dict.ends_with(&rom), "the dictionary's content is not the whole ROM");
    let header = &dict[..dict.len() - rom.len()];

    let mut c = zstd::bulk::Compressor::with_dictionary(LEVEL, &dict)?;
    c.set_parameter(CParameter::WindowLog(WINDOW_LOG))?;
    c.set_parameter(CParameter::EnableLongDistanceMatching(true))?;
    c.set_parameter(CParameter::ChecksumFlag(true))?;
    c.set_parameter(CParameter::ContentSizeFlag(true))?;
    c.set_parameter(CParameter::DictIdFlag(true))?;
    let zst = c.compress(&wasm)?;

    // What the crate does.
    let mut decoder = ruzstd::decoding::FrameDecoder::new();
    decoder.add_dict(ruzstd::decoding::Dictionary::decode_dict(&dict)?)?;
    let mut out = Vec::new();
    ruzstd::decoding::StreamingDecoder::new_with_decoder(&zst[..], decoder)?
        .read_to_end(&mut out)?;
    ensure!(out == wasm, "decoding the payload does not give the WASM back");

    let mut file = (header.len() as u32).to_le_bytes().to_vec();
    file.extend_from_slice(header);
    file.extend_from_slice(&zst);
    std::fs::write(&args[4], &file)?;
    println!(
        "{} -> {} bytes ({}; dictionary header {} bytes)",
        wasm.len(),
        file.len(),
        args[4],
        header.len()
    );
    Ok(())
}
