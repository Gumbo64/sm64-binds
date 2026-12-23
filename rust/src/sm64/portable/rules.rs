//! Relocation rules: which words of a typed region are pointers.
//!
//! A layout says a word *may* be a pointer (`K::Ptr`, or `K::Word` for unions
//! and `uintptr_t`); these rules decide, per word, whether it is one. Getting
//! this wrong in either direction breaks a load: a pointer left alone points
//! at the wrong build's memory, and a number "relocated" as a pointer
//! changes the game (each rule below is here because of such a bug).
//!
//! - `K::Ptr` words are pointers, except render-list pointers
//!   ([`is_render_list`]: zeroed, they point into per-frame memory).
//! - `AllocOnlyPoolBlock::pad` is never a pointer ([`region_leaves`]): malloc
//!   leaves it unwritten.
//! - `K::Word` words are pointers only if they point into a block in use or at
//!   writable data; constant data counts only where a pointer to scripts or
//!   assets is expected ([`union_word_target`], [`may_point_to_constants`]).
//! - An object's `rawData` slot is classified by [`object_slot_use`] from the
//!   declared field types and the object's behavior (`Tables::bhv_slots`):
//!   number-only slots are never relocated, pointer-only slots may point into
//!   constant data, and undecided slots are relocated only if the value is
//!   *exactly* the start of an object in `gObjectPool`, a behavior script, or a
//!   malloc block ([`strict_target`]). That prevents `oInteractType`
//!   (`INTERACT_TEXT = 0x800000`), timers, or yaw values from being corrupted.
//!
//! Read next: `plausible.rs`, the checks made before a region is applied at all.

use super::addresses::to_canonical_global;
use super::image::{Image, PointsTo};
use super::layout::K;
use super::regions::{Owner, PTRS};
use super::set::Tables;
use super::types::*;

/// What an object field slot holds, as far as the declared types of the
/// fields in it and the object's behavior say.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SlotUse {
    /// Only numbers are declared in the slot, or the behavior's code only
    /// uses it for numbers: never a pointer.
    Number,
    /// Only pointers are declared in the slot, or the behavior's code only
    /// uses it for pointers.
    Pointer,
    /// The slot holds a pointer in some fields and a number in others, and
    /// the behavior's code uses it as both (or as neither, or the behavior is
    /// unknown): a pointer only if it is exactly the start of something a
    /// pointer can point to (see [`strict_target`]).
    Unknown,
}

/// What `slot` of an object whose behavior script is at headless address
/// `behavior` holds (see [`SlotUse`] and `docs/portable-state.md`).
pub fn object_slot_use(t: &Tables, behavior: Option<u32>, slot: u32) -> SlotUse {
    let bit = 1u128 << slot;
    if t.pointer_slots & bit == 0 {
        return SlotUse::Number;
    }
    if t.always_pointer_slots & bit != 0 {
        return SlotUse::Pointer;
    }
    let Some(b) = behavior else {
        return SlotUse::Unknown;
    };
    let Ok(i) = t.bhv_slots.binary_search_by_key(&b, |e| e.0) else {
        return SlotUse::Unknown;
    };
    let (_, ptr, num, _) = t.bhv_slots[i];
    match (ptr & bit != 0, num & bit != 0) {
        (true, false) => SlotUse::Pointer,
        (false, true) => SlotUse::Number,
        _ => SlotUse::Unknown,
    }
}

/// Pointers to the display lists the render walk builds (a master list's
/// heads and tails): the rendering build leaves them set at the end of a frame,
/// the headless one clears them, and they point into per-frame memory. They
/// are not state: a loaded game starts with none.
pub(super) fn is_render_list(t: &Tables, pointee: u16) -> bool {
    t.pointees[pointee as usize] == "DisplayListNode"
}

/// Calls `f(address, kind, layout, offset in that layout)` for every scalar
/// leaf of a region: [`leaves`] of its layout, or its words for a [`PTRS`] region.
pub(super) fn region_leaves(
    t: &Tables,
    layout: u16,
    base: u32,
    count: u32,
    f: &mut impl FnMut(u32, K, u16, u32),
) {
    if layout == PTRS {
        for i in 0..count {
            f(base + 4 * i, K::Word, PTRS, 4 * i);
        }
    } else {
        // `AllocOnlyPoolBlock::pad` (a `void *`, "require 8 bytes alignment") is never written:
        // whatever malloc left there is not a pointer, though it can look like one.
        let pool_block = named_by(t, "AllocOnlyPoolBlock").map(|x| x.1);
        leaves(t, layout, base, &mut |a, k, l, o| {
            if !(Some(l) == pool_block && o == 4) {
                f(a, k, l, o)
            }
        });
    }
}

/// Whether a word in a union is a pointer (and which sort): one into a block
/// in use, or to a global at or after the start of `.data` (or into constant
/// data too, if `rodata_ok`). Anything else is a number ([`PointsTo::Null`]).
pub(super) fn union_word_target(img: &Image, v: u32, rodata_ok: bool) -> PointsTo {
    let data_start = img.build.tables().data_start;
    match img.classify(v) {
        PointsTo::Heap(c, o) => PointsTo::Heap(c, o),
        PointsTo::Global(g) if g >= data_start || rodata_ok => PointsTo::Global(g),
        _ => PointsTo::Null,
    }
}

/// `v` as a pointer only if it is exactly the start of an object in the
/// object pool, of a behavior script, or of a malloc block.
pub(super) fn strict_target(img: &Image, v: u32) -> PointsTo {
    let t = img.build.tables();
    match img.classify(v) {
        PointsTo::Heap(ci, 0) => PointsTo::Heap(ci, 0),
        PointsTo::Global(g) => {
            let in_pool = object_pool(t).is_some_and(|(pool, size, n)| {
                g >= pool && g < pool + size * n && (g - pool) % size == 0
            });
            let behavior = t.bhv_slots.binary_search_by_key(&g, |e| e.0).is_ok();
            if in_pool || behavior {
                PointsTo::Global(g)
            } else {
                PointsTo::Null
            }
        }
        _ => PointsTo::Null,
    }
}

/// Variables that only hold render walk state (not game state): never ghosted.
pub(super) fn is_display_list_heap(t: &Tables, owner: Owner) -> bool {
    matches!(owner, Owner::Var(i) if t.vars[i].0.ends_with(":gDisplayListHeap"))
}

/// Whether the word at `a`, at offset `off` of a `layout` region, is an object's `rawData`
/// slot that its behavior does not use as a pointer: a number, whatever its value.
pub(super) fn is_number_slot(img: &Image, obj: Option<u16>, layout: u16, a: u32, off: u32) -> bool {
    if Some(layout) != obj || !(OBJ_RAW..OBJ_RAW + 4 * OBJ_RAW_WORDS).contains(&off) {
        return false;
    }
    let t = img.build.tables();
    let behavior = img
        .read(a - off + OBJ_BEHAVIOR)
        .and_then(|b| to_canonical_global(img.build, b));
    matches!(
        object_slot_use(t, behavior, (off - OBJ_RAW) / 4),
        SlotUse::Number
    )
}

/// What a `K::Word` value `v` at `a` (offset `off` in `layout`) points to, if it
/// is a pointer. An object's field slots go by [`object_slot_use`]: a number that
/// happens to look like an address (an interaction type, an angle, behavior params)
/// is left as it is.
pub(super) fn word_target(
    img: &Image,
    obj: Option<u16>,
    layout: u16,
    a: u32,
    v: u32,
    off: u32,
) -> PointsTo {
    let t = img.build.tables();
    if Some(layout) == obj && (OBJ_RAW..OBJ_RAW + 4 * OBJ_RAW_WORDS).contains(&off) {
        let behavior = img
            .read(a - off + OBJ_BEHAVIOR)
            .and_then(|b| to_canonical_global(img.build, b));
        return match object_slot_use(t, behavior, (off - OBJ_RAW) / 4) {
            SlotUse::Number => PointsTo::Null,
            SlotUse::Pointer => union_word_target(img, v, true),
            SlotUse::Unknown => strict_target(img, v),
        };
    }
    union_word_target(img, v, may_point_to_constants(t, obj, layout, off))
}

/// Whether a union word at offset `off` of a `layout` region may point into
/// constant data (scripts, assets), not only at writable data.
pub(super) fn may_point_to_constants(t: &Tables, obj: Option<u16>, layout: u16, off: u32) -> bool {
    // arrays of uintptr_t (the segment table, the level script and geo layout
    // stacks) hold addresses of scripts and assets
    if only_words(t, layout) {
        return true;
    }
    // bhvStack: addresses inside behavior scripts
    Some(layout) == obj && (OBJ_BHV_STACK..OBJ_BHV_STACK + 32).contains(&off)
}
