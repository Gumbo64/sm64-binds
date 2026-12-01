//! Object fields that hold numbers stay numbers when a portable state is
//! translated to the other build.
//!
//! An object's field slots are a union: the same 4 bytes are a pointer for one
//! behavior and a number for another. Numbers that happened to look like
//! addresses used to be translated as pointers. One was a sign's
//! `oInteractType`, `INTERACT_TEXT` (0x800000), which became 0x810960 in the
//! rendering build. Touching the sign after a seek in the viewer then trapped
//! in `mario_process_interactions` (US and JP alike).
//!
//! Needs `../baserom.us.z64` and/or `../baserom.jp.z64` and the movie in `../tas/`;
//! each version is skipped when its ROM is absent.

use sm64_binds::portable::{Build, Portable, SlotUse, object_slot_use};
use sm64_binds::{GamePad, SM64Game, SM64GameGenerator};

const MOVIE: &str = concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../tas/tasvideos-2016M-0star.m64"
);

const OBJ_RAW: u32 = 0x88;
const OBJ_SLOTS: u32 = 0x50;
const OBJ_BEHAVIOR: u32 = 0x20C;
const O_INTERACT_TYPE: u32 = 0x2A;
const O_BEH_PARAMS: u32 = 0x40;
const O_MOVE_ANGLE_YAW: u32 = 0x10;
const O_FACE_ANGLE_YAW: u32 = 0x13;
const INTERACT_TEXT: u32 = 0x80_0000;

fn setup(version: &str) -> Option<(SM64GameGenerator, Vec<GamePad>)> {
    let rom = std::fs::read(format!(
        "{}/../baserom.{version}.z64",
        env!("CARGO_MANIFEST_DIR")
    ))
    .ok()?;
    let m64 = std::fs::read(MOVIE).ok()?;
    let n = u32::from_le_bytes(m64[0x18..0x1C].try_into().unwrap()) as usize;
    let pads = m64[0x400..]
        .as_chunks::<4>()
        .0
        .iter()
        .take(n)
        .map(|c| GamePad::new(u16::from_be_bytes([c[0], c[1]]), c[2] as i8, c[3] as i8))
        .collect();
    Some((SM64GameGenerator::new(rom).ok()?, pads))
}

fn builds(version: &str) -> (Build, Build) {
    match version {
        "us" => (Build::Headless, Build::Visual),
        _ => (Build::HeadlessJp, Build::VisualJp),
    }
}

fn u32_at(bytes: &[u8], o: u32) -> u32 {
    u32::from_le_bytes(bytes[o as usize..o as usize + 4].try_into().unwrap())
}

struct Checked {
    signs: usize,
    number_slots: usize,
}

/// Translates `game`'s state to the rendering build and checks every object
/// field slot that holds a number for its object: its bytes are the same as
/// in the game. Counts the signs whose `oInteractType` came through.
fn check_numbers_untouched(game: &SM64Game, version: &str) -> Checked {
    let (headless, visual) = builds(version);
    let t = headless.tables();
    let state = Portable::from_bytes(&game.export_portable().unwrap().to_bytes()).unwrap();
    // The blocks anywhere in the rendering build's heap: only the pool matters here.
    let mut next = 0x0200_0000;
    let addrs: Vec<u32> = state
        .chunk_sizes()
        .iter()
        .map(|&s| {
            let a = next;
            next += (s + 15) & !15;
            a
        })
        .collect();
    let (patches, _) = state.patches(visual, &addrs).unwrap();
    let pool = (0..Portable::var_count(headless))
        .find(|&i| Portable::var_name_of(i, headless).ends_with(":gObjectPool"))
        .unwrap();
    let (h_pool, size) = Portable::var_at(pool, headless);
    let (v_pool, _) = Portable::var_at(pool, visual);
    let translated = &patches.iter().find(|p| p.0 == v_pool).unwrap().1;
    let mut original = vec![0; size as usize];
    game.read_memory(h_pool, &mut original).unwrap();
    let sign = t
        .bhv_slots
        .iter()
        .find(|b| b.3 == "bhvMessagePanel")
        .unwrap()
        .0;

    let object = 0x260;
    let mut out = Checked {
        signs: 0,
        number_slots: 0,
    };
    for k in 0..size / object {
        let base = k * object;
        let behavior = u32_at(&original, base + OBJ_BEHAVIOR);
        for slot in 0..OBJ_SLOTS {
            let o = base + OBJ_RAW + 4 * slot;
            if object_slot_use(t, Some(behavior), slot) == SlotUse::Number {
                out.number_slots += 1;
                assert_eq!(
                    u32_at(translated, o),
                    u32_at(&original, o),
                    "{version}: object {k} (behavior {behavior:#x}) slot {slot:#x} changed in translation"
                );
            }
        }
        if behavior == sign
            && u32_at(&original, base + OBJ_RAW + 4 * O_INTERACT_TYPE) == INTERACT_TEXT
        {
            assert_eq!(
                u32_at(translated, base + OBJ_RAW + 4 * O_INTERACT_TYPE),
                INTERACT_TEXT,
                "{version}: sign {k}"
            );
            out.signs += 1;
        }
    }
    out
}

#[test]
fn always_numbers_are_never_pointers() {
    for version in ["us", "jp"] {
        let t = builds(version).0.tables();
        for slot in [
            O_INTERACT_TYPE,
            O_BEH_PARAMS,
            O_MOVE_ANGLE_YAW,
            O_FACE_ANGLE_YAW,
        ] {
            for b in t.bhv_slots.iter().map(|b| Some(b.0)).chain([None]) {
                assert_eq!(
                    object_slot_use(t, b, slot),
                    SlotUse::Number,
                    "{version} {slot:#x}"
                );
            }
        }
        // oAnimations: only ever a pointer.
        assert_eq!(object_slot_use(t, None, 0x26), SlotUse::Pointer);
        let by_name = |n: &str| t.bhv_slots.iter().find(|b| b.3 == n).map(|b| b.0);
        // Slot 0x1B: Mario's particle flags, the chain chomp's segments.
        assert_eq!(
            object_slot_use(t, by_name("bhvMario"), 0x1B),
            SlotUse::Number
        );
        assert_eq!(
            object_slot_use(t, by_name("bhvChainChomp"), 0x1B),
            SlotUse::Pointer
        );
    }
}

fn numbers_survive_translation_past_the_sign(version: &str) {
    let Some((generator, pads)) = setup(version) else {
        eprintln!("skipping: no {version} ROM or no movie");
        return;
    };
    let mut game = generator.create_game().unwrap();
    let mut signs = 0;
    let mut checked = 0;
    let mut at3000 = None;
    for (i, pad) in pads[..4500].iter().enumerate() {
        game.step_game(*pad).unwrap();
        let frame = i + 1;
        if frame == 3000 {
            at3000 = Some(game.export_portable().unwrap());
        }
        if [500, 1500, 3000, 4396, 4500].contains(&frame) {
            let c = check_numbers_untouched(&game, version);
            signs += c.signs;
            checked += c.number_slots;
        }
    }
    assert!(checked > 1000, "{version}: only {checked} number slots");
    assert!(signs > 0, "{version}: no sign to check");

    // What the viewer does: from the state at 3000, play on past 4396.
    let state = Portable::from_bytes(&at3000.unwrap().to_bytes()).unwrap();
    let mut loaded = generator.create_game().unwrap();
    loaded.load_portable(&state).unwrap();
    for pad in &pads[3000..4500] {
        loaded.step_game(*pad).unwrap();
    }
    assert_eq!(
        loaded.get_game_state().unwrap(),
        game.get_game_state().unwrap()
    );
}

#[test]
fn numbers_survive_translation_past_the_sign_jp() {
    numbers_survive_translation_past_the_sign("jp");
}

#[test]
fn numbers_survive_translation_past_the_sign_us() {
    numbers_survive_translation_past_the_sign("us");
}
