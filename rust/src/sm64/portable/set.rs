//! The generated tables of each game version (`tables.rs` for US,
//! `tables_jp.rs` for JP, both from `maketools/gen_portable_tables.py`) as
//! one value, so the code can work on either: [`Build::tables`].
//!
//! The lookups built from them on first use are cached here too, per version.

use std::collections::HashMap;
use std::sync::OnceLock;

use super::layout::{Item, K};
use super::{tables, tables_jp};

/// Everything the generator writes for one version of the game, and caches
/// derived from it.
pub struct Tables {
    /// The build ids (SHA-1 of the WASM's code), headless then visual.
    pub build_ids: [&'static str; 2],
    /// dlmalloc's `_gm_`, headless then visual.
    pub gm: [u32; 2],
    /// Where .data starts in the headless build.
    pub data_start: u32,
    /// Where .data starts, headless then visual.
    pub data_starts: [u32; 2],
    pub texture_cache: (u32, u32),
    pub renderer: (u32, u32),
    pub geo_cache: [u32; 2],
    pub pointees: &'static [&'static str],
    pub layouts: &'static [&'static [Item]],
    pub vars: &'static [(&'static str, u32, u32, u32, u16)],
    pub runs: &'static [(u32, u32, u32)],
    pub fns: &'static [(u16, u16, &'static str)],
    pub named: &'static [(&'static str, u32, u16)],
    pub node_types: &'static [(u16, &'static str)],
    pub common_pointer_slots: u128,
    pub behavior_pointer_slots: &'static [(u32, u128)],
    pub pointer_slots: u128,
    /// Object field slots that only ever hold pointers.
    pub always_pointer_slots: u128,
    /// Every behavior script: (headless address, shared slots its code uses
    /// as pointers, shared slots it uses as numbers, name), by address.
    pub bhv_slots: &'static [(u32, u128, u128, &'static str)],
    pub(super) runs_by_visual: OnceLock<Vec<(u32, u32, u32)>>,
    pub(super) fn_maps: OnceLock<(HashMap<u32, u32>, HashMap<u32, u32>)>,
    pub(super) pointee: OnceLock<Vec<Option<(u32, u16)>>>,
    pub(super) only_words: OnceLock<Vec<bool>>,
    pub(super) object_layout: OnceLock<Option<u16>>,
    pub(super) object_pool: OnceLock<Option<(u32, u32, u32)>>,
}

macro_rules! tables_of {
    ($t:ident) => {
        Tables {
            build_ids: [$t::BUILD_ID_HEADLESS, $t::BUILD_ID_VISUAL],
            gm: $t::GM,
            data_start: $t::DATA_START,
            data_starts: $t::DATA_STARTS,
            texture_cache: $t::TEXTURE_CACHE,
            renderer: $t::RENDERER,
            geo_cache: $t::GEO_CACHE,
            pointees: $t::POINTEES,
            layouts: $t::LAYOUTS,
            vars: $t::VARS,
            runs: $t::RUNS,
            fns: $t::FNS,
            named: $t::NAMED,
            node_types: $t::NODE_TYPES,
            common_pointer_slots: $t::COMMON_POINTER_SLOTS,
            behavior_pointer_slots: $t::BEHAVIOR_POINTER_SLOTS,
            pointer_slots: $t::POINTER_SLOTS,
            always_pointer_slots: $t::ALWAYS_POINTER_SLOTS,
            bhv_slots: $t::BHV_SLOTS,
            runs_by_visual: OnceLock::new(),
            fn_maps: OnceLock::new(),
            pointee: OnceLock::new(),
            only_words: OnceLock::new(),
            object_layout: OnceLock::new(),
            object_pool: OnceLock::new(),
        }
    };
}

/// The US game's tables.
pub static US: Tables = tables_of!(tables);
/// The Japanese 1.0 game's tables.
pub static JP: Tables = tables_of!(tables_jp);

impl Tables {
    /// The extent of a layout: the end of its last item.
    pub fn layout_size(&self, layout: u16) -> usize {
        self.layouts[layout as usize]
            .iter()
            .map(|&Item(offset, kind, count, stride)| {
                let last = match kind {
                    K::S1 => 1,
                    K::S2 => 2,
                    K::S4 | K::Ptr(_) | K::Fn | K::Word => 4,
                    K::S8 => 8,
                    K::Opaque(n) => n as usize,
                    K::Layout(l) => self.layout_size(l),
                };
                offset as usize + (count.max(1) as usize - 1) * stride as usize + last
            })
            .max()
            .unwrap_or(0)
    }

    /// Calls `f(address, kind, layout, offset in that layout)` for every
    /// scalar leaf of something with `layout` at `base`.
    pub fn leaves(&self, layout: u16, base: u32, f: &mut impl FnMut(u32, K, u16, u32)) {
        for &Item(offset, kind, count, stride) in self.layouts[layout as usize] {
            for i in 0..count {
                let o = offset + i * stride;
                match kind {
                    K::Layout(l) => self.leaves(l, base + o, f),
                    _ => f(base + o, kind, layout, o),
                }
            }
        }
    }

    /// A fingerprint of the tables (the variables and their order), so a
    /// state is only loaded with the tables that wrote it.
    pub fn id(&self) -> u32 {
        let mut h: u32 = 0x811c9dc5;
        for v in self.vars {
            for b in v.0.bytes().chain(v.3.to_le_bytes()) {
                h = (h ^ b as u32).wrapping_mul(0x01000193);
            }
        }
        h ^ self.pointees.len() as u32
    }
}
