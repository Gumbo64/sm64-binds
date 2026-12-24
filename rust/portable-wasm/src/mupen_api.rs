//! Lazy sibling of the portable translator. JS owns the game and steps it;
//! the same Rust state machine as the native game decides when/how to warp.
use super::mupen::{
    MupenFormat, MupenState,
    load::{self, Warp, WarpStep},
};
use super::{fail, st};

#[derive(Default)]
pub(super) struct State {
    pub(super) out: Vec<u8>,
    pub(super) err: String,
    parsed: Option<MupenState>,
    warp: Warp,
}

#[unsafe(no_mangle)]
pub extern "C" fn p_clear() {
    *st() = State::default();
}

/// Metadata words, followed by the ROM MD5 as stored in the file.
#[unsafe(no_mangle)]
pub extern "C" fn m_parse(ptr: *const u8, len: usize) -> i32 {
    // SAFETY: JS supplies len bytes allocated by p_alloc.
    let bytes = unsafe { std::slice::from_raw_parts(ptr, len) };
    let m = match MupenState::from_bytes(bytes) {
        Ok(m) => m,
        Err(e) => return fail(e.to_string()),
    };
    let mario = m.tables().var("gMarioStates").unwrap().n64;
    let words = [
        matches!(m.format, MupenFormat::Mupen64Plus { .. }) as i32,
        m.rom_version().map_or(-1, |v| v as i32),
        m.level().unwrap() as i32,
        m.area().unwrap() as i32,
        m.s16(mario + 0xaa).unwrap() as i32,
        m.s16(mario + 0xa8).unwrap() as i32,
    ];
    let s = st();
    s.out = words.into_iter().flat_map(i32::to_le_bytes).collect();
    s.out.extend_from_slice(m.rom_md5.as_bytes());
    s.parsed = Some(m);
    0
}

/// Validate the actual engine's code ID before any warp writes.
#[unsafe(no_mangle)]
pub extern "C" fn m_prepare(id: *const u8) -> i32 {
    let s = st();
    let m = s.parsed.as_ref().unwrap();
    // SAFETY: JS supplies the 40 ASCII bytes of the game's build ID.
    if m.tables().build_id.as_bytes() != unsafe { std::slice::from_raw_parts(id, 40) } {
        return fail("Mupen tables do not match this headless build".into());
    }
    s.out = load::status_addresses(m)
        .into_iter()
        .flat_map(u32::to_le_bytes)
        .collect();
    0
}

/// 0: arrived, 1: play a neutral frame after applying any returned patches.
#[unsafe(no_mangle)]
pub extern "C" fn m_warp(l: u32, a: u32, mode: u32, action: u32, transition: u32) -> i32 {
    let s = st();
    s.out.clear();
    match s.warp.next(
        s.parsed.as_ref().unwrap(),
        [l, a, mode, action, transition],
        600,
    ) {
        Ok(WarpStep::Done(_)) => 0,
        Ok(WarpStep::Wait) => 1,
        Ok(WarpStep::Start(writes)) => {
            for (addr, bytes) in writes {
                s.out.extend_from_slice(&addr.to_le_bytes());
                s.out.push(bytes.len() as u8);
                s.out.extend(bytes);
            }
            1
        }
        Err(e) => fail(e.to_string()),
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn m_apply(ptr: *mut u8, len: usize, data_start: usize) -> i32 {
    // SAFETY: JS copied the game's memory into a separate p_alloc buffer.
    let mem = unsafe { std::slice::from_raw_parts_mut(ptr, len) };
    let m = st().parsed.as_ref().unwrap();
    let Some(version) = m.rom_version() else {
        return fail("unsupported ROM".into());
    };
    match load::apply(m, version, m.tables().build_id, 0x10000..data_start, mem) {
        Ok(_) => 0,
        Err(e) => fail(e.to_string()),
    }
}
