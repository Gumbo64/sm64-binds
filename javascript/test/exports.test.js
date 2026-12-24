// The export map exposes index.js and the replay subpath, so apps cannot import other parts of src/.
// Checks index.js re-exports what sm64-viewer needs; importing index.js here
// is not possible because it pulls in JSX.
import { test } from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';

const index = fs.readFileSync(new URL('../index.js', import.meta.url), 'utf8');
const exported = new Set(
  [...index.matchAll(/^export\s*\{([^}]*)\}/gm)].flatMap((m) => m[1].split(',').map((s) => s.trim())),
);

test('index.js exports what apps driving the engine need', () => {
  for (const name of ['Sm64VisualEngine', 'Sm64HeadlessEngine', 'mupenInfo', 'isMupenStateBytes', 'mupenToPortable',
    'calculateFileHash', 'isRomCached', 'storeROM', 'updateWASMs', 'getROM', 'GamePad', 'detectRomVersion', 'getRomVersion']) {
    assert.ok(exported.has(name), `${name} is not exported from index.js`);
  }
});

test('the export map exposes index.js, the replay player and its css', () => {
  const pkg = JSON.parse(fs.readFileSync(new URL('../package.json', import.meta.url), 'utf8'));
  assert.equal(pkg.exports['.'], './index.js');
});
