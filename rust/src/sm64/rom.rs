use std::fmt;

/// A version of Super Mario 64 this crate can run.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum RomVersion {
    /// The North American release (1996).
    Us,
    /// The Japanese release, 1.0 (1996).
    Jp,
}

impl RomVersion {
    /// Every supported version.
    pub const ALL: [RomVersion; 2] = [RomVersion::Us, RomVersion::Jp];

    /// `"us"` or `"jp"`.
    pub fn as_str(self) -> &'static str {
        match self {
            RomVersion::Us => "us",
            RomVersion::Jp => "jp",
        }
    }

    /// The SHA-1 of this version's `.z64` ROM (lower case hex).
    pub fn rom_sha1(self) -> &'static str {
        match self {
            RomVersion::Us => "9bef1128717f958171a4afac3ed78ee2bb4e86ce",
            RomVersion::Jp => "8a20a5c83d6ceb0f0506cfc9fa20d8f438cafe51",
        }
    }

    /// The MD5 of this version's `.z64` ROM, as Mupen64 writes it in its
    /// savestates (upper case hex).
    pub fn rom_md5(self) -> &'static str {
        match self {
            RomVersion::Us => "20B854B239203BAF6C961B850A4A51A2",
            RomVersion::Jp => "85D61F5525AF708C9F1E84DCE6DC10E9",
        }
    }
}

impl fmt::Display for RomVersion {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(self.as_str())
    }
}
