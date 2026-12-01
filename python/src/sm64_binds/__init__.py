"""Mario 64 running in WebAssembly, driven through the WASM exports."""

from .Sm64Game import (
    GAME_STATE_SIZE,
    GamePad,
    GameState,
    SM64Game,
    SM64GameGenerator,
    ROM_HASHES,
    check_hash,
    detect_rom_version,
    read_only_memory,
    rom_to_wasm_bytes,
    unzip_bytes,
    xor_bytes,
)
from . import buttons

__all__ = [
    "GAME_STATE_SIZE",
    "GamePad",
    "GameState",
    "SM64Game",
    "SM64GameGenerator",
    "ROM_HASHES",
    "buttons",
    "check_hash",
    "detect_rom_version",
    "read_only_memory",
    "rom_to_wasm_bytes",
    "unzip_bytes",
    "xor_bytes",
]