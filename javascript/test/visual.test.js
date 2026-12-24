// Exercise the packaged visual WASMs without starting SDL or a game loop.
// Like the headless tests, these run only when the local ROM is available.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { xorBytes } from '../src/scripts/xor.js';
import { PortableTranslator, visualBuild, wasmCodeId } from '../src/scripts/sm64/portable.js';

for (const version of ['jp', 'us']) {
  const env = version === 'jp' ? process.env.SM64_ROM_JP : process.env.SM64_ROM;
  const rom = [env, new URL(`../../baserom.${version}.z64`, import.meta.url)].find(p => p && fs.existsSync(p));
  test(`${version} visual package matches its portable tables and exposes read-only viewer controls`, {
    skip: !rom && `needs the ${version} ROM`,
  }, async () => {
    const { default: JSZip } = await import('jszip');
    const file = `sm64.${version}.wasm`;
    const payload = new URL(`../src/scripts/sm64/pkg/${file}.zip.xor.png`, import.meta.url);
    const zip = await JSZip.loadAsync(xorBytes(fs.readFileSync(payload), fs.readFileSync(rom)));
    const bytes = await zip.file(file).async('arraybuffer');
    const translator = await PortableTranslator.load();
    const build = visualBuild(version);
    assert.equal(await wasmCodeId(bytes), translator.buildId(build));

    const mod = await WebAssembly.compile(bytes);
    const memory = new WebAssembly.Memory({ initial: 10000, maximum: 10000 });
    const imports = { env: { memory } };
    for (const { module, name, kind } of WebAssembly.Module.imports(mod)) {
      if (kind !== 'function') continue;
      imports[module] ??= {};
      imports[module][name] = () => assert.fail(`unexpected host call to ${name}`);
    }
    const { exports: game } = await WebAssembly.instantiate(mod, imports);
    for (const [name, arity] of Object.entries({
      vis_set_freecam: 8, vis_set_options: 3, vis_set_opacity: 1,
      vis_set_infinite_draw: 1, vis_get_trail_buffer: 0, vis_get_trail_capacity: 0, vis_set_trail: 3,
      vis_get_min_y: 0, vis_get_lakitu_camera: 0, vis_rerender: 0,
    })) {
      assert.equal(game[name].length, arity, name);
    }
    const { dataStart, gm } = translator.constants(build);
    const state = new Uint8Array(memory.buffer, dataStart, gm - dataStart);
    const before = state.slice();
    assert.equal(game.vis_get_min_y(), -11000);
    game.vis_set_freecam(1, 40, 3000, 5000, 0, 1000, 0, 0);
    game.vis_set_options(1, 15, 1);
    // Compare the viewer storage directly so the check needs no linker
    // addresses or extra getters in the public API.
    const controls = new Uint8Array(memory.buffer, 0x10000, dataStart - 0x10000);
    const defaults = controls.slice();
    game.vis_set_infinite_draw(1);
    assert.notEqual(Buffer.compare(controls, defaults), 0);
    game.vis_set_infinite_draw(0);
    assert.equal(Buffer.compare(controls, defaults), 0);

    const capacity = game.vis_get_trail_capacity();
    const ptr = game.vis_get_trail_buffer();
    assert.equal(capacity, 4096);
    assert.ok(ptr >= 0x10000 && ptr + capacity * 16 <= dataStart);
    const points = new Float32Array(memory.buffer, ptr, capacity * 4);
    points.set([10, 20, 30, 65, 15, 20, 35, -160]);
    points[points.length - 1] = 320;
    game.vis_set_trail(1, capacity, -1);
    const allPast = controls.slice();
    game.vis_set_trail(1, capacity + 100, capacity);
    assert.equal(Buffer.compare(controls, allPast), 0, 'clamp count and ignore invalid current index');
    game.vis_set_trail(1, capacity, 0);
    assert.notEqual(Buffer.compare(controls, allPast), 0, 'preview from the first sample');
    game.vis_set_trail(0, capacity, 0);
    const disabled = controls.slice();
    game.vis_set_trail(1, -1, -2);
    assert.equal(Buffer.compare(controls, disabled), 0);
    assert.equal(game.vis_get_trail_buffer(), ptr);
    assert.equal(points[7], -160);
    assert.equal(points[points.length - 1], 320);

    game.vis_set_opacity(0);
    const zero = controls.slice();
    game.vis_set_opacity(-1);
    assert.equal(Buffer.compare(controls, zero), 0);
    game.vis_set_opacity(1);
    const full = controls.slice();
    game.vis_set_opacity(2);
    assert.equal(Buffer.compare(controls, full), 0);
    game.vis_set_opacity(0.5);
    assert.notEqual(Buffer.compare(controls, zero), 0);
    assert.notEqual(Buffer.compare(controls, full), 0);
    assert.equal(game.vis_get_min_y(), -11000);
    assert.equal(Buffer.compare(state, before), 0);
  });
}
