#!/usr/bin/env python3
"""Compresses a headless WASM against its ROM, for the Rust crate (rust/pkg/*.wasm.zst).

    python3 maketools/zstd_payload.py <headless wasm> <rom> <us|jp> <out.wasm.zst>

A zstd frame whose dictionary is the ROM (behind a small dictionary header,
which the file carries): see maketools/zstd-payload/src/main.rs. Needs cargo.
"""

import os
import subprocess
import sys

from tools import check_argc

HERE = os.path.dirname(os.path.abspath(__file__))
CRATE = os.path.join(HERE, "zstd-payload")
# The dictionary ids the crate expects (rust/src/sm64/payload.rs).
DICT_IDS = {"us": 1, "jp": 2}

if __name__ == "__main__":
    check_argc(sys.argv, 5, "<headless wasm> <rom> <us|jp> <out.wasm.zst>")
    wasm, rom, version, out = sys.argv[1:]
    if version not in DICT_IDS:
        sys.exit(f"version must be us or jp, not {version}")
    subprocess.run(["cargo", "build", "--release", "-q"], cwd=CRATE, check=True)
    tool = os.path.join(CRATE, "target", "release", "sm64-zstd-payload")
    subprocess.run([tool, wasm, rom, str(DICT_IDS[version]), out], check=True)
