//! Native game adapter for the shared Mupen loader.
use super::SM64Game;
use super::mupen::{
    MupenLoadReport, MupenState,
    load::{self, WarpStep},
};
use anyhow::Result;

impl SM64Game {
    /// Loads the game state of a Mupen64 savestate into this game, which
    /// must be the same game version as the state's ROM (US or JP).
    ///
    /// This game must already be in the state's level and area (play or
    /// replay to it first): the level's geometry, collision and spawn lists
    /// stay this game's own, and everything that changes while playing is
    /// copied over (Mario, objects, camera, save file, HUD, timers, RNG, ...).
    /// Fails, without changing anything, if the state is from another level
    /// or area, is from the other game version, or this game is not the
    /// build the tables were made for.
    /// [`MupenLoadReport`] says what could not be translated.
    pub fn load_mupen_state(&mut self, st: &MupenState) -> Result<MupenLoadReport> {
        let id: String = self.build_id.iter().map(|b| format!("{b:02x}")).collect();
        let version = self.get_version();
        let read_only = self.read_only_memory();
        let (ptr, len) = self.mem_mut();
        // SAFETY: linear memory is exclusively borrowed for the duration of the load.
        let mem = unsafe { std::slice::from_raw_parts_mut(ptr, len) };
        load::apply(st, version, &id, read_only, mem)
    }

    /// Brings this game to the level and area of `st`, so that
    /// [`crate::SM64Game::load_mupen_state`] can load it, by starting the warp the
    /// game itself would use (a level change to one of the area's warp
    /// nodes, as a checkpoint so no act select interrupts it) and playing
    /// with no input until the area has loaded. The game must be playing a
    /// level (past the file select); if it is in the middle of a transition
    /// (a fade, an area change) it plays on with no input until that ends.
    /// Returns the frames played: 0 if the game was already there.
    pub fn warp_to_mupen_area(&mut self, st: &MupenState, max_frames: u32) -> Result<u32> {
        load::check_mupen_rom(self.get_version(), st)?;
        let mut warp = load::Warp::default();
        loop {
            let step = self.with_memory(|m| warp.next(st, load::status(st, m), max_frames))?;
            match step {
                WarpStep::Done(frames) => return Ok(frames),
                WarpStep::Start(writes) => {
                    let (ptr, len) = self.mem_mut();
                    // SAFETY: as in load_mupen_state.
                    let mem = unsafe { std::slice::from_raw_parts_mut(ptr, len) };
                    for (addr, bytes) in writes {
                        let start = addr as usize;
                        mem[start..start + bytes.len()].copy_from_slice(&bytes);
                    }
                }
                WarpStep::Wait => (),
            }
            self.step_game(crate::GamePad::default())?;
        }
    }
}
