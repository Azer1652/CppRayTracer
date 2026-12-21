// The page around the two renderers.
//  * CPU: a pool of Web Workers (one per core), each with its own WebAssembly
//    copy of the renderer and the scene, renders the image tile by tile.
//  * GPU: one worker parses the scene and flattens it (GpuScene.cpp); gpu.js
//    renders it with WebGPU compute shaders, one sample per pixel per pass.
// Which of the two is faster depends on the device and the scene. In automatic
// mode a render starts on the GPU; if it is not done soon, the CPU's speed is
// measured too, and the faster one goes on.
// Scenes are written into the workers' in-memory file systems at the same
// paths they have on the site (scenes/...), so textures and meshes are found
// exactly as the desktop program finds them.
import { createGpuRenderer } from './gpu.js';

const $ = (selector) => document.querySelector(selector);
const ui = {
  scene: $('#scene'), description: $('#scene-description'), open: $('#open'), files: $('#files'),
  editor: $('#editor'), gutter: $('#gutter'), revert: $('#revert'), messages: $('#messages'),
  sizePreset: $('#size-preset'), width: $('#width'), height: $('#height'), samples: $('#samples'),
  depth: $('#depth'), lightSamples: $('#light-samples'), gamma: $('#gamma'), shadows: $('#shadows'),
  render: $('#render'), stop: $('#stop'), download: $('#download'),
  progress: $('#progress'), status: $('#status'), canvas: $('#canvas'), drop: $('#drop'),
  engine: $('#engine'), engineNote: $('#engine-note'),
};
const ctx2d = ui.canvas.getContext('2d', { willReadFrequently: true });

const TILE = 32;
const LARGE_FILES = 16e6;  // with this many bytes of meshes/textures, use at most 4 workers (memory)
const workerCount = Math.max(1, Math.min(navigator.hardwareConcurrency || 4, 16));

let index = { scenes: [], files: [] };  // scenes/index.json
let siteFiles = new Set();               // resource files the site serves
const userFiles = new Map();              // path -> { data, version, size }: files the visitor opened
const fetched = new Map();                // site path -> Promise<ArrayBuffer>
const originalText = new Map();           // scene path -> text as loaded
const editedText = new Map();             // scene path -> text with the visitor's edits
let current = null;                       // the selected scene entry
let fileVersion = 0;

// ---------------------------------------------------------------- renderer
const query = new URLSearchParams(location.search);
let engine = 'cpu';        // what is chosen: auto, gpu or cpu
let gpu = null;
const fasterIn = new Map();  // scene path -> 'gpu' or 'cpu', once measured
let gpuScene = { key: null, info: null };  // the scene the GPU holds
const gpuReady = (async () => {
  if (query.get('engine') === 'cpu') {
    ui.engineNote.textContent = 'The CPU renderer was chosen in the address (?engine=cpu).';
    return;
  }
  try {
    if (navigator.gpu) ui.status.textContent = 'Preparing the GPU renderer…';
    const start = performance.now();
    gpu = await createGpuRenderer();
    engine = query.get('engine') === 'gpu' ? 'gpu' : 'auto';
    describeEngine();
    console.info(`WebGPU renderer ready in ${Math.round(performance.now() - start)} ms on ${gpu.adapterName}`);
  } catch (error) {
    disableGpu(error.message);
    console.warn('WebGPU renderer unavailable:', error);
  }
  ui.engine.value = engine;
})();

function disableGpu(why) {
  gpu = null;
  engine = 'cpu';
  ui.engine.value = 'cpu';
  for (const option of ui.engine.options) option.disabled = option.value !== 'cpu';
  ui.engineNote.textContent = `${why.replace(/\.?$/, '.')} The CPU renderer is used instead.`;
}

function describeEngine(comparison) {
  ui.engineNote.textContent = engine === 'cpu' ? ''
    : comparison ?? (engine === 'gpu' ? `Rendering on ${gpu.adapterName}.` : `The GPU is ${gpu.adapterName}.`);
}

// ------------------------------------------------------------------ workers
const workers = [];
for (let i = 0; i < workerCount; ++i) {
  const state = { worker: new Worker('worker.js'), sent: new Map(), loadedKey: null, info: null, configKey: null, job: 0, ready: false };
  state.worker.onmessage = (event) => onWorkerMessage(state, event.data);
  state.worker.onerror = (event) => {
    event.preventDefault();
    fail(`The renderer could not start in this browser (${event.message || 'worker error'}).`);
  };
  workers.push(state);
}

let jobId = 0;
let job = null;

let onSpeed = null;  // takes the answer to a 'speed' message, whatever became of the render that asked

function onWorkerMessage(state, m) {
  if (onSpeed && m.type !== 'loaded' && m.type !== 'tile') {
    onSpeed(m.type === 'speed' ? m : { rays: 0, ms: 1 });
    onSpeed = null;
  }
  if (m.type === 'speed') return;
  if (m.type === 'fatal') return fail('The renderer could not start: ' + m.message);
  if (!job || m.job !== job.id || job.finished) return;  // from a render that was stopped or replaced
  if (m.type === 'error') return fail('The renderer failed: ' + m.message);
  if (job.kind === 'gpu') {
    if (m.type === 'loaded') {
      if (m.ok) {
        state.loadedKey = job.loadKey;
        if (m.info) state.info = m.info;
      }
      job.onLoaded(m);
    }
    return;
  }
  if (m.type === 'loaded') {
    if (!m.ok) {
      state.loadedKey = null;
      showParseError(m.info.error);
      return finish('error');
    }
    state.loadedKey = job.loadKey;
    state.info = m.info;
    if (!job.info) {
      job.info = m.info;
      showWarnings(m.info.warnings);
    }
    state.ready = true;
    dispatch(state);
  } else if (m.type === 'tile') {
    --job.inFlight;
    job.rays += m.rays;
    if (m.pass >= job.drawn[m.index]) {
      job.drawn[m.index] = m.pass;
      const [x0, y0, x1, y1] = m.rect;
      ctx2d.putImageData(new ImageData(new Uint8ClampedArray(m.pixels), x1 - x0, y1 - y0), x0, y0);
    }
    if (m.pass === job.passes.length - 1) ++job.finalDone;
    updateProgress();
    dispatch(state);
  }
}

function dispatch(state) {
  if (!job || job.finished || state.job !== job.id || !state.ready) return;
  const task = job.queue.shift();
  if (!task) {
    if (job.inFlight === 0) finish('done');
    return;
  }
  const settings = job.passes[task.pass];
  const key = JSON.stringify(settings);
  if (state.configKey !== key) {
    state.worker.postMessage({ type: 'configure', settings });
    state.configKey = key;
  }
  state.worker.postMessage({ type: 'tile', job: job.id, pass: task.pass, index: task.index, rect: task.rect, gamma: job.gamma });
  ++job.inFlight;
}

// ------------------------------------------------------------------- render
async function render() {
  if (!current) return;
  const id = ++jobId;
  if (job) job.finished = true;
  if (gpu) gpu.stop();
  clearMessages();
  const settings = readSettings();
  const text = ui.editor.value;
  const path = current.fsPath;

  setStatus('Loading files…', 0);
  let files;
  try {
    files = await collectFiles(text, path);
  } catch (error) {
    if (id === jobId) fail(error.message);
    return;
  }
  if (id !== jobId) return;
  const loadKey = JSON.stringify([path, text, files.map((f) => [f.path, f.version])]);
  const onGpu = gpu && (engine === 'gpu' || (engine === 'auto' && fasterIn.get(current.path) !== 'cpu'));
  if (onGpu) renderGpu(id, settings, text, path, files, loadKey);
  else renderCpu(id, settings, text, path, files, loadKey);
}

function sizeCanvas(width, height) {
  if (ui.canvas.width !== width || ui.canvas.height !== height) {
    ui.canvas.width = width;
    ui.canvas.height = height;
  }
}

function sendLoad(state, id, path, text, files, forGpu) {
  const fresh = files.filter((f) => state.sent.get(f.path) !== f.version);
  for (const f of fresh) state.sent.set(f.path, f.version);
  state.loadedKey = null;  // until this load succeeds
  state.configKey = null;  // loading a scene discards the worker's render settings
  state.worker.postMessage({ type: 'load', job: id, path, text, files: fresh.map((f) => ({ path: f.path, data: f.data })), gpu: forGpu });
}

async function renderGpu(id, settings, text, path, files, loadKey) {
  job = { id, kind: 'gpu', loadKey, info: null, finished: false, start: performance.now(), name: current.name, samples: settings.samples };
  ui.stop.disabled = false;
  ui.download.disabled = true;
  if (engine === 'auto') describeEngine();
  if (gpuScene.key !== loadKey) {
    setStatus('Loading the scene…', 0);
    const state = workers[0];
    state.job = id;
    state.ready = false;
    const reuse = state.loadedKey === loadKey;  // this worker has the scene already
    const m = await new Promise((resolve) => {
      job.onLoaded = resolve;
      if (reuse) state.worker.postMessage({ type: 'export', job: id });
      else sendLoad(state, id, path, text, files, true);
    });
    if (id !== jobId || job.finished) return;
    if (!m.info) m.info = state.info;
    if (!m.ok) {
      showParseError(m.info.error);
      return finish('error');
    }
    if (m.gpu.error) {
      addMessage('warning', `The GPU cannot render this scene: ${m.gpu.error}. It is rendered on the CPU instead.`);
      showWarnings(m.info.warnings);
      return renderCpu(id, settings, text, path, files, loadKey);
    }
    setStatus('Copying the scene to the GPU…', 0);
    try {
      gpu.setScene(m.gpu.header, m.gpu.buffers);
    } catch (error) {
      addMessage('warning', `The GPU cannot render this scene: ${error.message}. It is rendered on the CPU instead.`);
      return renderCpu(id, settings, text, path, files, loadKey);
    }
    gpuScene = { key: loadKey, info: m.info };
  }
  job.info = gpuScene.info;
  showWarnings(gpuScene.info.warnings);
  sizeCanvas(settings.width, settings.height);
  job.start = performance.now();
  const gpuSettings = { width: settings.width, height: settings.height, samples: settings.samples, depth: settings.depth,
    lightSamples: settings.lightSamples, shadows: settings.shadows, gamma: settings.gamma, minWeight: 0.002, seed: 1 };
  const scene = current.path;
  let compare = engine === 'auto' && !fasterIn.has(scene);
  let from = null;  // where to measure the GPU's speed from: not from its first moments
  try {
    const result = await gpu.render(gpuSettings, {
      onFrame: (frame) => {
        if (id === jobId) ctx2d.putImageData(new ImageData(frame.rgba, frame.width, frame.height), 0, 0);
      },
      onProgress: ({ done, rays, ms }) => {
        if (id !== jobId || job.finished) return;
        const sample = Math.min(settings.samples, Math.floor(done * settings.samples) + 1);
        setStatus(`Sample ${sample} of ${settings.samples} · ${(ms / 1000).toFixed(1)} s · ` +
          `GPU, ${(rays / ms / 1000).toFixed(1)} M rays/s`, done);
        if (!from && ms > COMPARE_AFTER_MS / 3) from = { rays, ms };
        if (compare && ms > COMPARE_AFTER_MS && ms > from.ms && ms * (1 - done) / Math.max(done, 0.01) > COMPARE_AFTER_MS) {
          compare = false;
          compareEngines(id, scene, gpuSettings, (rays - from.rays) / (ms - from.ms) / 1000);
        }
      },
    });
    if (id !== jobId || job.finished) return;
    if (job.cpuIsFaster) return renderCpu(id, settings, text, path, files, loadKey);
    if (result !== 'done') return;
    job.seconds = (performance.now() - job.start) / 1000;
    job.rays = gpu.rays;
    finish('done');
  } catch (error) {
    if (id !== jobId) return;
    // The GPU (or its driver) gave up: render on the CPU from now on.
    console.error('GPU renderer failed:', error);
    disableGpu(`The GPU stopped (${error.message})`);
    gpuScene = { key: null, info: null };
    addMessage('warning', 'The GPU stopped, so this image is rendered on the CPU.');
    renderCpu(id, settings, text, path, files, loadKey);
  }
}

// Automatic mode, and the GPU needs a while for this scene: holds it for a
// moment to measure the CPU, and lets the faster one go on. One worker has the
// scene already; all of them together are not quite as many times as fast.
const COMPARE_AFTER_MS = 700;
const WORKER_EFFICIENCY = 0.7;
async function compareEngines(id, scene, settings, gpuSpeed) {
  await gpu.hold();
  const m = id !== jobId || job.finished ? null : await new Promise((resolve) => {
    onSpeed = resolve;
    workers[0].configKey = null;
    workers[0].worker.postMessage({ type: 'speed', job: id, settings: { ...settings, samples: 1 }, ms: 150 });
  });
  if (m && id === jobId && !job.finished) {
    const cpuSpeed = m.rays / m.ms / 1000 * workerCount * WORKER_EFFICIENCY;
    job.cpuIsFaster = cpuSpeed > gpuSpeed;
    fasterIn.set(scene, job.cpuIsFaster ? 'cpu' : 'gpu');
    const [faster, slower] = job.cpuIsFaster ? ['CPU', 'GPU'] : ['GPU', 'CPU'];
    const [high, low] = job.cpuIsFaster ? [cpuSpeed, gpuSpeed] : [gpuSpeed, cpuSpeed];
    describeEngine(`The ${faster} is faster for this scene here: about ${high.toPrecision(2)} M rays/s, ` +
      `against ${low.toPrecision(2)} on the ${slower} (${gpu.adapterName}).`);
    if (job.cpuIsFaster) gpu.stop();
  }
  gpu?.release();
}

function renderCpu(id, settings, text, path, files, loadKey) {
  const bytes = files.reduce((n, f) => n + f.size, 0);
  const used = bytes > LARGE_FILES ? workers.slice(0, Math.min(4, workers.length)) : workers;

  // A quick one-sample pass first, so the image appears at once; then the real one.
  const final = { width: settings.width, height: settings.height, samples: settings.samples, depth: settings.depth,
    lightSamples: settings.lightSamples, shadows: settings.shadows, minWeight: 0.002, seed: 1 };
  const passes = settings.samples > 1 || settings.lightSamples > 1 ? [{ ...final, samples: 1, lightSamples: 1 }, final] : [final];
  const tiles = tileOrder(settings.width, settings.height);
  const queue = [];
  passes.forEach((_, pass) => tiles.forEach((rect, i) => queue.push({ pass, index: i, rect })));

  sizeCanvas(settings.width, settings.height);
  job = {
    id, kind: 'cpu', passes, queue, gamma: settings.gamma, loadKey, info: null, rays: 0, inFlight: 0, finalDone: 0,
    total: tiles.length, drawn: new Int8Array(tiles.length).fill(-1), start: performance.now(), workers: used.length,
    finished: false, name: current.name,
  };
  ui.render.disabled = false;
  ui.stop.disabled = false;
  ui.download.disabled = true;
  setStatus('Loading the scene…', 0);

  for (const state of used) {
    state.job = id;
    state.ready = false;
    if (state.loadedKey === loadKey) {  // this worker already has exactly this scene
      state.ready = true;
      if (!job.info) {
        job.info = state.info;
        showWarnings(state.info.warnings);
      }
      dispatch(state);
      continue;
    }
    sendLoad(state, id, path, text, files, false);
  }
  for (const state of workers) if (!used.includes(state)) state.job = 0;
}

let finishedRenders = 0;  // for the tests

function finish(how) {
  if (!job || job.finished) return;
  job.finished = true;
  ++finishedRenders;
  ui.stop.disabled = true;
  if (how === 'done') {
    const seconds = job.seconds ?? (performance.now() - job.start) / 1000;
    const mrays = job.rays / 1e6;
    const where = job.kind === 'gpu'
      ? `on the GPU (${job.samples} sample${job.samples > 1 ? 's' : ''} per pixel)`
      : `on ${job.workers} worker${job.workers > 1 ? 's' : ''}`;
    setStatus(`Rendered in ${seconds.toFixed(seconds < 10 ? 2 : 1)} s ${where} · ` +
      `${formatRays(mrays)} rays (${(mrays / seconds).toFixed(1)} M rays/s)`, 1);
    ui.download.disabled = false;
  } else if (how === 'stopped') {
    setStatus('Stopped.', null);
    ui.download.disabled = false;
  } else {
    setStatus('The scene has an error.', 0);
  }
}

function stop() {
  if (gpu) gpu.stop();
  if (job && !job.finished) finish('stopped');
}

function updateProgress() {
  const finalPass = job.passes.length - 1;
  const elapsed = (performance.now() - job.start) / 1000;
  const fraction = job.finalDone / job.total;
  const what = job.passes.length > 1 && job.drawn.some((p) => p < finalPass) && job.finalDone === 0 ? 'Preview' : 'Rendering';
  setStatus(`${what} ${Math.floor(fraction * 100)}% · ${elapsed.toFixed(1)} s · ${job.workers} worker${job.workers > 1 ? 's' : ''}`, fraction);
}

// Tiles from the centre outwards: the interesting part of the image comes first.
function tileOrder(width, height) {
  const tiles = [];
  for (let y = 0; y < height; y += TILE)
    for (let x = 0; x < width; x += TILE) tiles.push([x, y, Math.min(x + TILE, width), Math.min(y + TILE, height)]);
  const cx = width / 2, cy = height / 2;
  const distance = ([x0, y0, x1, y1]) => Math.hypot((x0 + x1) / 2 - cx, (y0 + y1) / 2 - cy);
  return tiles.sort((a, b) => distance(a) - distance(b));
}

// ---------------------------------------------------- textures and meshes
// The files a scene refers to, found the way the parser finds them: next to
// the scene, in textures/ (or meshes/) beside it, or in ../textures (../meshes).
async function collectFiles(text, scenePath) {
  const dir = scenePath.slice(0, scenePath.lastIndexOf('/'));
  const wanted = [];
  const pattern = /\b(texture|file)\s*=\s*([^;\n)}#]+)/gi;
  for (const match of text.matchAll(pattern)) {
    const name = match[2].trim().replace(/\/\/.*$/, '').trim();
    if (!name || !name.includes('.')) continue;  // texture=checkered is the built-in checkerboard
    const sub = match[1].toLowerCase() === 'texture' ? 'textures' : 'meshes';
    const candidates = [`${dir}/${name}`, `${dir}/${sub}/${name}`, normalize(`${dir}/../${sub}/${name}`)];
    const found = candidates.find((p) => userFiles.has(p) || siteFiles.has(p.slice(1)));
    if (!found) {
      if (sub === 'meshes') {
        const hint = /dragon/i.test(name)
          ? ` It is not hosted here: download it with RayTracer/tools/fetch_dragon.py and drop ${name} onto this page.`
          : ` Drop ${name} onto this page to use it.`;
        throw new Error(`This scene needs the mesh ${name}.` + hint);
      }
      continue;  // a missing texture is only a warning in the parser
    }
    if (!wanted.includes(found)) wanted.push(found);
  }
  return Promise.all(wanted.map(async (path) => {
    if (userFiles.has(path)) return { path, ...userFiles.get(path) };
    if (!fetched.has(path)) {
      fetched.set(path, fetch(path.slice(1)).then((r) => {
        if (!r.ok) throw new Error(`Could not download ${path.slice(1)} (${r.status}).`);
        return r.arrayBuffer();
      }));
    }
    const data = await fetched.get(path).catch((e) => { fetched.delete(path); throw e; });
    return { path, data, version: 0, size: data.byteLength };
  }));
}

function normalize(path) {
  const out = [];
  for (const part of path.split('/')) {
    if (part === '..') out.pop();
    else if (part && part !== '.') out.push(part);
  }
  return '/' + out.join('/');
}

// --------------------------------------------------------------- scenes
async function loadIndex() {
  const response = await fetch('scenes/index.json');
  if (!response.ok) throw new Error('Could not load the list of scenes.');
  index = await response.json();
  siteFiles = new Set(index.files);
  fillSceneList();
}

function fillSceneList() {
  ui.scene.innerHTML = '';
  const groups = new Map();
  const entries = [...index.scenes, ...userScenes()];
  for (const entry of entries) {
    if (!groups.has(entry.group)) {
      const group = document.createElement('optgroup');
      group.label = entry.group;
      groups.set(entry.group, group);
      ui.scene.append(group);
    }
    const option = document.createElement('option');
    option.value = entry.path;
    option.textContent = entry.title;
    groups.get(entry.group).append(option);
  }
  if (current) ui.scene.value = current.path;
}

const userSceneEntries = new Map();
function userScenes() { return [...userSceneEntries.values()]; }

function entryFor(path) {
  return index.scenes.find((s) => s.path === path) || userSceneEntries.get(path);
}

async function selectScene(path, { autoRender = true } = {}) {
  const entry = entryFor(path) || index.scenes[0];
  if (current && current.path !== entry.path) editedText.set(current.path, ui.editor.value);
  current = entry;
  current.fsPath = '/scenes/' + entry.path;
  current.name = entry.path.split('/').pop().replace(/\.[^.]+$/, '');
  ui.scene.value = entry.path;
  ui.description.textContent = entry.description || '';
  if (location.hash.slice(1) !== entry.path) history.replaceState(null, '', '#' + entry.path);

  if (!originalText.has(entry.path)) {
    setStatus('Loading the scene…', 0);
    const response = await fetch('scenes/' + entry.path);
    if (!response.ok) return fail(`Could not load ${entry.path}.`);
    originalText.set(entry.path, await response.text());
  }
  setEditor(editedText.get(entry.path) ?? originalText.get(entry.path));
  applySceneDefaults(entry.settings || {});
  if (autoRender) render();
}

function applySceneDefaults(s) {
  if (ui.sizePreset.value === 'scene') {
    ui.width.value = s.width || 512;
    ui.height.value = s.height || 512;
  }
  ui.samples.value = String(s.samples || 4);
  ui.depth.value = String(s.depth ?? 4);
  ui.lightSamples.value = String(s.lightSamples || 1);
}

function readSettings() {
  const clampInt = (input, lo, hi) => {
    const v = Math.round(Number(input.value));
    const c = Number.isFinite(v) ? Math.min(hi, Math.max(lo, v)) : lo;
    input.value = c;
    return c;
  };
  return {
    width: clampInt(ui.width, 16, 4096),
    height: clampInt(ui.height, 16, 4096),
    samples: Number(ui.samples.value),
    depth: clampInt(ui.depth, 0, 16),
    lightSamples: Number(ui.lightSamples.value),
    gamma: Number(ui.gamma.value),
    shadows: ui.shadows.checked,
  };
}

// ------------------------------------------------------------- the editor
function setEditor(text) {
  ui.editor.value = text;
  ui.editor.scrollTop = 0;
  ui.editor.scrollLeft = 0;
  updateGutter();
  updateRevert();
}

function updateGutter() {
  const lines = ui.editor.value.split('\n').length;
  let numbers = '';
  for (let i = 1; i <= lines; ++i) numbers += i + '\n';
  ui.gutter.textContent = numbers;
  ui.gutter.scrollTop = ui.editor.scrollTop;
}

function updateRevert() {
  ui.revert.hidden = !current || !originalText.has(current.path) || ui.editor.value === originalText.get(current.path);
}

function goToLine(line, column = 1) {
  const lines = ui.editor.value.split('\n');
  let offset = 0;
  for (let i = 0; i < line - 1 && i < lines.length; ++i) offset += lines[i].length + 1;
  const start = offset + Math.max(0, column - 1);
  const end = offset + (lines[line - 1] || '').length;
  ui.editor.focus();
  ui.editor.setSelectionRange(start, Math.max(start, end));
  const lineHeight = parseFloat(getComputedStyle(ui.editor).lineHeight) || 18;
  ui.editor.scrollTop = Math.max(0, (line - 4) * lineHeight);
}

// ------------------------------------------------------------- messages
function clearMessages() { ui.messages.textContent = ''; }

function addMessage(kind, text, line, column) {
  const div = document.createElement('div');
  div.className = kind;
  if (line) {
    const link = document.createElement('button');
    link.type = 'button';
    link.className = 'link';
    link.textContent = `Line ${line}${column ? ', column ' + column : ''}`;
    link.addEventListener('click', () => goToLine(line, column));
    div.append(link, ': ' + text);
  } else {
    div.textContent = text;
  }
  ui.messages.append(div);
}

// "/scenes/x.sdl:12:5: error: ..." or "/scenes/x.sdl:12: warning: ..."
function parseLocation(message) {
  const m = /^(.*?):(\d+)(?::(\d+))?: (?:error|warning): (.*)$/s.exec(message);
  return m ? { file: m[1], line: Number(m[2]), column: m[3] ? Number(m[3]) : 0, text: m[4] } : null;
}

function showParseError(message) {
  const loc = parseLocation(message || '');
  if (loc && loc.file === current.fsPath) addMessage('error', loc.text, loc.line, loc.column);
  else addMessage('error', (message || 'Unknown error').replace(/\/scenes\//g, ''));
}

function showWarnings(warnings) {
  for (const w of warnings || []) {
    const loc = parseLocation(w);
    if (loc && loc.file === current.fsPath) addMessage('warning', loc.text, loc.line, loc.column);
    else addMessage('warning', w.replace(/\/scenes\//g, ''));
  }
}

function fail(message) {
  if (job && !job.finished) ++finishedRenders;
  if (job) job.finished = true;
  if (gpu) gpu.stop();
  clearMessages();
  addMessage('error', message);
  setStatus('Not rendered.', 0);
  ui.stop.disabled = true;
}

function setStatus(text, fraction) {
  ui.status.textContent = text;
  if (fraction !== null && fraction !== undefined) ui.progress.style.width = `${Math.round(fraction * 100)}%`;
}

function formatRays(m) {
  return m >= 1000 ? (m / 1000).toFixed(2) + ' billion' : m >= 1 ? m.toFixed(1) + ' million' : Math.round(m * 1e6).toLocaleString();
}

// ---------------------------------------------------------------- files
async function addFiles(fileList) {
  let sceneToOpen = null;
  const added = [];
  for (const file of fileList) {
    const name = file.name;
    const ext = name.split('.').pop().toLowerCase();
    if (ext === 'sdl' || ext === 'txt') {
      const path = 'user/' + name;
      originalText.set(path, await file.text());
      editedText.delete(path);
      userSceneEntries.set(path, { path, title: name, group: 'Your files', description: 'Opened from your computer.', settings: { width: 800, height: 600, samples: 4, depth: 4 } });
      sceneToOpen = path;
    } else if (['obj', 'ply', 'png', 'jpg', 'jpeg', 'bmp', 'tga'].includes(ext)) {
      const dir = ext === 'obj' || ext === 'ply' ? '/scenes/meshes/' : '/scenes/textures/';
      const data = await file.arrayBuffer();
      userFiles.set(dir + name, { data, version: ++fileVersion, size: data.byteLength });
      added.push(`${name} (${(data.byteLength / 1e6).toFixed(1)} MB)`);
    } else {
      addMessage('warning', `${name}: not a scene, mesh or texture; ignored.`);
    }
  }
  if (sceneToOpen) {
    fillSceneList();
    await selectScene(sceneToOpen);
  } else if (added.length) {
    clearMessages();
    addMessage('info', 'Added ' + added.join(', ') + '.');
    render();
  }
}

// --------------------------------------------------------------- events
ui.render.addEventListener('click', render);
ui.stop.addEventListener('click', stop);
ui.scene.addEventListener('change', () => selectScene(ui.scene.value));
ui.open.addEventListener('click', () => ui.files.click());
ui.files.addEventListener('change', () => { addFiles(ui.files.files); ui.files.value = ''; });
ui.revert.addEventListener('click', () => {
  editedText.delete(current.path);
  setEditor(originalText.get(current.path));
});
ui.download.addEventListener('click', () => {
  ui.canvas.toBlob((blob) => {
    const a = document.createElement('a');
    a.href = URL.createObjectURL(blob);
    a.download = (job ? job.name : 'render') + '.png';
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 10000);
  }, 'image/png');
});

ui.engine.addEventListener('change', () => {
  engine = ui.engine.value;
  fasterIn.clear();
  describeEngine();
  render();
});

// For the tests (web/test): the image and the renderer in use.
window.rayTracer = {
  engine: () => engine,
  finished: () => finishedRenders,
  image: () => {
    const image = ctx2d.getImageData(0, 0, ui.canvas.width, ui.canvas.height);
    return { width: image.width, height: image.height, data: Array.from(image.data) };
  },
};

ui.sizePreset.addEventListener('change', () => {
  const v = ui.sizePreset.value;
  if (v === 'scene') applySceneDefaults(current?.settings || {});
  else if (v !== 'custom') [ui.width.value, ui.height.value] = v.split('x');
});
for (const input of [ui.width, ui.height]) input.addEventListener('input', () => { ui.sizePreset.value = 'custom'; });

ui.editor.addEventListener('input', () => { updateGutter(); updateRevert(); });
ui.editor.addEventListener('scroll', () => { ui.gutter.scrollTop = ui.editor.scrollTop; });
ui.editor.addEventListener('keydown', (event) => {
  if (event.key === 'Tab' && !event.ctrlKey && !event.metaKey && !event.altKey) {
    event.preventDefault();
    const { selectionStart: s, selectionEnd: e, value } = ui.editor;
    ui.editor.value = value.slice(0, s) + '\t' + value.slice(e);
    ui.editor.setSelectionRange(s + 1, s + 1);
    updateGutter();
    updateRevert();
  }
});
document.addEventListener('keydown', (event) => {
  if (event.key === 'Enter' && (event.ctrlKey || event.metaKey)) {
    event.preventDefault();
    render();
  } else if (event.key === 'Escape') {
    stop();
  }
});

let dragDepth = 0;
window.addEventListener('dragenter', (e) => { e.preventDefault(); if (++dragDepth === 1) ui.drop.hidden = false; });
window.addEventListener('dragover', (e) => e.preventDefault());
window.addEventListener('dragleave', () => { if (--dragDepth <= 0) { dragDepth = 0; ui.drop.hidden = true; } });
window.addEventListener('drop', (e) => {
  e.preventDefault();
  dragDepth = 0;
  ui.drop.hidden = true;
  if (e.dataTransfer?.files?.length) addFiles(e.dataTransfer.files);
});
window.addEventListener('hashchange', () => {
  const path = decodeURIComponent(location.hash.slice(1));
  if (path && entryFor(path) && (!current || current.path !== path)) selectScene(path);
});

// ---------------------------------------------------------------- start
try {
  await Promise.all([loadIndex(), gpuReady]);
  const wanted = decodeURIComponent(location.hash.slice(1));
  await selectScene(entryFor(wanted) ? wanted : index.defaultScene || index.scenes[0].path);
} catch (error) {
  fail(error.message);
}
