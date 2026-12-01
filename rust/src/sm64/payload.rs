//! The headless WASM of each version, as the crate ships it: compressed
//! against that version's ROM, so that decoding it needs the ROM and the
//! crate holds none of the game's assets.
//!
//! Each `pkg/sm64_headless.<version>.wasm.zst` (made by
//! `maketools/zstd_payload.py`) is the length of a zstd dictionary header
//! (u32, little endian), the header (its id, entropy tables and repeat
//! offsets), then a zstd frame compressed with that header followed by the
//! whole ROM as its dictionary. Most of the WASM is the ROM's assets, so the
//! frame is mostly references into the ROM: about 2.8 MB per version, where
//! the WASM is 12 MB.
//!
//! Decoded with ruzstd, which is pure Rust, so this works on every target the
//! crate builds for (wasm32 included).

use std::io::Read;

use anyhow::{Context, Error, Result};
use ruzstd::decoding::{Dictionary, FrameDecoder, StreamingDecoder};

use super::version::RomVersion;

/// The US payload, decoded with a US `.z64` ROM.
const US: &[u8] = include_bytes!("../../pkg/sm64_headless.us.wasm.zst");

/// The Japanese 1.0 payload, decoded with a JP `.z64` ROM.
const JP: &[u8] = include_bytes!("../../pkg/sm64_headless.jp.wasm.zst");

/// The payload of `version`'s headless build.
fn payload(version: RomVersion) -> &'static [u8] {
    match version {
        RomVersion::Us => US,
        RomVersion::Jp => JP,
    }
}

/// `version`'s headless WASM, decoded from its payload with `rom` (which
/// must be that version's ROM: another file gives an error or wrong bytes).
pub(crate) fn decode(version: RomVersion, rom: &[u8]) -> Result<Vec<u8>> {
    let file = payload(version);
    let header_len = u32::from_le_bytes(file[..4].try_into()?) as usize;
    let (header, frame) = file[4..].split_at(header_len);
    let mut dictionary = Vec::with_capacity(header.len() + rom.len());
    dictionary.extend_from_slice(header);
    dictionary.extend_from_slice(rom);
    let mut decoder = FrameDecoder::new();
    decoder
        .add_dict(Dictionary::decode_dict(&dictionary).map_err(|e| Error::msg(e.to_string()))?)
        .map_err(|e| Error::msg(e.to_string()))?;
    let mut wasm = Vec::new();
    let mut stream = StreamingDecoder::new_with_decoder(frame, decoder)
        .map_err(|e| Error::msg(e.to_string()))?;
    stream
        .read_to_end(&mut wasm)
        .context("decoding the game's WASM")?;
    // The frame's checksum: decoding with another ROM gives other bytes.
    let decoder = stream.into_frame_decoder();
    let (stored, computed) = (
        decoder.get_checksum_from_data(),
        decoder.get_calculated_checksum(),
    );
    if stored.is_none() || stored != computed {
        return Err(Error::msg(format!(
            "the game's WASM did not decode correctly: is this the {version} ROM?"
        )));
    }
    Ok(wasm)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// `version`'s ROM at the repository root, if the checkout has it.
    fn rom(version: RomVersion) -> Option<Vec<u8>> {
        let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join(format!("../baserom.{}.z64", version.as_str()));
        std::fs::read(path).ok()
    }

    /// Each bundled payload must decode to a real WebAssembly module,
    /// otherwise every downstream test failure is a red herring.
    #[test]
    fn bundled_payloads_decode_to_wasm_modules() {
        for version in RomVersion::ALL {
            let Some(rom) = rom(version) else {
                eprintln!("skipping {version}: no baserom.{version}.z64");
                continue;
            };
            let wasm = decode(version, &rom).unwrap();
            assert!(wasm.starts_with(b"\0asm"), "{version}: not a WASM module");
            assert!(wasm.len() > 1_000_000, "{version}: {} bytes", wasm.len());
            // Deterministic.
            assert_eq!(wasm, decode(version, &rom).unwrap());
        }
    }

    #[test]
    fn the_other_versions_rom_does_not_decode() {
        let (Some(us), Some(_)) = (rom(RomVersion::Us), rom(RomVersion::Jp)) else {
            eprintln!("skipping: needs both ROMs");
            return;
        };
        // The frame's checksum catches the wrong dictionary.
        assert!(decode(RomVersion::Jp, &us).is_err());
    }
}
