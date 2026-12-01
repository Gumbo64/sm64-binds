// Cross-build validation of portable states (the rendering build's half).
//
//   env -u DISPLAY node portable_check.mjs record <rom> <movie.m64> <dir> <K> <frame>...
//       plays the movie from the start; at each checkpoint saves v_<frame>.p (a portable
//       state) and records the K frames after it (v_<frame>.json)
//   env -u DISPLAY node portable_check.mjs load <rom> <movie.m64> <dir> <K>
//       for each h_<frame>.p (made by `portable_check record` in rust/examples), a
//       fresh game loads it and records the K frames after it (vh_<frame>.json)
//   env -u DISPLAY node portable_check.mjs snapshot <rom> <movie.m64> <K> <frame>...
//       the game's own save_state/load_state: play to each frame, save, play K frames,
//       load, play K frames again, and compare
//   env -u DISPLAY node portable_check.mjs rewind <rom> <movie.m64> <K> <frame>...
//       what the viewer's seeking does: play to each frame, export a portable state, play K
//       frames, load the state back into the same engine, play K frames again and compare
//   env -u DISPLAY node portable_check.mjs seek <rom> <movie.m64> <from> <to>
//       the viewer's seek: the headless build plays to <from> and exports a portable state,
//       a fresh rendering build loads it and plays on to <to>, checking every frame (a trap
//       ends the run with a nonzero exit). With 2016M, 3000 and 4500 reach the sign the JP
//       game touches at 4396, which trapped while numbers in object fields were translated
//       as pointers (docs/portable-state.md).
//
// `portable_check compare <dir> <K>` (Rust) then prints the table. The rom is copied
// to public/rom.z64 for the page.
import { chromium } from 'playwright';
import { createServer } from 'vite';
import fs from 'fs';
import path from 'path';
import { fileURLToPath } from 'url';

const here = path.dirname(fileURLToPath(import.meta.url));
const [, , mode, rom, m64, ...rest] = process.argv;
fs.mkdirSync(path.join(here, 'public'), { recursive: true });
fs.copyFileSync(rom, path.join(here, 'public', 'rom.z64'));

const buf = fs.readFileSync(m64);
const n = buf.readUInt32LE(0x18);
const pads = [];
for (let i = 0; i < n; i++) {
  const o = 0x400 + 4 * i;
  pads.push(buf.readUInt16BE(o), buf.readInt8(o + 2), buf.readInt8(o + 3));
}
const slice = (from, k) => pads.slice(3 * from, 3 * (from + k));

const server = await createServer({
  configFile: false,
  root: here,
  resolve: { alias: { '@fe': path.join(here, '..') } },
  server: { port: 5231, fs: { strict: false } },
  logLevel: 'error',
});
await server.listen();
const browser = await chromium.launch({ args: ['--no-sandbox', '--disable-dev-shm-usage', '--use-angle=swiftshader-webgl', '--enable-unsafe-swiftshader', '--enable-features=WebAssemblyUnlimitedSyncCompilation'] });
const open = async () => {
  const page = await browser.newPage();
  page.on('pageerror', (e) => console.log('pageerror', e.message));
  page.on('console', (m) => { if (m.type() === 'error') console.log('console', m.text().slice(0, 200)); });
  await page.goto('http://localhost:5231/');
  const ok = await page.evaluate(() => window.vInit());
  if (!ok) throw new Error('the engine reports portable states as unsupported');
  return page;
};
const play = async (page, from, to) => {
  for (let at = from; at < to; at += 500) await page.evaluate((f) => window.vStep(f), slice(at, Math.min(500, to - at)));
};

try {
  if (mode === 'record') {
    const [dir, k, ...frames] = rest;
    const K = Number(k);
    const page = await open();
    let at = 0;
    for (const f of frames.map(Number).sort((a, b) => a - b)) {
      await play(page, at, f);
      at = f;
      try {
        const b64 = await page.evaluate(() => window.vExport());
        fs.writeFileSync(path.join(dir, `v_${f}.p`), Buffer.from(b64, 'base64'));
      } catch (e) {
        console.log(`v_${f}: no portable state: ${e.message.split('\n')[0]}`);
        continue;
      }
      const rec = await page.evaluate((flat) => window.vRecord(flat), slice(f, K));
      fs.writeFileSync(path.join(dir, `v_${f}.json`), JSON.stringify({ frame: f, frames: rec }));
      at = f + K;
      console.log(`v_${f}: recorded`);
    }
  } else if (mode === 'load') {
    const [dir, k] = rest;
    const K = Number(k);
    for (const name of fs.readdirSync(dir).sort()) {
      const m = name.match(/^h_(\d+)\.p$/);
      if (!m) continue;
      const f = Number(m[1]);
      const page = await open();
      try {
        const info = await page.evaluate((b64) => window.vLoad(b64), fs.readFileSync(path.join(dir, name)).toString('base64'));
        console.log(`vh_${f}: loaded`, JSON.stringify(info));
        const rec = await page.evaluate((flat) => window.vRecord(flat), slice(f, K));
        fs.writeFileSync(path.join(dir, `vh_${f}.json`), JSON.stringify({ frame: f, frames: rec }));
      } catch (e) {
        console.log(`vh_${f}: failed: ${e.message.split('\n')[0]}`);
      }
      await page.close();
    }
  } else if (mode === 'snapshot') {
    const [k, ...frames] = rest;
    const K = Number(k);
    const page = await open();
    let at = 0;
    for (const f of frames.map(Number).sort((a, b) => a - b)) {
      await play(page, at, f);
      at = f;
      const size = await page.evaluate(() => window.vSnapshot());
      const a = await page.evaluate((flat) => window.vRecord(flat), slice(f, K));
      await page.evaluate(() => window.vRestore());
      const b = await page.evaluate((flat) => window.vRecord(flat), slice(f, K));
      const same = JSON.stringify(a) === JSON.stringify(b);
      const first = a.findIndex((x, i) => JSON.stringify(x) !== JSON.stringify(b[i]));
      console.log(`snapshot at ${f} (${size} bytes): ${same ? 'identical' : 'DIFFERS at frame +' + (first + 1)}`);
      at = f + K;
    }
  } else if (mode === 'rewind') {
    const [k, ...frames] = rest;
    const K = Number(k);
    const page = await open();
    let at = 0;
    for (const f of frames.map(Number).sort((a, b) => a - b)) {
      await play(page, at, f);
      at = f;
      let b64;
      try {
        b64 = await page.evaluate(() => window.vExport());
      } catch (e) {
        console.log(`rewind at ${f}: no portable state: ${e.message.split('\n')[0]}`);
        continue;
      }
      const a = await page.evaluate((flat) => window.vRecord(flat), slice(f, K));
      await page.evaluate((b) => window.vLoad(b), b64);
      const b = await page.evaluate((flat) => window.vRecord(flat), slice(f, K));
      const first = a.findIndex((x, i) => JSON.stringify(x) !== JSON.stringify(b[i]));
      console.log(`rewind at ${f} (${(b64.length * 0.75) | 0} bytes): ${first < 0 ? 'identical' : 'DIFFERS at frame +' + (first + 1)}`);
      at = f + K;
    }
  } else if (mode === 'render') {
    // What the viewer's headless seek shows: at each frame, (a) the rendering build played
    // there and K frames on, (b) a fresh rendering build loading the headless build's portable
    // state of that frame, then the same K frames, (c) the rendering build reloading its own
    // export (no cross-build translation). Canvas screenshots in <dir>: a_/b_/c_<frame>.png.
    const [dir, k, ...frames] = rest;
    const K = Number(k);
    fs.mkdirSync(dir, { recursive: true });
    const shot = (page, name) => page.locator('#canvas').screenshot({ path: path.join(dir, name) });
    for (const f of frames.map(Number).sort((a, b) => a - b)) {
      const a = await open();
      await play(a, 0, f);
      const own = await a.evaluate(() => window.vExport());
      await play(a, f, f + K);
      await shot(a, `a_${f}.png`);
      try {
        const ci = await a.evaluate((b) => window.vLoad(b), own);
        await play(a, f, f + K);
        await shot(a, `c_${f}.png`);
        console.log(`render at ${f}: own reload ${JSON.stringify(ci)}`);
      } catch (e) {
        console.log(`render at ${f}: own reload FAILED: ${e.message.split('\n')[0]}`);
      }
      await a.close();
      const b = await open();
      // Like the viewer: the rendering build has played elsewhere first (PRE frames, env).
      const pre = Number(process.env.PRE || 0);
      // RESET=1: back to the engine's own power-on snapshot before loading (the fix under test).
      if (process.env.RESET === '1') await b.evaluate(() => window.vSnapshot());
      if (pre) await play(b, 0, pre);
      if (process.env.RESET === '1') await b.evaluate(() => window.vRestore());
      await b.evaluate(() => window.hInit());
      for (let at = 0; at < f; at += 2000) await b.evaluate((fl) => window.hStep(fl), slice(at, Math.min(2000, f - at)));
      const hp = await b.evaluate(() => window.hExport());
      const info = await b.evaluate((x) => window.vLoad(x), hp);
      await play(b, f, f + K);
      await shot(b, `b_${f}.png`);
      await b.close();
      console.log(`render at ${f}: headless load ${JSON.stringify(info)}`);
    }
  } else if (mode === 'seek') {
    const [from, to] = rest.map(Number);
    const page = await open();
    let crashed = false;
    page.on('crash', () => { crashed = true; });
    await page.evaluate(() => window.hInit());
    for (let at = 0; at < from; at += 2000) await page.evaluate((fl) => window.hStep(fl), slice(at, Math.min(2000, from - at)));
    const info = await page.evaluate((x) => window.vLoad(x), await page.evaluate(() => window.hExport()));
    console.log(`seek to ${from}: loaded ${JSON.stringify(info)}`);
    let failed = null;
    for (let at = from; at < to && !failed; at += 250) {
      const n = Math.min(250, to - at);
      failed = await Promise.race([
        page.evaluate(([fl, start]) => {
          for (let i = 0; i < fl.length; i += 3) {
            try { window.vStep(fl.slice(i, i + 3)); } catch (e) { return `frame ${start + i / 3}: ${String(e).split('\n')[0]}`; }
          }
          return null;
        }, [slice(at, n), at]),
        new Promise((res) => page.once('crash', () => res(`the page crashed between frames ${at} and ${at + n}`))),
      ]);
    }
    if (failed || crashed) {
      console.log(`seek ${from} -> ${to}: FAILED: ${failed || 'the page crashed'}`);
      process.exitCode = 1;
    } else {
      console.log(`seek ${from} -> ${to}: played every frame`);
    }
  } else {
    console.log('usage: see the header of this file');
  }
} finally {
  await browser.close();
  await server.close();
}
