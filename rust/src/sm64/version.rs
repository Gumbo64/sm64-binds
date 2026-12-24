//! Which version of the game a ROM (and so a game build) is: the US release
//! or the Japanese 1.0 release. Each has its own WASM build, compiled from the
//! decomp with its `VERSION`, so the physics and behaviours are the real ones
//! of that release.

pub use super::rom::RomVersion;

use sha1::{Digest, Sha1};

use super::wasm_module::BuildId;

/// SHA-1 of the code of the bundled JP headless WASM (as for the precompiled
/// module, which was made from it).
const JP_BUILD: &str = include_str!("../../pkg/sm64_headless.jp.x86_64-linux.wasmu.sha1");

impl RomVersion {
    /// The version of a `.z64` ROM, by its SHA-1; `None` for any other file.
    pub fn detect(rom_bytes: &[u8]) -> Option<RomVersion> {
        let sha1 = format!("{:x}", Sha1::digest(rom_bytes));
        Self::ALL.into_iter().find(|v| v.rom_sha1() == sha1)
    }

    /// The version of a headless WASM, by its code ([`BuildId`]): JP for the
    /// bundled JP build, US for anything else (the US build, or a WASM built
    /// from `sm64-port` by hand).
    pub(crate) fn of_build(build_id: &BuildId) -> RomVersion {
        let hex: String = build_id.iter().map(|b| format!("{b:02x}")).collect();
        if hex == JP_BUILD.trim() {
            RomVersion::Jp
        } else {
            RomVersion::Us
        }
    }

    /// The error for a ROM that is none of the supported ones.
    pub(crate) fn unknown_rom_message() -> String {
        format!(
            "Invalid ROM. Should be a US (SHA-1 {}) or Japanese 1.0 (SHA-1 {}) copy, in z64 format (8.00MB)",
            RomVersion::Us.rom_sha1(),
            RomVersion::Jp.rom_sha1()
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rom(version: RomVersion) -> Option<Vec<u8>> {
        let path = std::path::Path::new(env!("CARGO_MANIFEST_DIR"))
            .join(format!("../baserom.{}.z64", version.as_str()));
        std::fs::read(path).ok()
    }

    #[test]
    fn names() {
        assert_eq!(RomVersion::Us.as_str(), "us");
        assert_eq!(RomVersion::Jp.to_string(), "jp");
    }

    #[test]
    fn detect_accepts_the_real_roms() {
        for version in RomVersion::ALL {
            let Some(rom) = rom(version) else {
                eprintln!("skipping: no baserom.{version}.z64");
                continue;
            };
            assert_eq!(RomVersion::detect(&rom), Some(version));
        }
    }

    #[test]
    fn detect_rejects_other_and_damaged_roms() {
        assert_eq!(RomVersion::detect(b""), None);
        assert_eq!(RomVersion::detect(b"not a rom"), None);
        let Some(rom) = rom(RomVersion::Us) else {
            eprintln!("skipping: no baserom.us.z64");
            return;
        };
        // A single flipped byte in a real ROM must fail validation.
        let mut corrupt = rom.clone();
        corrupt[0] ^= 0xFF;
        assert_eq!(RomVersion::detect(&corrupt), None);
        // So must a truncated one.
        assert_eq!(RomVersion::detect(&rom[..rom.len() - 1]), None);
    }

    #[test]
    fn unknown_rom_message_lists_both_sha1s() {
        let m = RomVersion::unknown_rom_message();
        assert!(m.contains(RomVersion::Us.rom_sha1()) && m.contains(RomVersion::Jp.rom_sha1()));
    }
}
