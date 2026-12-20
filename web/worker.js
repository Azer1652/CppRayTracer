// One renderer per Web Worker. The page starts one worker per CPU core and
// hands out tiles; every pixel has its own random sequence, so the image does
// not depend on which worker renders which tile. Messages are handled in the
// order they arrive.
importScripts('rtweb.js');

let rt = null;
let api = null;
const ready = createRayTracer().then((module) => {
  rt = module;
  api = {
    load: rt.cwrap('rt_load', 'number', ['string']),
    message: rt.cwrap('rt_message', 'string', []),
    configure: rt.cwrap('rt_configure', 'number',
      ['number', 'number', 'number', 'number', 'number', 'number', 'number', 'number', 'number']),
    tile: rt.cwrap('rt_render_tile', 'number', ['number', 'number', 'number', 'number', 'number']),
    rays: rt.cwrap('rt_rays', 'number', []),
    gpuExport: rt.cwrap('rt_gpu_export', 'number', []),
    gpuData: rt.cwrap('rt_gpu_data', 'number', ['number']),
    gpuSize: rt.cwrap('rt_gpu_size', 'number', ['number']),
    gpuFree: rt.cwrap('rt_gpu_free', null, []),
  };
});

// The loaded scene flattened into the WebGPU renderer's buffers (see GpuScene.h).
function exportForGpu() {
  if (api.gpuExport() !== 1) return { error: JSON.parse(api.message()).error };
  const header = JSON.parse(api.message());
  const buffers = [];
  for (let i = 0; i < 6; ++i) {
    const ptr = api.gpuData(i);
    buffers.push(rt.HEAPU8.slice(ptr, ptr + api.gpuSize(i)).buffer);
  }
  api.gpuFree();
  return { header, buffers };
}

function writeFile(path, data) {
  const dir = path.slice(0, path.lastIndexOf('/'));
  if (dir) rt.FS.mkdirTree(dir);
  rt.FS.writeFile(path, typeof data === 'string' ? data : new Uint8Array(data));
}

onmessage = async (event) => {
  const m = event.data;
  try {
    await ready;
  } catch (error) {
    postMessage({ type: 'fatal', message: String(error) });
    return;
  }
  try {
    handle(m);
  } catch (error) {
    postMessage({ type: 'error', job: m.job, message: String(error && error.message || error) });
  }
};

function handle(m) {
  switch (m.type) {
    case 'load': {
      for (const file of m.files) writeFile(file.path, file.data);
      writeFile(m.path, m.text);
      const ok = api.load(m.path) === 1;
      const info = JSON.parse(api.message());
      if (!ok || !m.gpu) {
        postMessage({ type: 'loaded', job: m.job, ok, info });
        break;
      }
      const gpu = exportForGpu();
      postMessage({ type: 'loaded', job: m.job, ok, info, gpu }, gpu.buffers || []);
      break;
    }
    case 'export': {  // the scene loaded earlier, for the GPU
      const gpu = exportForGpu();
      postMessage({ type: 'loaded', job: m.job, ok: true, info: null, gpu }, gpu.buffers || []);
      break;
    }
    case 'configure': {
      const s = m.settings;
      api.configure(s.width, s.height, s.samples, s.depth, s.lightSamples, s.shadows ? 1 : 0, 1, s.minWeight, s.seed);
      break;
    }
    case 'tile': {
      const [x0, y0, x1, y1] = m.rect;
      const raysBefore = api.rays();
      const start = performance.now();
      const ptr = api.tile(x0, y0, x1, y1, m.gamma);
      if (!ptr) throw new Error('no scene is loaded');
      const pixels = rt.HEAPU8.slice(ptr, ptr + (x1 - x0) * (y1 - y0) * 4);
      postMessage({
        type: 'tile', job: m.job, pass: m.pass, index: m.index, rect: m.rect, pixels: pixels.buffer,
        rays: api.rays() - raysBefore, ms: performance.now() - start,
      }, [pixels.buffer]);
      break;
    }
  }
}
