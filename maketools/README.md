# maketools

Packaging helpers used by the root `Makefile` to build the distributable WASM
payloads without shipping the ROM itself.

The distributed artifact is a WASM module zipped and then XOR'd against the
`.z64` ROM of its game version, US or JP (`WASM_ZIP_XOR/sm64*.{us,jp}.wasm.zip.xor`).
Combining it back with the ROM at runtime reconstructs the module, which keeps
the copyrighted bytes out of the repo. The Rust crate instead ships each
headless module zstd-compressed with its ROM as the dictionary
(`rust/pkg/*.wasm.zst`, `zstd_payload.py`), which is less than half the size.

| Script | Purpose |
| --- | --- |
| `zip.py` | Compresses a built WASM module into the single-entry ZIP the bindings expect. |
| `unzip.py` | Extracts that ZIP back to a `.wasm` file. |
| `xor.py` | XORs a file with a key file, producing (or reversing) the `.xor` payload. |
| `zstd_payload.py` | Compresses a headless module with zstd, against its ROM as the dictionary (`zstd-payload/`, a small Rust tool that also checks it decodes with ruzstd, as the crate does), for the Rust crate (`rust/pkg/*.wasm.zst`). |
| `precompile.py` | Compiles the headless module's code (its data stripped, functions named from the link map, optimised by `wasm-opt`) ahead of time with wasmer's LLVM backend (`precompile/`, needs LLVM 18), for the Rust crate's `precompiled` feature (`rust/pkg/*.wasmu`). |
| `tools.py` | The shared implementations plus their unit tests. |

## Tests

```
pytest maketools
```

The tests that recombine the shipped payload skip when no `baserom.us.z64` is
present at the repo root.
