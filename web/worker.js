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
  };
});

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
      postMessage({ type: 'loaded', job: m.job, ok, info: JSON.parse(api.message()) });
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
