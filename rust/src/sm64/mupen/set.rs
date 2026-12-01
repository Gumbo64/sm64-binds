//! The generated tables of each game version (`tables.rs` for US,
//! `tables_jp.rs` for JP, both from `maketools/gen_mupen_tables.py`) as one
//! value, so the loader can work on either: [`for_version`].

use super::layout::{Item, Target, Var};
use super::{tables, tables_jp};
use crate::RomVersion;

/// Everything the generator writes for one version of the game.
pub struct Tables {
    /// The headless WASM these addresses are for (its code's SHA-1).
    pub build_id: &'static str,
    pub layouts: &'static [&'static [Item]],
    pub vars: &'static [Var],
    pub n64_only: &'static [(&'static str, u32)],
    pub port_only: &'static [(&'static str, u32)],
    pub named: &'static [(&'static str, u32, u16)],
    pub s16_slots_all: u128,
    pub s16_slots: &'static [(&'static str, u128)],
    pub pointer_slots: u128,
    pub path_behaviors: &'static [&'static str],
    pub segment_named: &'static [(u32, u32, u32)],
    pub targets: &'static [Target],
}

macro_rules! tables_of {
    ($t:ident) => {
        Tables {
            build_id: $t::BUILD_ID,
            layouts: $t::LAYOUTS,
            vars: $t::VARS,
            n64_only: $t::N64_ONLY,
            port_only: $t::PORT_ONLY,
            named: $t::NAMED,
            s16_slots_all: $t::S16_SLOTS_ALL,
            s16_slots: $t::S16_SLOTS,
            pointer_slots: $t::POINTER_SLOTS,
            path_behaviors: $t::PATH_BEHAVIORS,
            segment_named: $t::SEGMENT_NAMED,
            targets: $t::TARGETS,
        }
    };
}

static US: Tables = tables_of!(tables);
static JP: Tables = tables_of!(tables_jp);

/// The tables of `version`.
pub fn for_version(version: RomVersion) -> &'static Tables {
    match version {
        RomVersion::Us => &US,
        RomVersion::Jp => &JP,
    }
}

impl Tables {
    /// A variable by name.
    pub fn var(&self, name: &str) -> Option<&'static Var> {
        self.vars.iter().find(|v| v.name == name)
    }

    /// A named struct's (size, layout), from `NAMED`.
    pub fn named(&self, name: &str) -> Option<(u32, u16)> {
        self.named
            .binary_search_by(|(n, _, _)| n.cmp(&name))
            .ok()
            .map(|i| (self.named[i].1, self.named[i].2))
    }

    pub fn n64_only(&self, name: &str) -> Option<u32> {
        self.n64_only
            .iter()
            .find(|(n, _)| *n == name)
            .map(|(_, a)| *a)
    }

    pub fn port_only(&self, name: &str) -> Option<u32> {
        self.port_only
            .iter()
            .find(|(n, _)| *n == name)
            .map(|(_, a)| *a)
    }

    /// `v` inside a symbol both builds have: the same offset in the port's.
    pub fn target(&self, v: u32) -> Option<u32> {
        let i = self.targets.partition_point(|t| t.0 <= v);
        let t = self.targets.get(i.checked_sub(1)?)?;
        (v - t.0 < t.2).then(|| t.1 + (v - t.0))
    }

    /// A symbol both builds have, by name: (N64 address, port address, size).
    pub fn target_by_name(&self, name: &str) -> Option<(u32, u32, u32)> {
        self.targets
            .iter()
            .find(|t| t.3 == name)
            .map(|t| (t.0, t.1, t.2))
    }
}
