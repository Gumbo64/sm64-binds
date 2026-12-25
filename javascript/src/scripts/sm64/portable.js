// Portable save states in the browser.
//
// The headless build (what Rust, Python and the nodes run) and the rendering
// build (what Sm64VisualEngine runs) lay their memory out differently, so a
// state from one cannot be loaded as bytes in the other. A *portable* state
// (format "SM64PORT", see docs/portable-state.md) holds the game's variables
// and malloc blocks with every pointer made build-neutral. The translation is
// the Rust code in rust/src/sm64/portable, compiled to a small WASM module
// (rust/portable-wasm, shipped as pkg/portable_wasm.js).

import { PORTABLE_WASM_BASE64 } from "./pkg/portable_wasm.js";

// The builds, as the translator numbers them: the headless and the rendering
// build of the US game, then of the Japanese 1.0 game. A state loads into
// either build of its own game version.
export const BUILD_HEADLESS = 0;
export const BUILD_VISUAL = 1;
export const BUILD_HEADLESS_JP = 2;
export const BUILD_VISUAL_JP = 3;

/** The headless build of game version `version` ('us' | 'jp'). */
export function headlessBuild(version) {
    return version === 'jp' ? BUILD_HEADLESS_JP : BUILD_HEADLESS;
}

/** The rendering build of game version `version` ('us' | 'jp'). */
export function visualBuild(version) {
    return version === 'jp' ? BUILD_VISUAL_JP : BUILD_VISUAL;
}

/** The game version ('us' | 'jp') of a build. */
export function buildVersion(build) {
    return build >= BUILD_HEADLESS_JP ? 'jp' : 'us';
}

const MAGIC = "SM64PORT";

function base64ToBytes(b64) {
    if (typeof atob === "function") {
        const s = atob(b64);
        const out = new Uint8Array(s.length);
        for (let i = 0; i < s.length; i++) out[i] = s.charCodeAt(i);
        return out;
    }
    return new Uint8Array(Buffer.from(b64, "base64"));
}

let translatorPromise = null;
let mupenPromise = null;

// Keep the N64 symbol tables and decompressors out of ordinary replay loads.
// Parsing through applying is synchronous after the await: no two callers can
// interleave operations on the module's scratch state.
async function withMupen(input, use) {
    mupenPromise ??= import("./pkg/mupen_wasm.js")
        .then(({ MUPEN_WASM_BASE64 }) => WebAssembly.instantiate(base64ToBytes(MUPEN_WASM_BASE64), {}))
        .then(({ instance }) => new PortableTranslator(instance));
    const t = await mupenPromise;
    const x = t.x;
    const bytes = input instanceof ArrayBuffer ? new Uint8Array(input) : input;
    if (!(bytes instanceof Uint8Array)) throw new TypeError("expected savestate bytes");
    const ptr = t._put(bytes);
    try {
        if (x.m_parse(ptr, bytes.length) < 0) throw t._error();
        const start = x.p_result_ptr();
        const v = new DataView(x.memory.buffer, start);
        const info = {
            format: v.getInt32(0, true) ? "mupen64plus" : "mupen64-rr",
            version: ["us", "jp"][v.getInt32(4, true)] ?? null,
            romMd5: new TextDecoder().decode(t._mem().subarray(start + 24, start + x.p_result_len())),
            level: v.getInt32(8, true),
            area: v.getInt32(12, true),
            stars: v.getInt32(16, true),
            coins: v.getInt32(20, true),
        };
        return use(info, t);
    } finally {
        x.p_free(ptr, bytes.length);
        x.p_clear();
    }
}

/** Inspect a raw, gzip or LZ4 Mupen .st without a ROM. Unknown ROMs have version null. */
export function mupenInfo(bytes) {
    return withMupen(bytes, (info) => info);
}

/** Fully parse the file; gzip/LZ4 magic alone does not identify a savestate. */
export async function isMupenStateBytes(bytes) {
    try {
        await mupenInfo(bytes);
        return true;
    } catch {
        return false;
    }
}

function warpToState(engine, t) {
    const x = t.x;
    const view = new DataView(x.memory.buffer, x.p_result_ptr());
    const addresses = Array.from({ length: 5 }, (_, i) => view.getUint32(i * 4, true));
    // A deterministic new file, through the intro into the castle grounds.
    engine.restart();
    for (let i = 0; i < 1600; i++) engine.x.step_game(i % 2 ? 0 : i < 300 ? 0x1000 : 0x8000, 0, 0);
    for (;;) {
        const game = new DataView(engine.memory.buffer);
        const step = x.m_warp(...addresses.map((a) => game.getUint32(a, true)));
        if (step < 0) throw t._error();
        if (!step) return;
        const out = new DataView(x.memory.buffer, x.p_result_ptr(), x.p_result_len());
        for (let i = 0; i < out.byteLength;) {
            const addr = out.getUint32(i, true);
            const len = out.getUint8(i + 4);
            i += 5;
            new Uint8Array(game.buffer, addr, len).set(new Uint8Array(out.buffer, out.byteOffset + i, len));
            i += len;
        }
        engine.x.step_game(0, 0, 0);
    }
}

/** Headless adapter. Never step after translation: the next poll belongs to the movie. */
export function loadMupenState(engine, bytes, { warp = true } = {}) {
    return withMupen(bytes, (info, t) => {
        if (!info.version) throw new Error(`unsupported ROM MD5 ${info.romMd5}`);
        if (engine.version !== info.version) throw new Error(`state is ${info.version}, game is ${engine.version}`);
        const x = t.x;
        if (!/^[a-f0-9]{40}$/.test(engine.codeId)) throw new Error("invalid headless build ID");
        const id = t._put(new TextEncoder().encode(engine.codeId));
        const ready = x.m_prepare(id);
        x.p_free(id, 40);
        if (ready < 0) throw t._error();
        if (warp) warpToState(engine, t);
        const len = engine.translator.memoryLength(engine.memory.buffer, engine.build);
        const game = new Uint8Array(engine.memory.buffer, 0, len);
        const mem = t._put(game);
        try {
            const { dataStart } = engine.translator.constants(engine.build);
            if (x.m_apply(mem, len, dataStart) < 0) throw t._error();
            game.set(t._mem().subarray(mem, mem + len));
            // warpToState() enters the target level with an active WARP_TRANSITION_FADE_FROM_STAR
            // wipe; gWarpTransition is in NO_COPY, so clear the synthetic warp fade unless active.
            if (warp) {
                const tr = engine.build === BUILD_HEADLESS_JP
                    ? [0xa9e480, 0xb501fd, 0xb50202]
                    : engine.build === BUILD_HEADLESS
                        ? [0xb09740, 0xbbd4bd, 0xbbd4c2]
                        : null;
                if (tr && tr[2] + 4 <= game.length) {
                    game[tr[0]] = 0; // gWarpTransition.isActive = FALSE
                    game[tr[0] + 3] = 0; // gWarpTransition.pauseRendering = FALSE
                    game.fill(0, tr[1], tr[1] + 4); // sTransitionColorFadeCount
                    game.fill(0, tr[2], tr[2] + 4); // sTransitionTextureFadeCount
                }
            }
            return info;
        } finally {
            x.p_free(mem, len);
        }
    });
}

/** The translator WASM: exports a game's state as a portable one, and works out
 *  what loading a portable state into a game's memory has to write. */
export class PortableTranslator {
    constructor(instance) {
        this.x = instance.exports;
    }

    /** Loads the module once. */
    static load() {
        translatorPromise ??= WebAssembly.instantiate(base64ToBytes(PORTABLE_WASM_BASE64), {}).then(
            (r) => new PortableTranslator(r.instance),
        );
        return translatorPromise;
    }

    _mem() {
        return new Uint8Array(this.x.memory.buffer);
    }

    _put(bytes) {
        const ptr = this.x.p_alloc(bytes.length);
        this._mem().set(bytes, ptr); // after p_alloc: it may have grown the memory
        return ptr;
    }

    _error() {
        const e = new TextDecoder().decode(this._mem().subarray(this.x.p_error_ptr(), this.x.p_error_ptr() + this.x.p_error_len()));
        return new Error(e);
    }

    /** The build's constants: the allocator state's address (`gm`), where its
     *  constant data ends (`dataStart`), the rendering build's texture cache, its
     *  renderer state (`renderer`, `rendererSize`: what a load keeps), and the
     *  headless build's render walk cache (of the build's game version). */
    constants(build) {
        const x = this.x;
        return {
            gm: x.p_const(0, build),
            dataStart: x.p_const(1, build),
            textureCache: x.p_const(2, build),
            textureCacheSize: x.p_const(3, build),
            geoCacheGeneration: x.p_const(4, build),
            geoCacheCount: x.p_const(5, build),
            renderer: x.p_const(6, build),
            rendererSize: x.p_const(7, build),
        };
    }

    /** The build id (the SHA-1 of its WASM's code, hex) these tables are for. */
    buildId(build) {
        const p = this.x.p_build_id(build);
        return new TextDecoder().decode(this._mem().subarray(p, p + 40));
    }

    /** How much of a `build` game's memory a translation reads: up to the top
     *  of its malloc heap. */
    memoryLength(buffer, build) {
        const { gm } = this.constants(build);
        const top = new DataView(buffer).getUint32(gm + 24, true);
        return Math.min(buffer.byteLength, top + 0x1000);
    }

    /** The state of the game whose linear memory is `buffer` (an ArrayBuffer of
     *  a `build` game), as portable bytes. Throws if the state has no portable
     *  form (such as in the intro, while the Mario head runs). */
    exportState(buffer, build) {
        const len = this.memoryLength(buffer, build);
        const x = this.x;
        const mem = x.p_alloc(len);
        this._mem().set(new Uint8Array(buffer, 0, len), mem);
        const n = x.p_export(mem, len, build);
        x.p_free(mem, len);
        if (n < 0) throw this._error();
        const out = this._mem().slice(x.p_result_ptr(), x.p_result_ptr() + n);
        x.p_clear();
        return out;
    }

    /** One 64-bit hash (as a BigInt) per variable of the state: for checking
     *  that two games (of either build) are in the same state. See the Rust
     *  `Portable::digest`. */
    digestState(buffer, build) {
        const len = this.memoryLength(buffer, build);
        const x = this.x;
        const mem = x.p_alloc(len);
        this._mem().set(new Uint8Array(buffer, 0, len), mem);
        const n = x.p_digest(mem, len, build);
        x.p_free(mem, len);
        if (n < 0) throw this._error();
        const out = new BigUint64Array(this._mem().slice(x.p_result_ptr(), x.p_result_ptr() + n).buffer);
        x.p_clear();
        return out;
    }

    /** Loads portable `state` into the `target` game whose linear memory is
     *  `buffer`, allocating with `malloc(size)` (the game's own). Returns what it
     *  did, including `stale`: blocks of the target the caller must free. */
    loadState(state, buffer, target, malloc) {
        const x = this.x;
        const len = this.memoryLength(buffer, target);
        const mem = x.p_alloc(len);
        this._mem().set(new Uint8Array(buffer, 0, len), mem);
        const st = this._put(state);
        const need = x.p_load_begin(st, state.length, mem, len, target);
        x.p_free(mem, len);
        x.p_free(st, state.length);
        if (need < 0) throw this._error();
        const stale = [];
        for (let i = 0; i < x.p_stale_count(); i++) stale.push(x.p_stale(i));
        for (let i = 0; i < need; i++) {
            const size = x.p_need_size(i);
            const addr = malloc(size) >>> 0;
            if (addr === 0) throw new Error("malloc failed while loading a portable state");
            x.p_set_alloc(i, addr);
        }
        const n = x.p_load_finish(target);
        if (n < 0) throw this._error();
        const patches = [];
        for (let i = 0; i < n; i++) {
            const p = x.p_patch_ptr(i);
            patches.push({ addr: x.p_patch_addr(i), bytes: this._mem().slice(p, p + x.p_patch_len(i)) });
        }
        const untranslated = x.p_untranslated();
        const ghostBytes = x.p_ghost_bytes();
        x.p_clear();
        return { patches, stale, untranslated, allocated: need, ghostBytes };
    }
}

/** What a portable state says about itself (without the tables): the build it
 *  was exported from, and sizes. Throws if `bytes` is not one. */
export function portableInfo(bytes) {
    const dv = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    if (bytes.length < 48 || String.fromCharCode(...bytes.subarray(0, 8)) !== MAGIC) {
        throw new Error("not a portable sm64 state");
    }
    const build = dv.getUint32(12, true);
    return {
        version: dv.getUint32(8, true),
        source: build % 2 === 0 ? "headless" : "visual",
        // The game version the state is of: 'us' or 'jp'.
        gameVersion: buildVersion(build),
        buildId: Array.from(bytes.subarray(16, 36), (b) => b.toString(16).padStart(2, "0")).join(""),
        variables: dv.getUint32(40, true),
        blocks: dv.getUint32(44, true),
        ghosts: dv.getUint32(8, true) >= 2 ? dv.getUint32(48, true) : 0,
        size: bytes.length,
    };
}

const LEB_DATA_SECTIONS = new Set([11, 12]);

/** The SHA-1 (hex) of a WASM's code: the module without its data sections,
 *  which is how the build is identified in save states (the same as the Rust
 *  crate's build id). */
export async function wasmCodeId(wasm) {
    const b = new Uint8Array(wasm);
    const parts = [b.subarray(0, 8)];
    let at = 8;
    while (at < b.length) {
        const id = b[at];
        let p = at + 1;
        let size = 0;
        for (let shift = 0; ; shift += 7) {
            const byte = b[p++];
            size += (byte & 0x7f) * 2 ** shift;
            if (byte < 0x80) break;
        }
        const end = p + size;
        if (!LEB_DATA_SECTIONS.has(id)) parts.push(b.subarray(at, end));
        at = end;
    }
    const all = new Uint8Array(parts.reduce((n, x) => n + x.length, 0));
    let o = 0;
    for (const x of parts) {
        all.set(x, o);
        o += x.length;
    }
    const h = new Uint8Array(await crypto.subtle.digest("SHA-1", all));
    return Array.from(h, (x) => x.toString(16).padStart(2, "0")).join("");
}
