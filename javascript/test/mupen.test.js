import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { gzipSync, gunzipSync } from 'node:zlib';
import { decodeHeadlessWasm } from '../src/scripts/headlessDecode.js';
import { Sm64HeadlessEngine, mupenToPortable } from '../src/scripts/sm64/Sm64Headless.js';
import { isMupenStateBytes, mupenInfo, portableInfo } from '../src/scripts/sm64/portable.js';
import { parseReplay } from '../src/replay/m64.js';

const us = '20B854B239203BAF6C961B850A4A51A2';
const jp = '85D61F5525AF708C9F1E84DCE6DC10E9';

function plus(md5) {
  const b = Buffer.alloc(16788288);
  b.write('M64+SAVE');
  b.writeUInt32BE(0x10200, 8);
  b.write(md5, 12);
  return b;
}

test('rr and Plus headers, raw and gzip, including unknown ROMs', async () => {
  const rr = Buffer.alloc(0xa02bb4 + 4);
  rr.writeUInt32LE(0xffffffff, 0xa02bb4); // event queue terminator
  rr.write(us);
  const [a, b, c] = await Promise.all([
    mupenInfo(rr.buffer), mupenInfo(gzipSync(plus(jp))), mupenInfo(plus('0'.repeat(32))),
  ]);
  assert.deepEqual(a, { format: 'mupen64-rr', version: 'us', romMd5: us, level: 0, area: 0, stars: 0, coins: 0 });
  assert.deepEqual(b, { ...a, format: 'mupen64plus', version: 'jp', romMd5: jp });
  assert.equal(c.version, null);
  assert.ok(await isMupenStateBytes(gzipSync(rr)));
  // LZ4 frame, independent 64 KiB blocks stored verbatim.
  const parts = [Buffer.from('04224d18604082', 'hex')];
  for (let i = 0; i < rr.length; i += 65536) {
    const block = rr.subarray(i, i + 65536);
    const size = Buffer.alloc(4);
    size.writeUInt32LE(0x80000000 + block.length);
    parts.push(size, block);
  }
  parts.push(Buffer.alloc(4));
  assert.deepEqual(await mupenInfo(Buffer.concat(parts)), a);
});

test('rejects truncated files, unsupported versions and unrelated compressed data', async () => {
  for (const b of [Buffer.from('M64+SAVE'), Buffer.from('SM64PORT'), gzipSync(Buffer.from(us)),
    Buffer.from([0x04, 0x22, 0x4d, 0x18]), Buffer.from([0x1f, 0x8b])]) {
    assert.equal(await isMupenStateBytes(b), false);
    await assert.rejects(mupenInfo(b));
  }
  const b = plus(us);
  b.writeUInt32BE(0x20000, 8);
  await assert.rejects(mupenInfo(b), /not 1.x/);
});

const root = fileURLToPath(new URL('../../', import.meta.url));
const fixtures = process.env.SM64_MUPEN_FIXTURES ?? path.dirname(root);
for (const [name, version] of [['pss_24-53', 'jp'], ['hyperspeedcrawling', 'us']]) {
  const rom = process.env[version === 'jp' ? 'SM64_ROM_JP' : 'SM64_ROM'] ?? path.join(root, `baserom.${version}.z64`);
  const payload = path.join(root, `javascript/src/scripts/sm64/pkg/sm64_headless.${version}.wasm.zip.xor.png`);
  const state = path.join(fixtures, `${name}.st`);
  const movie = path.join(fixtures, `${name}.m64`);
  const skip = ![rom, payload, state, movie].every(fs.existsSync);
  test(`${name}: load, transfer SM64PORT and play from the first movie sample`, { skip }, async () => {
    const bytes = fs.readFileSync(state);
    const engine = await Sm64HeadlessEngine.create(await decodeHeadlessWasm(fs.readFileSync(payload), fs.readFileSync(rom)));
    await assert.rejects(engine.load_mupen_state(plus(version === 'jp' ? us : jp)), /state is .*game is/);
    await assert.rejects(engine.load_mupen_state(bytes, { warp: false }), /same area/);
    const portable = await mupenToPortable(bytes, engine);
    assert.equal(portableInfo(portable).gameVersion, version);
    const info = await mupenInfo(bytes);
    const initial = engine.get_game_state();
    assert.deepEqual([initial.levelNum, initial.areaIndex, initial.numStars, initial.coins],
      [info.level, info.area, info.stars, info.coins]);
    if (version === 'jp') {
      assert.deepEqual(info, { format: 'mupen64-rr', version, romMd5: jp, level: 6, area: 1, stars: 21, coins: 33 });
      // The same RDRAM at the Plus offset must translate identically.
      const p = plus(jp);
      gunzipSync(bytes).copy(p, 0x1bc, 0x1b0, 0x1b0 + 0x800000);
      await engine.load_mupen_state(gzipSync(p));
      assert.deepEqual(engine.export_portable_state(), portable);
    } else {
      assert.deepEqual(info, { format: 'mupen64-rr', version, romMd5: us, level: 24, area: 1, stars: 3, coins: 0 });
      await engine.load_mupen_state(bytes, { warp: false });
      assert.deepEqual(engine.get_game_state(), initial);
    }
    engine.restart();
    assert.equal(engine.load_portable_state(portable).untranslated, 0);
    const { pads } = parseReplay(fs.readFileSync(movie));
    let firstStar;
    for (const [i, pad] of pads.entries()) {
      engine.step_game(pad);
      if (version === 'jp' && i === 2) assert.equal(engine.get_game_state().levelNum, 27);
      if (engine.progress()[0] > info.stars) firstStar ??= i + 1;
    }
    const end = engine.get_game_state();
    if (version === 'jp') {
      assert.equal(firstStar, 731);
      assert.equal(end.numStars, 22);
      // JP headless gSaveBuffer.files[0][0].courseStars[COURSE_PSS - 1].
      assert.equal(new Uint8Array(engine.memory.buffer)[0xb8a6a0 + 12 + 18] & 0x7f, 2);
    } else {
      assert.equal(end.coins, 2);
      assert.deepEqual(end.pos, [5037.40087890625, 405.85693359375, -1742.7889404296875]);
    }
  });
}
