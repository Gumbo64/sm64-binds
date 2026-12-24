//! The portable save state translator, as a WASM module for the browser
//! (`javascript/src/scripts/sm64/portable.js` loads it). It has no imports.
//!
//! The caller copies a game's memory into this module's memory
//! (`p_alloc` + a copy), calls an entry point, and reads the result back.
//! Calls return 0 or a count on success and -1 on failure, with the message
//! at `p_error_ptr`/`p_error_len`. `build` is 0 for the headless build and 1
//! for the rendering one of the US game, 2 and 3 for those of the Japanese
//! game.

#[path = "../../src/sm64/portable/mod.rs"]
#[allow(dead_code, unused_imports)]
mod portable;

#[cfg(feature = "mupen")]
use mupen_api::State;
#[cfg(not(feature = "mupen"))]
use portable_api::State;

static mut STATE: Option<State> = None;

#[allow(static_mut_refs)]
fn st() -> &'static mut State {
    // SAFETY: the module is single threaded.
    unsafe { STATE.get_or_insert_with(State::default) }
}

fn fail(e: String) -> i32 {
    st().err = e;
    -1
}

/// Allocates `n` bytes for the caller to fill.
#[unsafe(no_mangle)]
pub extern "C" fn p_alloc(n: usize) -> *mut u8 {
    let mut v = Vec::<u8>::with_capacity(n.max(1));
    let p = v.as_mut_ptr();
    std::mem::forget(v);
    p
}

#[unsafe(no_mangle)]
pub extern "C" fn p_free(p: *mut u8, n: usize) {
    // SAFETY: `p` came from `p_alloc(n)`.
    unsafe { drop(Vec::from_raw_parts(p, 0, n.max(1))) };
}

#[unsafe(no_mangle)]
pub extern "C" fn p_error_ptr() -> *const u8 {
    st().err.as_ptr()
}
#[unsafe(no_mangle)]
pub extern "C" fn p_error_len() -> usize {
    st().err.len()
}
#[unsafe(no_mangle)]
pub extern "C" fn p_result_ptr() -> *const u8 {
    st().out.as_ptr()
}
#[unsafe(no_mangle)]
pub extern "C" fn p_result_len() -> usize {
    st().out.len()
}

#[cfg(not(feature = "mupen"))]
mod portable_api;

#[cfg(feature = "mupen")]
#[path = "../../src/sm64/rom.rs"]
mod rom;
#[cfg(feature = "mupen")]
use rom::RomVersion;
#[cfg(feature = "mupen")]
#[path = "../../src/sm64/mupen/mod.rs"]
#[allow(dead_code, unused_imports)]
mod mupen;
#[cfg(feature = "mupen")]
mod mupen_api;
