//! The precompiled game (the `precompiled` feature, x86-64 Linux): the headless
//! WASM's code compiled ahead of time by wasmer's LLVM backend and shipped in
//! `pkg/`, loaded by an engine with no compiler. Made by `make sm64-build`
//! (`maketools/precompile.py`): the code, with its data stripped and named
//! from the link map, optimised by wasm-opt (which does the inlining wasmer's
//! LLVM backend cannot) and compiled for baseline x86-64.
//!
//! The artifact holds no data: a game's memory starts from the data segments
//! of the WASM decoded from the ROM, placed before `main_func`, and that WASM's
//! code must be the code the artifact was made from ([`load`]).

use anyhow::Result;
use wasmer::sys::NativeEngineExt;
use wasmer::{Engine, Module};

use super::wasm_module::BuildId;

/// wasmer's serialized modules, which only this exact wasmer version can
/// load, with the SHA-1 of the WASM code (the module without its data) each
/// was made from: the US build's, then the JP build's.
static ARTIFACTS: [(&[u8], &str); 2] = [
    (
        include_bytes!("../../pkg/sm64_headless.x86_64-linux.wasmu"),
        include_str!("../../pkg/sm64_headless.x86_64-linux.wasmu.sha1"),
    ),
    (
        include_bytes!("../../pkg/sm64_headless.jp.x86_64-linux.wasmu"),
        include_str!("../../pkg/sm64_headless.jp.x86_64-linux.wasmu.sha1"),
    ),
];

/// The precompiled module, or `None` if none was made from the code with
/// this [`BuildId`].
pub(crate) fn load(build_id: &BuildId) -> Result<Option<(Engine, Module)>> {
    let hex: String = build_id.iter().map(|b| format!("{b:02x}")).collect();
    let Some((artifact, _)) = ARTIFACTS.iter().find(|(_, sha1)| sha1.trim() == hex) else {
        return Ok(None);
    };
    let engine = Engine::headless();
    // SAFETY: the bytes are this crate's own artifact, written by
    // Module::serialize of the pinned wasmer version (maketools/precompile).
    let module = unsafe { Module::deserialize(&engine, *artifact) }?;
    Ok(Some((engine, module)))
}
