// Which game a ROM is: the US release or the Japanese 1.0 release, by SHA-1.
// Each runs its own build of the game (pkg/sm64.<version>.*). Kept free of
// browser and asset imports so it also runs under Node.

/** SHA-1 of each supported `.z64` ROM, by game version. */
export const ROM_SHA1 = {
    us: '9bef1128717f958171a4afac3ed78ee2bb4e86ce',
    jp: '8a20a5c83d6ceb0f0506cfc9fa20d8f438cafe51',
};

/** The supported game versions. */
export const ROM_VERSIONS = Object.keys(ROM_SHA1);

const bytesOf = (b) =>
    b instanceof Uint8Array ? b : new Uint8Array(b instanceof ArrayBuffer ? b : b.buffer);

/** The SHA-1 of `bytes` (an ArrayBuffer or a typed array), as lower case hex. */
export async function sha1Hex(bytes) {
    const hash = await globalThis.crypto.subtle.digest('SHA-1', bytesOf(bytes));
    return Array.from(new Uint8Array(hash), (b) => b.toString(16).padStart(2, '0')).join('');
}

/**
 * The version of a ROM: 'us' | 'jp', or null for any other file. Async (it
 * hashes with WebCrypto).
 */
export async function detectRomVersion(romBytes) {
    if (!romBytes) return null;
    const sha1 = await sha1Hex(romBytes);
    return ROM_VERSIONS.find((v) => ROM_SHA1[v] === sha1) ?? null;
}

/** The error for a ROM that is neither. */
export function unknownRomMessage() {
    return `Invalid ROM. Should be a US (SHA-1 ${ROM_SHA1.us}) or Japanese 1.0 (SHA-1 ${ROM_SHA1.jp}) copy, in z64 format (8.00MB)`;
}
