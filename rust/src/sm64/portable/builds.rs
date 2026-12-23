//! The builds a state can come from or go to: headless and rendering, of each
//! supported game version (US and JP 1.0).
//!
//! Both WASMs of a version are linked from the same objects with the same
//! struct layouts (wasm32), so the only things that differ for one variable
//! are its address (headless and visual columns of `Tables::vars`) and, for
//! heap data, where malloc put it. A state only loads into a build of its own
//! game version.
//!
//! Read next: `addresses.rs`.

use super::set::{self, Tables};

/// Which build a memory image or state belongs to.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Build {
    /// `build/us_web_headless`: what nodes, bots and the Rust/Python bindings run (US).
    Headless,
    /// `build/us_web`: the rendering build the browser runs (US).
    Visual,
    /// `build/jp_web_headless`: the Japanese 1.0 headless build.
    HeadlessJp,
    /// `build/jp_web`: the Japanese 1.0 rendering build.
    VisualJp,
}

impl Build {
    /// From the number written in a portable state header (and passed across `portable-wasm`).
    pub fn from_code(n: u32) -> Option<Self> {
        match n {
            0 => Some(Build::Headless),
            1 => Some(Build::Visual),
            2 => Some(Build::HeadlessJp),
            3 => Some(Build::VisualJp),
            _ => None,
        }
    }

    /// The number written in a portable state header: 0 US headless, 1 US visual,
    /// 2 JP headless, 3 JP visual.
    pub fn code(self) -> u32 {
        match self {
            Build::Headless => 0,
            Build::Visual => 1,
            Build::HeadlessJp => 2,
            Build::VisualJp => 3,
        }
    }

    /// 0 for headless, 1 for visual: the column of the per-build tables.
    pub fn index(self) -> usize {
        match self {
            Build::Headless | Build::HeadlessJp => 0,
            Build::Visual | Build::VisualJp => 1,
        }
    }

    pub fn is_headless(self) -> bool {
        self.index() == 0
    }

    /// Which game version this build is of: `"us"` or `"jp"`.
    pub fn version(self) -> &'static str {
        match self {
            Build::Headless | Build::Visual => "us",
            Build::HeadlessJp | Build::VisualJp => "jp",
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Build::Headless => "headless",
            Build::Visual => "visual",
            Build::HeadlessJp => "headless (jp)",
            Build::VisualJp => "visual (jp)",
        }
    }

    /// The generated tables for this build's game version.
    pub fn tables(self) -> &'static Tables {
        match self {
            Build::Headless | Build::Visual => &set::US,
            Build::HeadlessJp | Build::VisualJp => &set::JP,
        }
    }

    /// The SHA-1 of the WASM's code (without data sections) the tables were made from.
    pub fn build_id(self) -> &'static str {
        self.tables().build_ids[self.index()]
    }
}

/// Variable `i` of `VARS` in `build`'s memory: (address, size, layout, 0xFFFF for raw bytes).
pub(super) fn var_addr(build: Build, i: usize) -> (u32, u32, u16) {
    let v = &build.tables().vars[i];
    (if build.is_headless() { v.1 } else { v.2 }, v.3, v.4)
}
