//! Lookups over the generated tables: struct layouts by name, what a pointer
//! points to, and the offsets of `struct Object` the rules need.
//!
//! Everything here is a pure function of [`Tables`]; nothing reads memory.
//!
//! Read next: `regions.rs`.

use super::layout::K;
use super::set::Tables;

/// Calls `f(address, kind, layout, offset in that layout)` for every scalar
/// leaf of something with `layout` at `base`.
pub(super) fn leaves(t: &Tables, layout: u16, base: u32, f: &mut impl FnMut(u32, K, u16, u32)) {
    t.leaves(layout, base, f);
}

/// (size, layout) of what pointee `id` points to, if it is a struct we know.
pub(super) fn pointee(t: &Tables, id: u16) -> Option<(u32, u16)> {
    t.pointee.get_or_init(|| {
        t.pointees
            .iter()
            .map(|n| {
                t.named
                    .binary_search_by(|(m, _, _)| m.cmp(n))
                    .ok()
                    .map(|i| (t.named[i].1, t.named[i].2))
            })
            .collect()
    })[id as usize]
}

/// Whether a layout is nothing but `uintptr_t` words.
pub(super) fn only_words(t: &Tables, layout: u16) -> bool {
    t.only_words
        .get_or_init(|| {
            t.layouts
                .iter()
                .map(|items| !items.is_empty() && items.iter().all(|i| matches!(i.1, K::Word)))
                .collect()
        })
        .get(layout as usize)
        .copied()
        .unwrap_or(false)
}

/// (size, layout) of the struct called `name`.
pub(super) fn named_by(t: &Tables, name: &str) -> Option<(u32, u16)> {
    t.named
        .binary_search_by(|(m, _, _)| m.cmp(&name))
        .ok()
        .map(|i| (t.named[i].1, t.named[i].2))
}

/// The layout of `struct Object`.
pub(super) fn object_layout(t: &Tables) -> Option<u16> {
    *t.object_layout
        .get_or_init(|| named_by(t, "Object").map(|x| x.1))
}

/// `gObjectPool` as (headless address, size of an object, number of objects).
pub(super) fn object_pool(t: &Tables) -> Option<(u32, u32, u32)> {
    *t.object_pool.get_or_init(|| {
        let v = t.vars.iter().find(|v| v.0.ends_with(":gObjectPool"))?;
        let size = named_by(t, "Object")?.0;
        Some((v.1, size, v.3 / size))
    })
}

/// `struct Object`'s first rawData slot, from include/object_fields.h.
pub(super) const OBJ_RAW: u32 = 0x88;
/// `behavior`: the address of the object's behavior script.
pub(super) const OBJ_BEHAVIOR: u32 = 0x20C;
/// `rawData`'s length in words (`asU32[0x50]`): after it come real pointers (`curBhvCommand`, ...).
pub(super) const OBJ_RAW_WORDS: u32 = 0x50;
/// `struct Object::bhvStack` (uintptr_t[8]).
pub(super) const OBJ_BHV_STACK: u32 = 0x1D4;

/// The layout of `struct AllocOnlyPool`.
pub(super) fn pool_layout(t: &Tables) -> Option<u16> {
    named_by(t, "AllocOnlyPool").map(|x| x.1)
}
