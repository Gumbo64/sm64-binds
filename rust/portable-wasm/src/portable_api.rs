use super::{fail, portable, st};
use portable::{Build, Patch, Portable};

#[derive(Default)]
pub(super) struct State {
    pub(super) out: Vec<u8>,
    pub(super) err: String,
    state: Option<Portable>,
    addrs: Vec<u32>,
    need: Vec<usize>,
    stale: Vec<u32>,
    patches: Vec<Patch>,
    bad: u32,
    ghost_bytes: usize,
}

fn build(b: u32) -> Build {
    // Any other number is the US rendering build, as before JP builds existed.
    Build::from_code(b).unwrap_or(Build::Visual)
}

/// Constants: 0 the allocator state's address in `build`, 1 where constant
/// data ends in `build`, 2 the visual build's texture cache address, 3 its
/// size, 4 and 5 the headless render walk cache's generation and count
/// addresses, 6 and 7 the visual build's renderer state's address and size
/// (2 to 7 of `build`'s game version).
#[unsafe(no_mangle)]
pub extern "C" fn p_const(what: u32, b: u32) -> u32 {
    let b = build(b);
    match what {
        0 => Portable::gm(b),
        1 => Portable::data_start(b),
        2 => Portable::texture_cache_of(b).0,
        3 => Portable::texture_cache_of(b).1,
        4 => Portable::geo_cache_of(b)[0],
        5 => Portable::geo_cache_of(b)[1],
        6 => Portable::renderer_of(b).0,
        7 => Portable::renderer_of(b).1,
        _ => 0,
    }
}

/// The 40 hex digits of the build id (the SHA-1 of the WASM's code) the
/// tables are for, per build.
#[unsafe(no_mangle)]
pub extern "C" fn p_build_id(b: u32) -> *const u8 {
    build(b).build_id().as_ptr()
}

/// Exports the state of the game whose memory is at `mem`, as portable bytes
/// (`p_result_ptr`/`p_result_len`).
#[unsafe(no_mangle)]
pub extern "C" fn p_export(mem: *const u8, len: usize, b: u32) -> i32 {
    // SAFETY: the caller gives `len` readable bytes.
    let m = unsafe { std::slice::from_raw_parts(mem, len) };
    match portable::export(m, build(b)) {
        Ok(p) => {
            let s = st();
            s.out = p.to_bytes();
            let _ = s.state.take();
            s.out.len() as i32
        }
        Err(e) => fail(e),
    }
}

/// Like `p_export`, but the result (`p_result_ptr`) is [`Portable::digest`]:
/// the number of variables times 8 bytes.
#[unsafe(no_mangle)]
pub extern "C" fn p_digest(mem: *const u8, len: usize, b: u32) -> i32 {
    // SAFETY: the caller gives `len` readable bytes.
    let m = unsafe { std::slice::from_raw_parts(mem, len) };
    match portable::export(m, build(b)) {
        Ok(p) => {
            let s = st();
            s.out = p.digest().iter().flat_map(|d| d.to_le_bytes()).collect();
            s.out.len() as i32
        }
        Err(e) => fail(e),
    }
}

/// Starts loading portable bytes into the `target` build, whose memory is at
/// `mem`. Returns how many blocks the caller has to allocate in the target
/// (`p_need_size`, then `p_set_alloc`).
#[unsafe(no_mangle)]
pub extern "C" fn p_load_begin(
    state: *const u8,
    slen: usize,
    mem: *const u8,
    mlen: usize,
    target: u32,
) -> i32 {
    // SAFETY: the caller gives readable bytes.
    let (sb, m) = unsafe {
        (
            std::slice::from_raw_parts(state, slen),
            std::slice::from_raw_parts(mem, mlen),
        )
    };
    let p = match Portable::from_bytes(sb) {
        Ok(p) => p,
        Err(e) => return fail(e),
    };
    let t = build(target);
    if p.source.version() != t.version() {
        return fail(format!(
            "the state is from the {} game, the target is the {} game",
            p.source.version(),
            t.version()
        ));
    }
    let old = match portable::game_blocks(m, t) {
        Ok(o) => o,
        Err(e) => return fail(e),
    };
    let s = st();
    s.addrs = p.place(&old);
    s.need = (0..s.addrs.len()).filter(|&i| s.addrs[i] == 0).collect();
    s.stale = portable::display_list_blocks(m, t).unwrap_or_default();
    s.ghost_bytes = p.ghost_bytes();
    s.state = Some(p);
    s.need.len() as i32
}

/// How many bytes of ghosts the state being loaded has (allocated, never freed).
#[unsafe(no_mangle)]
pub extern "C" fn p_ghost_bytes() -> usize {
    st().ghost_bytes
}

#[unsafe(no_mangle)]
pub extern "C" fn p_need_size(i: usize) -> u32 {
    let s = st();
    s.state
        .as_ref()
        .map(|p| p.chunk_sizes()[s.need[i]])
        .unwrap_or(0)
}

#[unsafe(no_mangle)]
pub extern "C" fn p_set_alloc(i: usize, addr: u32) {
    let s = st();
    let at = s.need[i];
    s.addrs[at] = addr;
}

/// The blocks of the target's display list pool, to free (they are dropped
/// from the pool by the load).
#[unsafe(no_mangle)]
pub extern "C" fn p_stale_count() -> usize {
    st().stale.len()
}
#[unsafe(no_mangle)]
pub extern "C" fn p_stale(i: usize) -> u32 {
    st().stale[i]
}

/// Computes what to write into the target's memory; returns the number of
/// patches (`p_patch_addr`, `p_patch_ptr`, `p_patch_len`).
#[unsafe(no_mangle)]
pub extern "C" fn p_load_finish(target: u32) -> i32 {
    let s = st();
    let Some(p) = s.state.take() else {
        return fail("no state is being loaded".into());
    };
    match p.patches(build(target), &s.addrs) {
        Ok((patches, bad)) => {
            s.bad = bad;
            s.patches = patches;
            s.patches.len() as i32
        }
        Err(e) => fail(e),
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn p_untranslated() -> u32 {
    st().bad
}
#[unsafe(no_mangle)]
pub extern "C" fn p_patch_addr(i: usize) -> u32 {
    st().patches[i].0
}
#[unsafe(no_mangle)]
pub extern "C" fn p_patch_ptr(i: usize) -> *const u8 {
    st().patches[i].1.as_ptr()
}
#[unsafe(no_mangle)]
pub extern "C" fn p_patch_len(i: usize) -> usize {
    st().patches[i].1.len()
}
#[unsafe(no_mangle)]
pub extern "C" fn p_clear() {
    let s = st();
    s.patches = Vec::new();
    s.out = Vec::new();
    s.state = None;
}
