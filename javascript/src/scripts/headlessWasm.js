// The headless build's WASM for the browser: the same payload as the Rust and
// Python packages (XORed with the ROM, zipped), decoded with the ROM the user
// gave and cached in IndexedDB next to the rendering build. Kept apart from
// fileUpload.js, and only imported by the worker, so the ~6 MB payload is
// downloaded only when a replay needs the headless catch-up.

import headlessXor from './sm64/pkg/sm64_headless.us.wasm.zip.xor.png';
import headlessXorJp from './sm64/pkg/sm64_headless.jp.wasm.zip.xor.png';
import { getFile, storeFile } from './fileUpload.js';
import { decodeHeadlessWasm } from './headlessDecode.js';
import { detectRomVersion } from './romVersion.js';

const PAYLOAD = { us: headlessXor, jp: headlessXorJp };

/** Decode a supplied ROM without storing it or reading the browser cache. */
export async function headlessWasmForRom(rom, version) {
    version ??= await detectRomVersion(rom);
    if (!version) throw new Error("expected a US or Japanese 1.0 .z64 ROM");
    const res = await fetch(PAYLOAD[version], { credentials: 'same-origin' });
    if (!res.ok) throw new Error(`HTTP error ${res.status} fetching the headless game`);
    return decodeHeadlessWasm(await res.arrayBuffer(), rom);
}

/**
 * The headless WASM's bytes (an ArrayBuffer), of the stored ROM's version
 * (US or JP). Needs the ROM stored (storeROM).
 */
export async function getHeadlessWASM() {
    const rom = await getFile('ROM');
    const version = (await detectRomVersion(rom)) ?? 'us';
    const NAME = `sm64_headless.${version}.wasm`;
    try {
        return await getFile(NAME);
    } catch {
        // not cached yet
    }
    const wasm = await headlessWasmForRom(rom, version);
    await storeFile(NAME, new Uint8Array(wasm));
    return wasm;
}
