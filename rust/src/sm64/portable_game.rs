//! [`SM64Game`] and portable states: exporting the headless game's state in a
//! form the rendering build loads too, and loading one from either build.

use anyhow::{Error, Result};
use wasmer::TypedFunction;

use super::portable::{self, Build, Portable};
use super::{RomVersion, SM64Game};

/// What [`SM64Game::load_portable`] did.
#[derive(Debug, Clone, Default)]
pub struct PortableLoadReport {
    /// Blocks the state needed, of which this many reused the game's own.
    pub blocks: usize,
    pub reused: usize,
    /// Bytes written.
    pub bytes: usize,
    /// Pointers the state had that this build has no equivalent of (set to
    /// null): zero for states from a build of the same sources.
    pub untranslated: u32,
    /// Bytes of ghosts (copies of freed memory that stale pointers read) allocated and
    /// never freed by this load.
    pub ghost_bytes: usize,
}

impl SM64Game {
    /// Which portable [`Build`] this game is: the headless build of its version.
    pub fn portable_build(&self) -> Build {
        match self.version {
            RomVersion::Us => Build::Headless,
            RomVersion::Jp => Build::HeadlessJp,
        }
    }

    /// This game's state in portable form: what [`SM64Game::load_portable`]
    /// of any build of the same game version loads, so the game goes on
    /// identically.
    pub fn export_portable(&self) -> Result<Portable> {
        let build = self.portable_build();
        self.with_memory(|m| portable::export(m, build))
            .map_err(Error::msg)
    }

    /// Makes this game the one `state` was exported from, by either build of
    /// this game's version (a state of the other version is refused).
    ///
    /// The game's variables are overwritten, and its heap blocks are reused
    /// (or, for the ones that do not fit, allocated with the game's `malloc`)
    /// to hold the state's. Display lists, audio output and the like are not
    /// part of a state: the next frame rebuilds them.
    pub fn load_portable(&mut self, state: &Portable) -> Result<PortableLoadReport> {
        let build = self.portable_build();
        let old = self
            .with_memory(|m| portable::game_blocks(m, build))
            .map_err(Error::msg)?;
        let addrs = state.place(&old);
        self.load_portable_at(state, addrs)
    }

    /// [`SM64Game::load_portable`] with the blocks' addresses given (0 to
    /// have one allocated): for tests.
    #[doc(hidden)]
    pub fn load_portable_at(
        &mut self,
        state: &Portable,
        mut addrs: Vec<u32>,
    ) -> Result<PortableLoadReport> {
        let build = self.portable_build();
        if state.source.version() != build.version() {
            return Err(Error::msg(format!(
                "the portable state is from the {} game, this game is {}",
                state.source.version(),
                build.version()
            )));
        }
        let sizes = state.chunk_sizes();
        let reused = addrs.iter().filter(|&&a| a != 0).count();
        for (i, a) in addrs.iter_mut().enumerate() {
            if *a == 0 {
                let (store, exports) = self.parts_mut();
                let malloc: TypedFunction<i32, i32> = exports
                    .instance
                    .exports
                    .get_typed_function(store, "malloc")?;
                *a = malloc.call(store, sizes[i] as i32)? as u32;
                if *a == 0 {
                    return Err(Error::msg("malloc failed while loading a portable state"));
                }
            }
        }
        let (patches, bad) = state.patches(build, &addrs).map_err(Error::msg)?;
        if bad > 0 && std::env::var("SM64_PORTABLE_DEBUG").is_ok() {
            eprintln!(
                "untranslatable pointers: {:?}",
                state.untranslatable(build, &addrs)
            );
        }
        let [gen_at, count_at] = Portable::geo_cache_of(build);
        let (ptr, size) = self.mem_mut();
        let mut bytes = 0;
        for (a, data) in &patches {
            let end = *a as usize + data.len();
            if end > size {
                return Err(Error::msg(format!("patch at {a:#x} is outside memory")));
            }
            // SAFETY: in bounds, and `data` is a separate allocation.
            unsafe {
                std::ptr::copy_nonoverlapping(data.as_ptr(), ptr.add(*a as usize), data.len())
            };
            bytes += data.len();
        }
        // The render walk's cache holds nodes of the old state: invalidate it.
        // SAFETY: the cache's two words are inside the headless build's memory.
        unsafe {
            let gen_p = ptr.add(gen_at as usize) as *mut u32;
            gen_p.write_unaligned(gen_p.read_unaligned().wrapping_add(1));
            (ptr.add(count_at as usize) as *mut u32).write_unaligned(0);
        }
        Ok(PortableLoadReport {
            blocks: addrs.len(),
            reused,
            bytes,
            untranslated: bad,
            ghost_bytes: state.ghost_bytes(),
        })
    }
}
