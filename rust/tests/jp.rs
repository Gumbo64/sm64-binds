//! The Japanese (1.0) game: the same API as the US one, on its own build of
//! the game (the decomp compiled with `VERSION=jp`).
//!
//! Needs `../baserom.jp.z64` (and, for the comparisons with the US game,
//! `../baserom.us.z64`; for the movie tests, `../tas/`); each test skips when
//! what it needs is absent.

use sm64_binds::portable::Portable;
use sm64_binds::{GamePad, RomVersion, SM64Game, SM64GameGenerator, SaveState, buttons};

const JP_ROM: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../baserom.jp.z64");
const US_ROM: &str = concat!(env!("CARGO_MANIFEST_DIR"), "/../baserom.us.z64");
const MOVIE: &str = concat!(
    env!("CARGO_MANIFEST_DIR"),
    "/../tas/tasvideos-2016M-0star.m64"
);

fn generator(path: &str) -> Option<SM64GameGenerator> {
    SM64GameGenerator::new(std::fs::read(path).ok()?).ok()
}

macro_rules! jp_or_skip {
    () => {
        match generator(JP_ROM) {
            Some(g) => g,
            None => {
                eprintln!("skipping: no JP .z64 ROM at {JP_ROM}");
                return;
            }
        }
    };
}

macro_rules! both_or_skip {
    () => {
        match (generator(US_ROM), generator(JP_ROM)) {
            (Some(us), Some(jp)) => (us, jp),
            _ => {
                eprintln!("skipping: needs both the US and the JP ROM");
                return;
            }
        }
    };
}

macro_rules! movie_or_skip {
    () => {
        match std::fs::read(MOVIE) {
            Ok(m64) => pads(&m64),
            Err(_) => {
                eprintln!("skipping: no movie at {MOVIE}");
                return;
            }
        }
    };
}

fn pads(m64: &[u8]) -> Vec<GamePad> {
    let n = u32::from_le_bytes(m64[0x18..0x1C].try_into().unwrap()) as usize;
    m64[0x400..]
        .as_chunks::<4>()
        .0
        .iter()
        .take(n)
        .map(|c| GamePad::new(u16::from_be_bytes([c[0], c[1]]), c[2] as i8, c[3] as i8))
        .collect()
}

/// The mixed input script of `gameplay.rs`.
fn input_script(frames: usize) -> Vec<GamePad> {
    (0..frames)
        .map(|i| {
            let mut pad = GamePad::default();
            if i % 2 == 0 {
                pad.button = buttons::A_BUTTON;
            }
            if i % 17 == 0 {
                pad.button |= buttons::START_BUTTON;
            }
            if i % 7 == 0 {
                pad.button |= buttons::Z_TRIG;
            }
            pad.stick_y = match i % 4 {
                0 => 80,
                1 => -80,
                _ => 0,
            };
            pad.stick_x = if i % 5 == 0 { -80 } else { 0 };
            pad
        })
        .collect()
}

fn play(game: &mut SM64Game, pads: &[GamePad]) {
    for p in pads {
        game.step_game(*p).unwrap();
    }
}

// `struct MarioState` (include/types.h).
const MARIO_ACTION: u32 = 0x0C;
const MARIO_PREV_ACTION: u32 = 0x10;
const MARIO_USED_OBJ: u32 = 0x80;
const MARIO_OBJ: u32 = 0x88;

const ACT_GROUP_MASK: u32 = 0x1C0;
const ACT_GROUP_CUTSCENE: u32 = 0x100;
const ACT_HOLDING_POLE: u32 = 0x0810_0340;
const ACT_WALL_KICK_AIR: u32 = 0x0300_0886;
const ACT_SOFT_BONK: u32 = 0x0102_08B6;

fn mario_u32(game: &mut SM64Game, offset: u32) -> u32 {
    let m = game.call_export_u32("get_mario_state").unwrap();
    let mut b = [0; 4];
    game.read_memory(m + offset, &mut b).unwrap();
    u32::from_le_bytes(b)
}

fn set_mario_u32(game: &mut SM64Game, offset: u32, value: u32) {
    let m = game.call_export_u32("get_mario_state").unwrap();
    let (store, _, memory) = game.wasm_parts();
    memory
        .view(store)
        .write((m + offset).into(), &value.to_le_bytes())
        .unwrap();
}

#[test]
fn the_generator_and_its_games_are_jp() {
    let generator = jp_or_skip!();
    assert_eq!(generator.get_version(), RomVersion::Jp);
    let game = generator.create_game().unwrap();
    assert_eq!(game.get_version(), RomVersion::Jp);
    assert_eq!(game.get_version().as_str(), "jp");
    assert_eq!(game.get_version().to_string(), "jp");
}

#[test]
fn the_us_rom_still_makes_a_us_game() {
    let Some(generator) = generator(US_ROM) else {
        eprintln!("skipping: no US .z64 ROM at {US_ROM}");
        return;
    };
    assert_eq!(generator.get_version(), RomVersion::Us);
    assert_eq!(
        generator.create_game().unwrap().get_version(),
        RomVersion::Us
    );
}

#[test]
fn an_unknown_rom_is_refused_with_both_hashes() {
    let err = SM64GameGenerator::new(b"not a ROM".to_vec())
        .unwrap_err()
        .to_string();
    assert!(err.contains("Invalid ROM"), "{err}");
    assert!(err.contains(RomVersion::Us.rom_sha1()), "{err}");
    assert!(err.contains(RomVersion::Jp.rom_sha1()), "{err}");
}

#[test]
fn the_jp_game_runs_precompiled_where_us_does() {
    let generator = jp_or_skip!();
    let game = generator.create_game().unwrap();
    if cfg!(all(
        target_arch = "x86_64",
        target_os = "linux",
        target_env = "gnu"
    )) && std::env::var("SM64_BACKEND").as_deref() != Ok("cranelift")
    {
        assert_eq!(game.backend(), "precompiled");
    }
}

#[test]
fn the_jp_game_boots_steps_and_reaches_a_level() {
    let generator = jp_or_skip!();
    let mut game = generator.create_game().unwrap();
    let fresh = game.get_game_state().unwrap();
    assert_eq!(fresh.num_stars, 0);
    play(&mut game, &input_script(1200));
    let state = game.get_game_state().unwrap();
    assert_ne!(state, fresh, "the state must advance");
    assert!(state.level_num > 0, "{state:?}");
}

#[test]
fn identical_inputs_give_identical_jp_games() {
    let generator = jp_or_skip!();
    let (mut a, mut b) = (
        generator.create_game().unwrap(),
        generator.create_game().unwrap(),
    );
    for pad in input_script(1500) {
        a.step_game(pad).unwrap();
        b.step_game(pad).unwrap();
        assert_eq!(a.get_game_state().unwrap(), b.get_game_state().unwrap());
    }
    assert_eq!(a.save_state(), b.save_state());
}

#[test]
fn jp_copies_and_save_states_stay_in_lockstep() {
    let generator = jp_or_skip!();
    let script = input_script(2000);
    let mut original = generator.create_game().unwrap();
    play(&mut original, &script[..1000]);

    let mut copy = generator.copy_from(&original).unwrap();
    let saved = original.save_state();
    let restored_bytes = SaveState::from_bytes(saved.as_bytes().to_vec()).unwrap();
    let mut restored = generator.create_game().unwrap();
    restored.load_state(&restored_bytes).unwrap();

    for pad in &script[1000..] {
        for g in [&mut original, &mut copy, &mut restored] {
            g.step_game(*pad).unwrap();
        }
        let s = original.get_game_state().unwrap();
        assert_eq!(copy.get_game_state().unwrap(), s);
        assert_eq!(restored.get_game_state().unwrap(), s);
    }
}

#[test]
fn a_us_save_state_does_not_load_into_a_jp_game() {
    let (us, jp) = both_or_skip!();
    let state = us.create_game().unwrap().save_state();
    assert!(jp.create_game().unwrap().load_state(&state).is_err());
}

/// The two versions are different builds: the same inputs do not give the same game.
#[test]
fn the_same_inputs_give_a_different_game_than_us() {
    let (us, jp) = both_or_skip!();
    let pads = movie_or_skip!();
    let (mut a, mut b) = (us.create_game().unwrap(), jp.create_game().unwrap());
    play(&mut a, &pads[..2000]);
    play(&mut b, &pads[..2000]);
    let (sa, sb) = (a.get_game_state().unwrap(), b.get_game_state().unwrap());
    // The same movie: both games went through the menus into the castle
    // grounds, but JP's shorter intro has Mario somewhere else by now.
    assert_eq!((sa.level_num, sb.level_num), (6, 16), "{sa:?} {sb:?}");
    assert_ne!(sa.pos, sb.pos);
}

/// A known physics difference between the releases: on a pole, A and Z
/// pressed on the same frame. The US game checks Z first and drops Mario off
/// (a soft bonk); JP 1.0 checks A first and Mario jumps off (a wall kick).
/// See `act_holding_pole` in `src/game/mario_actions_automatic.c`.
#[test]
fn a_and_z_on_a_pole_wall_kicks_in_jp_and_drops_in_us() {
    let (us, jp) = both_or_skip!();
    let pads = movie_or_skip!();
    let mut outcome = Vec::new();
    for generator in [&us, &jp] {
        let mut game = generator.create_game().unwrap();
        // Through the menus into the castle grounds, and on with the movie
        // until Mario is in ordinary play (standing, moving or in the air:
        // not in the intro's cutscene).
        let mut frame = 1300;
        play(&mut game, &pads[..frame]);
        loop {
            let action = mario_u32(&mut game, MARIO_ACTION);
            let level = game.get_game_state().unwrap().level_num;
            if level == 16 && action != 0 && action & ACT_GROUP_MASK < ACT_GROUP_CUTSCENE {
                break;
            }
            game.step_game(pads[frame]).unwrap();
            frame += 1;
            assert!(
                frame < 3000,
                "{}: Mario never got going",
                game.get_version()
            );
        }
        // No buttons held, so that A and Z are pressed (not held) next frame.
        game.step_game(GamePad::default()).unwrap();
        // Mario holding a pole (the "pole" is Mario's own object: what the
        // action uses it for comes after the buttons are read), then A+Z.
        let mario_obj = mario_u32(&mut game, MARIO_OBJ);
        set_mario_u32(&mut game, MARIO_USED_OBJ, mario_obj);
        set_mario_u32(&mut game, MARIO_ACTION, ACT_HOLDING_POLE);
        game.step_game(GamePad::new(buttons::A_BUTTON | buttons::Z_TRIG, 0, 0))
            .unwrap();
        // The new action runs in the same frame and moves on (the soft bonk
        // lands, the wall kick turns into a ground pound with Z pressed): it
        // is the previous action.
        outcome.push(mario_u32(&mut game, MARIO_PREV_ACTION));
    }
    assert_eq!(outcome, [ACT_SOFT_BONK, ACT_WALL_KICK_AIR], "{outcome:#x?}");
}

#[test]
fn jp_portable_states_go_on_like_the_original() {
    let generator = jp_or_skip!();
    let pads = movie_or_skip!();
    for frame in [1500, 3000] {
        let mut original = generator.create_game().unwrap();
        play(&mut original, &pads[..frame]);
        let state = original.export_portable().unwrap();
        let state = Portable::from_bytes(&state.to_bytes()).unwrap();
        assert_eq!(state.source.version(), "jp");

        let mut loaded = generator.create_game().unwrap();
        play(&mut loaded, &pads[..50]);
        let report = loaded.load_portable(&state).unwrap();
        assert_eq!(report.untranslated, 0, "frame {frame}: {report:?}");
        for (i, pad) in pads[frame..frame + 300].iter().enumerate() {
            original.step_game(*pad).unwrap();
            loaded.step_game(*pad).unwrap();
            assert_eq!(
                original.get_game_state().unwrap(),
                loaded.get_game_state().unwrap(),
                "frame {frame}, {} frames after loading",
                i + 1
            );
        }
    }
}

#[test]
fn portable_states_do_not_cross_versions() {
    let (us, jp) = both_or_skip!();
    let pads = movie_or_skip!();
    let mut us_game = us.create_game().unwrap();
    play(&mut us_game, &pads[..1500]);
    let mut jp_game = jp.create_game().unwrap();
    play(&mut jp_game, &pads[..1500]);
    let (us_state, jp_state) = (
        us_game.export_portable().unwrap(),
        jp_game.export_portable().unwrap(),
    );
    assert_eq!(us_state.source.version(), "us");
    assert!(jp_game.load_portable(&us_state).is_err());
    assert!(us_game.load_portable(&jp_state).is_err());
}

/// A synthetic JP Mupen state in BoB (level 9, area 1), at the JP addresses.
fn jp_mupen_state_in_bob() -> sm64_binds::mupen::MupenState {
    use sm64_binds::mupen::{JP_ROM_MD5, MupenFormat, MupenState};
    let mut rdram = vec![0u8; 0x80_0000];
    rdram[0x32CE98..0x32CE9A].copy_from_slice(&9i16.to_be_bytes()); // gCurrLevelNum
    rdram[0x33A75A..0x33A75C].copy_from_slice(&1i16.to_be_bytes()); // gCurrAreaIndex
    let mut st = MupenState::from_rdram(MupenFormat::Rr, &rdram);
    st.rom_md5 = JP_ROM_MD5.to_string();
    MupenState::from_bytes(&st.to_gzip_bytes()).unwrap()
}

#[test]
fn jp_mupen_states_are_read_at_jp_addresses_and_checked() {
    let st = jp_mupen_state_in_bob();
    assert_eq!(st.rom_version(), Some(RomVersion::Jp));
    assert_eq!((st.level(), st.area()), (Some(9), Some(1)));
    let generator = jp_or_skip!();
    let mut game = generator.create_game().unwrap();
    for _ in 0..10 {
        game.step_game(GamePad::default()).unwrap();
    }
    let before = game.save_state();
    let err = game.load_mupen_state(&st).unwrap_err().to_string();
    assert!(err.contains("level 9 area 1"), "{err}");
    assert_eq!(game.save_state(), before);
}

#[test]
fn a_jp_mupen_state_is_refused_by_a_us_game() {
    let Some(us) = generator(US_ROM) else {
        eprintln!("skipping: no US .z64 ROM at {US_ROM}");
        return;
    };
    let mut game = us.create_game().unwrap();
    let err = game
        .load_mupen_state(&jp_mupen_state_in_bob())
        .unwrap_err()
        .to_string();
    assert!(err.contains("jp ROM"), "{err}");
    assert!(
        game.warp_to_mupen_area(&jp_mupen_state_in_bob(), 10)
            .is_err()
    );
}

#[test]
fn a_mupen_state_of_an_unknown_rom_is_refused_by_a_jp_game() {
    let generator = jp_or_skip!();
    // A state of another ROM (a byte-swapped .n64 dump has another MD5): its
    // level and area would be read with the US tables, so neither loading it
    // nor warping to it is done in a JP game.
    let mut st = jp_mupen_state_in_bob();
    st.rom_md5 = "0123456789abcdef0123456789abcdef".to_string();
    assert_eq!(st.rom_version(), None);
    let mut game = generator.create_game().unwrap();
    for _ in 0..10 {
        game.step_game(GamePad::default()).unwrap();
    }
    let before = game.save_state();
    let err = game.load_mupen_state(&st).unwrap_err().to_string();
    assert!(err.contains("not the jp ROM"), "{err}");
    let err = game.warp_to_mupen_area(&st, 10).unwrap_err().to_string();
    assert!(err.contains("not the jp ROM"), "{err}");
    assert_eq!(game.save_state(), before);
}
