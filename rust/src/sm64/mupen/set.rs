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
    /// Object field slots that only ever hold pointers.
    pub always_pointer_slots: u128,
    /// For the slots that hold a pointer in some fields and a number in
    /// others: (behavior, slots its code uses as pointers, as numbers).
    pub bhv_slots: &'static [(&'static str, u128, u128)],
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
            always_pointer_slots: $t::ALWAYS_POINTER_SLOTS,
            bhv_slots: $t::BHV_SLOTS,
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

impl Tables {
    /// What object field `slot` of an object running behavior `behavior`
    /// holds, by the same rule as portable states
    /// ([`crate::portable::object_slot_use`]).
    pub fn object_slot_use(&self, behavior: Option<&str>, slot: u32) -> crate::portable::SlotUse {
        use crate::portable::SlotUse;
        let bit = 1u128 << slot;
        if self.pointer_slots & bit == 0 {
            return SlotUse::Number;
        }
        if self.always_pointer_slots & bit != 0 {
            return SlotUse::Pointer;
        }
        let Some(b) = behavior else {
            return SlotUse::Unknown;
        };
        match self.bhv_slots.binary_search_by_key(&b, |e| e.0) {
            Ok(i) => {
                let (_, ptr, num) = self.bhv_slots[i];
                match (ptr & bit != 0, num & bit != 0) {
                    (true, false) => SlotUse::Pointer,
                    (false, true) => SlotUse::Number,
                    _ => SlotUse::Unknown,
                }
            }
            Err(_) => SlotUse::Unknown,
        }
    }
}

#[cfg(test)]
mod tests {
    use crate::RomVersion;
    use crate::portable::{Build, SlotUse, object_slot_use};

    /// Mupen states and portable states tell numbers from pointers in an
    /// object's fields the same way, for every behavior and slot.
    #[test]
    fn object_slots_agree_with_portable_states() {
        for (version, build) in [
            (RomVersion::Us, Build::Headless),
            (RomVersion::Jp, Build::HeadlessJp),
        ] {
            let m = super::for_version(version);
            let p = build.tables();
            for &(addr, _, _, name) in p.bhv_slots {
                for slot in 0..0x50 {
                    assert_eq!(
                        m.object_slot_use(Some(name), slot),
                        object_slot_use(p, Some(addr), slot),
                        "{version} {name} slot {slot:#x}"
                    );
                }
            }
            for slot in 0..0x50 {
                assert_eq!(
                    m.object_slot_use(None, slot),
                    object_slot_use(p, None, slot)
                );
            }
            // A sign's interaction type, behavior params, angles: numbers.
            for slot in [0x2A, 0x40, 0x10, 0x13] {
                assert_eq!(
                    m.object_slot_use(Some("bhvMessagePanel"), slot),
                    SlotUse::Number
                );
            }
            assert_eq!(m.object_slot_use(Some("bhvMario"), 0x1B), SlotUse::Number);
            assert_eq!(
                m.object_slot_use(Some("bhvChainChomp"), 0x1B),
                SlotUse::Pointer
            );
        }
    }
}
