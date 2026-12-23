# sm64-binds

Interfaces for Mario 64 in Rust, Python and JavaScript, all running the same
WebAssembly build of [sm64-port](https://github.com/sm64-port/sm64-port) through
a WASM runtime.

Two versions of the game are supported, each its own build of the decomp
(`VERSION=us` and `VERSION=jp`), so each has the real physics and behaviour of
that release:

| Version | ROM (`.z64`, 8.00 MB) | SHA-1 |
| --- | --- | --- |
| US | Super Mario 64 (USA) | `9bef1128717f958171a4afac3ed78ee2bb4e86ce` |
| JP | Super Mario 64 (Japan), 1.0 | `8a20a5c83d6ceb0f0506cfc9fa20d8f438cafe51` |

Give any binding either ROM: it tells them apart by SHA-1 and loads the
matching build, and `get_version()` says which one a game is (`"us"` or
`"jp"`; `RomVersion::Us`/`RomVersion::Jp` in Rust). Any other file is refused.

To avoid shipping copyrighted ROM data, the game is never distributed whole:
each build needs its ROM to be recombined. The Python and JavaScript packages
ship it XOR'd against the ROM; the Rust crate ships it zstd-compressed with the
ROM as the dictionary (smaller, so both versions fit in one crate).

| Binding | Package | Notes |
| --- | --- | --- |
| Rust | [crates.io/crates/sm64-binds](https://crates.io/crates/sm64-binds) | Most actively maintained. |
| Python | [pypi.org/project/sm64-binds](https://pypi.org/project/sm64-binds) | |
| JavaScript | [npmjs.com/package/sm64-binds-frontend](https://www.npmjs.com/package/sm64-binds-frontend) | Browser frontend, see `js_example/`. |

## Layout

| Path | Contents |
| --- | --- |
| `rust/` | The Rust crate. `src/lib.rs` is the API, `tests/` runs the game. |
| `python/` | The Python package. |
| `javascript/` | The npm package, `sm64-binds-frontend`. |
| `js_example/` | A Vite + React app consuming the npm package. |
| `maketools/` | Scripts that build and package the distributable WASM. |
| `scripts/` | Release helpers: version reporting and artifact checks. |
| `docs/` | Format and design notes: Mupen64 states (`mupen64-st.md`), portable states (a reader's guide to the translator, [`PORTABLE.md`](docs/PORTABLE.md); design notes and measurements, `portable-state.md`). |
| `rust/benchmark/` | Timing programs; see `rust/benchmark/README.md`. |
| `WASM_ZIP_XOR/` | The distributable XOR'd payloads. |
| `sm64-port/` | Vendored sm64-port checkout, only needed to rebuild the WASM. |

## Usage

Rust:

```rust
use sm64_binds::{GamePad, SM64GameGenerator, buttons};

let generator = SM64GameGenerator::new(std::fs::read("baserom.us.z64")?)?;
let mut game = generator.create_game()?;

let mut pad = GamePad::default();
pad.button = buttons::A_BUTTON;
game.step_game(pad)?;

let state = game.get_game_state()?;
println!("{state}");           // numStars, position, levelNum, lives, health, ...
println!("stars: {}", state.num_stars);
println!("{}", game.get_version()); // "us" or "jp", from the ROM
```

Python:

```python
from sm64_binds import GamePad, SM64GameGenerator, buttons

generator = SM64GameGenerator.from_file("baserom.us.z64")
game = generator.create_game()

pad = GamePad(buttons.A_BUTTON, 0, 0)
game.step_game(pad)

state = game.get_game_state()
print(state)
print(game.get_version())  # "us" or "jp"
```

JavaScript (the browser; the replay player takes the same stored ROM):

```js
import { detectRomVersion, storeROM, Sm64VisualEngine } from 'sm64-binds-frontend';

await detectRomVersion(romBytes);           // 'us' | 'jp' | null
await storeROM(romBytes);                   // returns the version it stored
const engine = await Sm64VisualEngine.create(canvas);
engine.get_version();                       // 'us' | 'jp'
```

Clone a game to branch off from the same state:

```python
clone = generator.copy(game)
```

Load a Mupen64 savestate (Mupen64-rr(-lua) or Mupen64Plus `.st`, of the US or
the JP ROM) into a game of the same version that is in a level (Rust only; see
`docs/mupen64-st.md`):

```rust
let st = sm64_binds::mupen::MupenState::from_file("bob.st")?;
game.warp_to_mupen_area(&st, 600)?; // if the game is in another area
println!("{}", game.load_mupen_state(&st)?);
```

Save a state in the headless build and load it in the browser's rendering build, or the
other way round (portable states; how the translator works: [`docs/PORTABLE.md`](docs/PORTABLE.md), design notes: `docs/portable-state.md`). A state loads into
either build of its own game version, not into the other version's:

```rust
let bytes = game.export_portable()?.to_bytes();
```

```js
engine.load_portable_state(bytes);                 // Sm64VisualEngine, from either build
const portable = engine.export_portable_state();   // loads in Rust: game.load_portable(&Portable::from_bytes(..)?)
const snapshot = engine.save_state();              // the build's own raw snapshot, for seeking
```

## Building the WASM

With a ROM at the repo root (`baserom.us.z64`, `baserom.jp.z64`):

```
make sm64-build                 # the US game
make sm64-build VERSION=jp      # the JP game
make portable VERSION=jp        # its portable state tables (then the translator)
```

If emscripten (`emcc`) is on `PATH` this rebuilds `sm64-port` (in
`build/<version>_web` and `build/<version>_web_headless`) and regenerates
`WASM_ZIP_XOR/`, the Rust payload (`rust/pkg/*.wasm.zst`) and, with LLVM 18,
the precompiled module. Otherwise it recombines the existing payloads with your
ROM, which is enough to run every binding.

The devcontainer (`.devcontainer/`) provisions emscripten, wasm-pack,
wasm-bindgen and binaryen.

## Tests

```
make test
```

Runs the Rust, Python, JavaScript and maketools suites. Each one is also
runnable on its own:

```
make test-rust          # cargo test, in rust/
make test-python        # pytest, in python/
make test-javascript    # node --test, in javascript/
make test-maketools     # pytest, in maketools/
make portable           # regenerate the portable state tables and translator after rebuilding the game
make lint               # clippy, rustfmt and eslint
```

Tests that boot the game need a ROM. Point `SM64_BINDS_ROM` at it if it is not
at the repo root; otherwise those tests skip instead of failing, so the suite
passes on a checkout without the copyrighted file.

## Releasing

Rust, Python and JavaScript all ship from this repo, one tag at a time:

```
make versions                 # see where each package stands
python scripts/bump_versions.py 1.0.25
```

Then commit, tag `v1.0.25`, and push the tag; GitHub Actions builds and
publishes all three. See `RELEASING.md` for the one-time token setup and the
release checklist.

## Benchmarks

```
make bench           # Rust: stepping, save states, instantiation
make bench-python    # Python: the same paths

# Or individually, from rust/:
cargo bench --bench hot_paths -- ../baserom.us.z64
cargo bench --bench diagnostics -- ../baserom.us.z64
```

Both language harnesses share one measurement contract (`rust/benchmark/harness.rs`,
mirrored by `python/benchs/harness.py`): load and instantiation costs, stepping
through a scripted input, per-call overhead, and the save-state copy paths,
each with per-unit times, throughput and derived rows for per-frame figures.
Save-state copying is a single `memcpy` instead of the runtime's chunked
accessors, and `step_game` is unchanged because it is bounded by the emulated
game logic rather than by the binding — an empty WASM call through the same API
costs ~30 ns against a ~200 µs frame.