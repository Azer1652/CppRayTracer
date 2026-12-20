// Renders scenes with the WebAssembly build and with the native program and
// checks that the images match. Tiles are rendered in a shuffled order to
// show that the result does not depend on it (the web page renders tiles in
// parallel Web Workers, in whatever order they finish).
//
//     node web/test/compare.mjs <wasm build dir> <native raytracer>
import { execFileSync } from 'node:child_process';
import { readFileSync, readdirSync, statSync, mkdtempSync, rmSync } from 'node:fs';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { join, relative, resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const [wasmDir, nativeExe] = process.argv.slice(2);
if (!wasmDir || !nativeExe) {
  console.error('usage: node web/test/compare.mjs <wasm build dir> <native raytracer>');
  process.exit(2);
}
const root = resolve(dirname(fileURLToPath(import.meta.url)), '..', '..');
const scenesDir = join(root, 'RayTracer', 'scenes');

const CASES = [
  // scene, width, height, samples, depth, light samples
  ['Example.sdl', 96, 64, 4, 4, 1],
  ['classic/Dice.sdl', 64, 64, 1, 4, 1],
  ['classic/GlassSphereScene.sdl', 64, 64, 4, 6, 2],
  ['classic/IceCream.sdl', 64, 64, 1, 4, 1],          // textures
  ['classic/BoolObjCubeTest.sdl', 64, 64, 1, 4, 1],   // CSG
  ['Temple.sdl', 96, 54, 2, 6, 1],                    // CSG columns, meshes, 8,000 objects
  ['Gallery.sdl', 96, 54, 2, 6, 1],
];

const require = createRequire(import.meta.url);
const createRayTracer = require(resolve(wasmDir, 'rtweb.js'));
// Hand over the binary: older Emscripten versions try to fetch() a file path in Node.
const rt = await createRayTracer({ wasmBinary: readFileSync(resolve(wasmDir, 'rtweb.wasm')) });
const api = {
  load: rt.cwrap('rt_load', 'number', ['string']),
  message: rt.cwrap('rt_message', 'string', []),
  configure: rt.cwrap('rt_configure', 'number',
    ['number', 'number', 'number', 'number', 'number', 'number', 'number', 'number', 'number']),
  tile: rt.cwrap('rt_render_tile', 'number', ['number', 'number', 'number', 'number', 'number']),
};

// The scenes folder goes into the in-memory file system (without large downloads).
function copyTree(dir) {
  for (const name of readdirSync(dir)) {
    const path = join(dir, name);
    const target = '/scenes/' + relative(scenesDir, path).split('\\').join('/');
    if (statSync(path).isDirectory()) {
      rt.FS.mkdirTree(target);
      copyTree(path);
    } else if (!/^dragon.*\.ply$/.test(name)) {
      rt.FS.writeFile(target, readFileSync(path));
    }
  }
}
rt.FS.mkdirTree('/scenes');
copyTree(scenesDir);

function readPpm(path) {
  const data = readFileSync(path);
  const header = data.toString('latin1', 0, 64).split(/\s+/);
  const [magic, w, h, max] = header;
  if (magic !== 'P6' || max !== '255') throw new Error('unexpected PPM header');
  const offset = data.indexOf('255', magic.length + w.length + h.length) + 4;
  return { width: +w, height: +h, rgb: data.subarray(offset) };
}

const tmp = mkdtempSync(join(tmpdir(), 'rt-compare-'));
let failures = 0;
for (const [scene, w, h, spp, depth, ls] of CASES) {
  if (!api.load('/scenes/' + scene)) throw new Error(scene + ': ' + api.message());
  api.configure(w, h, spp, depth, ls, 1, 1, 0.002, 1);
  const tiles = [];
  for (let y = 0; y < h; y += 16) for (let x = 0; x < w; x += 16) tiles.push([x, y, Math.min(x + 16, w), Math.min(y + 16, h)]);
  for (let i = tiles.length - 1; i > 0; --i) {  // deterministic shuffle
    const j = (i * 7919) % (i + 1);
    [tiles[i], tiles[j]] = [tiles[j], tiles[i]];
  }
  const web = new Uint8Array(w * h * 3);
  for (const [x0, y0, x1, y1] of tiles) {
    const ptr = api.tile(x0, y0, x1, y1, 1.0);
    const tw = x1 - x0;
    for (let y = y0; y < y1; ++y)
      for (let x = x0; x < x1; ++x) {
        const s = ptr + 4 * ((y - y0) * tw + (x - x0));
        web.set(rt.HEAPU8.subarray(s, s + 3), 3 * (y * w + x));
      }
  }
  const out = join(tmp, 'native.ppm');
  execFileSync(nativeExe, [join(scenesDir, scene), '-s', `${w}x${h}`, '-n', String(spp), '-d', String(depth),
    '--light-samples', String(ls), '-q', '-o', out]);
  const native = readPpm(out);
  let maxDiff = 0, differing = 0;
  for (let i = 0; i < web.length; ++i) {
    const d = Math.abs(web[i] - native.rgb[i]);
    if (d > 0) ++differing;
    maxDiff = Math.max(maxDiff, d);
  }
  // Allow the last bit of rounding: the C libraries' pow/sin/cos may differ
  // in the last digit between platforms.
  const ok = maxDiff <= 2 && differing <= web.length * 0.01;
  if (!ok) ++failures;
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${scene}: ${differing} of ${web.length} values differ, max ${maxDiff}`);
}
rmSync(tmp, { recursive: true, force: true });
if (failures) {
  console.error(`${failures} scene(s) differ`);
  process.exit(1);
}
console.log('WebAssembly and native renders match');
