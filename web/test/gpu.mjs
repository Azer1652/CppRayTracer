// Renders scenes with the WebGPU renderer of the assembled site, in headless
// Chromium on SwiftShader (a GPU emulated on the CPU, so this runs on any CI
// machine), and checks the images against the native program.
//
//  * Scenes lit by point lights at one sample per pixel are deterministic:
//    the GPU must draw the same image. It computes in 32-bit floats where the
//    native program uses 64-bit doubles, so a few pixels on the edges of
//    shapes and shadows may come out differently, and no more than that.
//  * Scenes with soft lights or several samples per pixel are random, and
//    the GPU draws other random numbers than the CPU. Their images are
//    compared after averaging blocks of 4x4 pixels, which removes most of
//    the noise but not a mistake, against the difference between two native
//    images with different random seeds: the GPU's image may differ from the
//    native one by no more than a second native image does.
//
// Also checks that a scene the GPU cannot render falls back to the CPU, and
// that the automatic mode finds out that this GPU is slower than the CPU.
//
//     node web/test/gpu.mjs <site dir> <native raytracer>
//
// Needs Playwright: npm install playwright && npx playwright install chromium
import { execFileSync } from 'node:child_process';
import { createReadStream, existsSync, mkdtempSync, readFileSync, rmSync, statSync } from 'node:fs';
import { createServer } from 'node:http';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { dirname, extname, join, resolve, sep } from 'node:path';
import { fileURLToPath } from 'node:url';

const [siteDir, nativeExe] = process.argv.slice(2);
if (!siteDir || !nativeExe) {
  console.error('usage: node web/test/gpu.mjs <site dir> <native raytracer>');
  process.exit(2);
}
const root = resolve(dirname(fileURLToPath(import.meta.url)), '..', '..');
const scenesDir = join(root, 'RayTracer', 'scenes');
const { chromium } = createRequire(import.meta.url)('playwright');

const EXACT = [
  // scene, width, height, depth; one sample per pixel
  ['classic/Dice.sdl', 128, 128, 4],
  ['classic/BoolObjCubeTest.sdl', 128, 128, 4],         // CSG
  ['classic/ComplexBoolObjTest.sdl', 128, 128, 4],      // nested CSG
  ['classic/BallInSubstractedCube.sdl', 128, 128, 4],
  ['classic/IceCream.sdl', 128, 128, 4],                // textures, cones
  ['classic/GlassSphereScene.sdl', 128, 128, 6],        // refraction
  ['classic/ToothbrushScene.sdl', 128, 128, 4],
  ['classic/CylinderTests2.sdl', 128, 128, 4],
];
const NOISY = [
  // scene, width, height, samples, depth
  ['Example.sdl', 160, 100, 16, 4],                     // soft light, checker, sky
  ['Temple.sdl', 160, 90, 4, 6],                        // CSG columns, meshes, 8,000 objects
  ['Gallery.sdl', 160, 90, 4, 8],
];

// ------------------------------------------------------------ static server
const TYPES = { '.html': 'text/html', '.js': 'text/javascript', '.mjs': 'text/javascript', '.css': 'text/css',
  '.json': 'application/json', '.wasm': 'application/wasm', '.wgsl': 'text/plain', '.png': 'image/png' };
const site = resolve(siteDir);
const server = createServer((req, res) => {
  const path = decodeURIComponent(new URL(req.url, 'http://x').pathname);
  const file = resolve(site, '.' + (path.endsWith('/') ? path + 'index.html' : path));
  if (!(file === site || file.startsWith(site + sep)) || !existsSync(file) || !statSync(file).isFile()) {
    res.writeHead(404).end();
    return;
  }
  res.writeHead(200, { 'Content-Type': TYPES[extname(file)] || 'application/octet-stream' });
  createReadStream(file).pipe(res);
});
await new Promise((done) => server.listen(0, '127.0.0.1', done));
const url = `http://127.0.0.1:${server.address().port}/`;

// ------------------------------------------------------------------ helpers
const work = mkdtempSync(join(tmpdir(), 'rt-gpu-'));
let failures = 0;
function check(ok, what) {
  console.log(`${ok ? '  ok  ' : '  FAIL'} ${what}`);
  if (!ok) ++failures;
}

function nativeImage(scene, w, h, samples, depth, seed = 1) {
  const out = join(work, 'native.ppm');
  execFileSync(nativeExe, [join(scenesDir, scene), '-s', `${w}x${h}`, '-n', String(samples), '-d', String(depth),
    '--light-samples', '1', '--seed', String(seed), '-q', '-o', out], { stdio: 'pipe' });
  const buf = readFileSync(out);
  const header = buf.subarray(0, 64).toString('latin1').match(/^P6\s+(\d+)\s+(\d+)\s+255\s/);
  if (!header) throw new Error('unexpected PPM header');
  const rgb = buf.subarray(header[0].length);
  const data = new Uint8Array(rgb.length / 3 * 4);  // as RGBA, like the page's images
  for (let i = 0, j = 0; i < rgb.length; i += 3, j += 4) data.set([rgb[i], rgb[i + 1], rgb[i + 2], 255], j);
  return { w: +header[1], h: +header[2], rgb, data };
}

async function renderOnPage(page, scene, w, h, samples, depth) {
  await page.evaluate((p) => { location.hash = p; }, scene);
  await page.waitForFunction((p) => document.querySelector('#scene').value === p, scene, { timeout: 60000 });
  await page.selectOption('#size-preset', 'custom');
  await page.fill('#width', String(w));
  await page.fill('#height', String(h));
  await page.selectOption('#samples', String(samples));
  await page.fill('#depth', String(depth));
  await page.selectOption('#light-samples', '1');
  await page.selectOption('#gamma', '1');
  await page.setChecked('#shadows', true);
  return renderAndWait(page);
}

async function renderAndWait(page) {
  const before = await page.evaluate(() => {
    const count = window.rayTracer.finished();
    document.querySelector('#render').click();
    return count;
  });
  await page.waitForFunction((c) => window.rayTracer.finished() > c, before, { timeout: 600000, polling: 250 });
  const status = await page.$eval('#status', (e) => e.textContent);
  const messages = await page.$eval('#messages', (e) => e.innerText);
  const image = await page.evaluate(() => window.rayTracer.image());
  return { status, messages, image };
}

// Differences per pixel (largest over r, g, b) and the mean signed difference.
function compare(web, ref) {
  const n = ref.w * ref.h;
  const pixel = new Float64Array(n);
  let signed = 0;
  for (let i = 0; i < n; ++i) {
    let d = 0;
    for (let c = 0; c < 3; ++c) {
      const e = web.data[i * 4 + c] - ref.rgb[i * 3 + c];
      signed += e;
      d = Math.max(d, Math.abs(e));
    }
    pixel[i] = d;
  }
  return { pixel, signed: signed / (n * 3) };
}

function blockDifference(web, ref, k) {
  const bw = Math.floor(ref.w / k), bh = Math.floor(ref.h / k);
  let sum = 0, max = 0;
  for (let by = 0; by < bh; ++by) {
    for (let bx = 0; bx < bw; ++bx) {
      let d = 0;
      for (let c = 0; c < 3; ++c) {
        let a = 0, b = 0;
        for (let y = by * k; y < by * k + k; ++y) {
          for (let x = bx * k; x < bx * k + k; ++x) {
            a += web.data[(y * ref.w + x) * 4 + c];
            b += ref.rgb[(y * ref.w + x) * 3 + c];
          }
        }
        d = Math.max(d, Math.abs(a - b) / (k * k));
      }
      sum += d;
      max = Math.max(max, d);
    }
  }
  return { mean: sum / (bw * bh), max };
}

// --------------------------------------------------------------------- run
const browser = await chromium.launch({
  args: ['--enable-unsafe-webgpu', '--enable-features=Vulkan', '--use-vulkan=swiftshader', '--use-webgpu-adapter=swiftshader'],
});
try {
  const page = await browser.newPage({ viewport: { width: 1280, height: 900 } });
  page.on('pageerror', (e) => console.log('[page error]', e.message));
  page.on('console', (m) => { if (m.type() === 'error') console.log('[console]', m.text()); });
  await page.goto(url + '?engine=gpu#classic/Dice.sdl');
  await page.waitForFunction(() => window.rayTracer && document.querySelector('#engine-note').textContent &&
    document.querySelector('#scene').options.length > 0, null, { timeout: 120000 });
  const engine = await page.evaluate(() => window.rayTracer.engine());
  const note = await page.$eval('#engine-note', (e) => e.textContent);
  console.log(note);
  if (engine !== 'gpu') throw new Error('the page did not choose the GPU renderer: ' + note);

  console.log('Deterministic scenes, 1 sample per pixel:');
  for (const [scene, w, h, depth] of EXACT) {
    const { status, image } = await renderOnPage(page, scene, w, h, 1, depth);
    if (!/on the GPU/.test(status)) {
      check(false, `${scene}: ${status}`);
      continue;
    }
    const { pixel } = compare(image, nativeImage(scene, w, h, 1, depth));
    const differ = pixel.filter((d) => d > 8).length / pixel.length;
    check(differ <= 0.002, `${scene}: ${(differ * 100).toFixed(3)}% of pixels differ by more than 8/255`);
  }

  console.log('Random scenes, compared in blocks of 4x4 pixels:');
  for (const [scene, w, h, samples, depth] of NOISY) {
    const { status, image } = await renderOnPage(page, scene, w, h, samples, depth);
    if (!/on the GPU/.test(status)) {
      check(false, `${scene}: ${status}`);
      continue;
    }
    const ref = nativeImage(scene, w, h, samples, depth);
    const noise = blockDifference(nativeImage(scene, w, h, samples, depth, 2), ref, 4);
    const { signed } = compare(image, ref);
    const blocks = blockDifference(image, ref, 4);
    check(blocks.mean <= 1.25 * noise.mean + 0.25 && blocks.max <= 1.5 * noise.max + 8 && Math.abs(signed) < 1,
      `${scene}: blocks differ by ${blocks.mean.toFixed(2)} on average, largest ${blocks.max.toFixed(1)} ` +
      `(two native images: ${noise.mean.toFixed(2)}, ${noise.max.toFixed(1)}); mean signed difference ${signed.toFixed(3)}`);
  }

  console.log('A scene the GPU cannot render:');
  const nested = (level) => level === 0 ? 'SPHERE{ DIMENSIONS(1 0.8 0.6) }'
    : `BOOL< ${level % 2 ? 'ADD' : 'MULTIPLY'}: ${nested(level - 1)} ${nested(level - 1)} POSITION(0.1 0 0) >`;
  await page.fill('#editor', 'OBJECTS[ CAMERA{ POSITION(0 0 8) LOOKAT(0 0 0) UP(0 1 0) } ' +
    `LIGHT{ POSITION(5 5 5) COLOR(1 1 1) } ${nested(5)} ]`);
  const { status, messages } = await renderAndWait(page);
  check(/on \d+ workers?/.test(status) && /nested too deeply/.test(messages),
    `falls back to the CPU: ${status} | ${messages.replace(/\s+/g, ' ')}`);

  console.log('Automatic mode, with an emulated GPU:');
  await page.goto('about:blank');
  await page.goto(url + '#Gallery.sdl');
  await page.waitForFunction(() => window.rayTracer?.finished() > 0, null, { timeout: 300000, polling: 250 });
  const chosen = await page.$eval('#status', (e) => e.textContent);
  check(await page.evaluate(() => window.rayTracer.engine()) === 'auto' && /on \d+ workers?/.test(chosen),
    `goes on with the CPU: ${chosen} | ${await page.$eval('#engine-note', (e) => e.textContent)}`);
} finally {
  await browser.close();
  server.close();
  rmSync(work, { recursive: true, force: true });
}
console.log(failures ? `${failures} check(s) failed` : 'The GPU draws the same images as the native program.');
process.exit(failures ? 1 : 0);
