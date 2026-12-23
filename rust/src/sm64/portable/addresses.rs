//! Portable addresses: how a pointer or function pointer of one build is
//! written so the other build can read it.
//!
//! The portable address space is:
//!
//! - globals and constant data: the **headless** build's addresses. The
//!   rendering build's are translated through `Tables::runs`, runs of input
//!   sections that sit in the same order in both linker maps (headless start,
//!   visual start, length);
//! - malloc blocks: [`HEAP_BASE`] + the block's offset in the state's block list
//!   (each block rounded up to 16 bytes) + the offset inside it (see `relocate.rs`);
//! - function pointers (WASM table indices): the headless build's index,
//!   translated through `Tables::fns`, the functions both builds have by name.
//!
//! An address outside every run, or a function only one build has, has no
//! translation: the export nulls it and counts it as unresolved.
//!
//! Read next: `heap.rs`.

use std::collections::HashMap;

use super::builds::Build;
use super::set::Tables;

/// Where portable pointers to malloc blocks start.
pub const HEAP_BASE: u32 = 0x4000_0000;

/// `RUNS` as (visual start, headless start, length), sorted by visual start.
fn runs_by_visual(t: &'static Tables) -> &'static [(u32, u32, u32)] {
    t.runs_by_visual.get_or_init(|| {
        let mut v: Vec<_> = t.runs.iter().map(|&(h, v, s)| (v, h, s)).collect();
        v.sort_unstable();
        v
    })
}

/// `a` translated by the run (from, to, length) that holds it, if one does.
fn lookup_run(runs: &[(u32, u32, u32)], a: u32) -> Option<u32> {
    let i = runs.partition_point(|r| r.0 <= a);
    let r = runs.get(i.checked_sub(1)?)?;
    (a - r.0 < r.2).then(|| r.1 + (a - r.0))
}

/// The portable (headless) address of a global or constant at `a` in `build`'s memory.
pub fn to_canonical_global(build: Build, a: u32) -> Option<u32> {
    let t = build.tables();
    if build.is_headless() {
        lookup_run(t.runs, a).map(|_| a)
    } else {
        lookup_run(runs_by_visual(t), a)
    }
}

/// Where a portable (headless) global address is in `build`'s memory.
pub fn from_canonical_global(build: Build, a: u32) -> Option<u32> {
    let t = build.tables();
    if build.is_headless() {
        lookup_run(t.runs, a).map(|_| a)
    } else {
        lookup_run(t.runs, a)
    }
}

/// (headless index -> visual index, visual index -> headless index).
fn fn_maps(t: &'static Tables) -> &'static (HashMap<u32, u32>, HashMap<u32, u32>) {
    t.fn_maps.get_or_init(|| {
        let h2v = t
            .fns
            .iter()
            .map(|&(h, v, _)| (h as u32, v as u32))
            .collect();
        let v2h = t
            .fns
            .iter()
            .map(|&(h, v, _)| (v as u32, h as u32))
            .collect();
        (h2v, v2h)
    })
}

/// The portable (headless) function table index of `build`'s index `idx`.
pub fn fn_to_canonical(build: Build, idx: u32) -> Option<u32> {
    if build.is_headless() {
        Some(idx)
    } else {
        fn_maps(build.tables()).1.get(&idx).copied()
    }
}

/// `build`'s function table index for portable index `idx`.
pub fn fn_from_canonical(build: Build, idx: u32) -> Option<u32> {
    if build.is_headless() {
        Some(idx)
    } else {
        fn_maps(build.tables()).0.get(&idx).copied()
    }
}
