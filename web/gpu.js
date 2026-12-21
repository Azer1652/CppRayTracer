// The WebGPU renderer: runs trace.wgsl over a scene that the WebAssembly
// module flattened (rt_gpu_export, RayTracer/src/render/GpuScene.cpp).
//
// A pool of paths lives on the GPU. Every step runs two kernels over it: shade
// gives each path its next ray (and starts new paths where one is finished),
// traceRays traces them. (Now and then gather lists the paths that are left, so
// the last few do not keep the whole pool going.) Steps are sent in batches that take a few tens of
// milliseconds, a few batches ahead, so the GPU never waits for the page, the
// browser stays responsive and the GPU's watchdog is never triggered. The
// image is sampled one pass after another, so it sharpens while you watch.
//
// It is shown on an ordinary 2D canvas: a small compute pass converts it to
// 8-bit pixels exactly as the desktop program writes its files, and those are
// read back a few times a second. That costs a little bandwidth, but it works
// wherever WebGPU compute works, also where a WebGPU canvas cannot be shown
// (some Linux drivers, headless browsers in tests).

const CONVERT_WGSL = `
struct View { width: u32, height: u32, invGamma: f32, pad: u32 }
@group(0) @binding(0) var<uniform> V: View;
@group(0) @binding(1) var<storage, read> image: array<u32>;  // see trace.wgsl
@group(0) @binding(2) var<storage, read_write> pixels: array<u32>;

// The same conversion as Image::toRgb8: clamp to [0, 1], gamma, round.
@compute @workgroup_size(8, 8)
fn main(@builtin(global_invocation_id) g: vec3u) {
  if (g.x >= V.width || g.y >= V.height) { return; }
  let i = g.y * V.width + g.x;
  let p = 8u + 4u * i;
  var c = vec3f(vec3u(image[p], image[p + 1u], image[p + 2u])) / (1048576.0 * f32(max(image[p + 3u], 1u)));
  c = min(c, vec3f(1.0));
  if (V.invGamma != 1.0) { c = select(pow(c, vec3f(V.invGamma)), vec3f(0.0), c <= vec3f(0.0)); }
  let b = vec3u(floor(c * 255.0 + 0.5));
  pixels[i] = b.x | (b.y << 8u) | (b.z << 16u) | (255u << 24u);
}`;

const BUFFER_NAMES = ['nodes', 'objects', 'triangles', 'normals', 'materials', 'misc'];
const PARAMS_SIZE = 176;
const IMAGE_HEADER = 32;     // bytes of counters before the pixels in `image`
const LISTED_OFFSET = 16;    // where LISTED is in them
const PATH_BYTES = 12 * 16;  // what the pool holds per path ...
const FRAME_BYTES = 5 * 16;  // ... and per bounce it may be waiting for
const MAX_PATHS = 65536;
const TARGET_MS = 30;    // aim for batches that take about this long,
const SLOW_MS = 250;     // but let them take up to this long before going
const MIN_STEPS = 8;     // below this many steps: tiny batches keep a GPU waiting
const MAX_STEPS = 256;
const GATHER_STEPS = 4;  // gather the paths that are left every so many steps
const AHEAD = 3;         // batches on their way to the GPU at a time
const FRAME_MS = 100;    // show the image at most this often while rendering

export class GpuUnavailable extends Error {}

export async function createGpuRenderer() {
  if (!navigator.gpu) throw new GpuUnavailable('WebGPU is not available in this browser.');
  const adapter = await navigator.gpu.requestAdapter({ powerPreference: 'high-performance' });
  if (!adapter) throw new GpuUnavailable('WebGPU is available, but no GPU adapter was found.');
  const device = await adapter.requestDevice({
    requiredLimits: {
      maxStorageBufferBindingSize: adapter.limits.maxStorageBufferBindingSize,
      maxBufferSize: adapter.limits.maxBufferSize,
    },
  });
  const code = await (await fetch('trace.wgsl')).text();
  const module = device.createShaderModule({ code, label: 'trace.wgsl' });
  const info = await module.getCompilationInfo();
  const errors = info.messages.filter((m) => m.type === 'error');
  if (errors.length) {
    throw new Error('trace.wgsl does not compile: ' +
      errors.map((m) => `line ${m.lineNum}:${m.linePos} ${m.message}`).join('; '));
  }
  const name = [adapter.info?.vendor, adapter.info?.architecture, adapter.info?.description].filter(Boolean).join(' ');
  const renderer = new GpuRenderer(device, code, name || 'GPU');
  const convert = device.createShaderModule({ code: CONVERT_WGSL, label: 'convert' });
  [renderer.shade, renderer.gather, renderer.convert] = await Promise.all([
    renderer.pipeline('shade', module, renderer.shadeLayout), renderer.pipeline('gather', module, renderer.shadeLayout),
    renderer.pipeline('main', convert, renderer.convertLayout)]);
  return renderer;
}

class GpuRenderer {
  constructor(device, code, adapterName) {
    this.device = device;
    this.code = code;
    this.adapterName = adapterName;
    // The bindings each kernel uses, as numbered in the shaders.
    const layout = (entries) => device.createBindGroupLayout({
      entries: Object.entries(entries).map(([binding, type]) => ({
        binding: Number(binding), visibility: GPUShaderStage.COMPUTE, buffer: { type },
      })),
    });
    const scene = 'read-only-storage';
    this.traceLayout = layout({ 0: 'uniform', 1: scene, 2: scene, 3: scene, 5: scene, 6: scene, 7: 'storage', 9: 'storage' });
    this.shadeLayout = layout({ 0: 'uniform', 2: scene, 3: scene, 4: scene, 5: scene, 6: scene, 7: 'storage', 8: 'storage', 9: 'storage' });
    this.convertLayout = layout({ 0: 'uniform', 1: 'read-only-storage', 2: 'storage' });
    this.tracePipelines = new Map();  // for what a scene has (CSG, meshes) -> promise of a pipeline
    this.params = device.createBuffer({ size: PARAMS_SIZE, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.view = device.createBuffer({ size: 16, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.scene = null;
    this.image = null;
    this.pool = null;
    this.width = 0;
    this.height = 0;
    this.rays = 0;
    this.run = 0;
    this.lost = null;
    this.presenting = null;
    this.dirty = false;
    this.flush = false;
    device.lost.then((info) => { this.lost = info.message || 'the GPU device was lost'; });
    device.addEventListener('uncapturederror', (event) => { this.lost ??= event.error.message; });  // out of memory, mostly
  }

  pipeline(entryPoint, module, layout) {
    return this.device.createComputePipelineAsync({
      label: entryPoint, layout: this.device.createPipelineLayout({ bindGroupLayouts: [layout] }), compute: { module, entryPoint },
    });
  }

  // traceRays without the code for what the scene does not have.
  tracePipeline(header) {
    const has = { HAS_CSG: header.csgPrograms > 0, HAS_CSG_STACK: header.csgStack > 1, HAS_MESH: header.meshes > 0 };
    const key = JSON.stringify(has);
    if (!this.tracePipelines.has(key)) {
      let code = this.code;
      for (const [name, value] of Object.entries(has)) code = code.replace(`const ${name}: bool = true;`, `const ${name}: bool = ${value};`);
      const module = this.device.createShaderModule({ code, label: 'traceRays' });
      this.tracePipelines.set(key, this.pipeline('traceRays', module, this.traceLayout));
    }
    return this.tracePipelines.get(key);
  }

  // header: the JSON of rt_gpu_export; buffers: six ArrayBuffers (BUFFER_NAMES).
  setScene(header, buffers) {
    if (this.scene) for (const b of this.scene.buffers) b.destroy();
    this.scene = null;
    this.groups = null;
    const limit = this.device.limits.maxStorageBufferBindingSize;
    buffers.forEach((data, i) => {
      if (data.byteLength > limit) {
        throw new Error(`the scene's ${BUFFER_NAMES[i]} (${(data.byteLength / 1e6).toFixed(0)} MB) ` +
          `do not fit in this GPU's buffers (${(limit / 1e6).toFixed(0)} MB)`);
      }
    });
    const gpuBuffers = buffers.map((data, i) => {
      const size = Math.max(256, Math.ceil(data.byteLength / 16) * 16);
      const buffer = this.device.createBuffer({ size, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST, label: BUFFER_NAMES[i] });
      if (data.byteLength) this.device.queue.writeBuffer(buffer, 0, data);
      return buffer;
    });
    this.scene = { header, buffers: gpuBuffers };
  }

  ensureImage(width, height) {
    if (this.image && this.width === width && this.height === height) return;
    if (this.image) {
      this.image.destroy();
      this.pixels.destroy();
    }
    this.width = width;
    this.height = height;
    this.image = this.device.createBuffer({
      size: IMAGE_HEADER + width * height * 16, label: 'image',
      usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC | GPUBufferUsage.COPY_DST,
    });
    this.pixels = this.device.createBuffer({
      size: width * height * 4, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC, label: 'pixels',
    });
    this.groups = null;
    this.convertGroup = this.group(this.convertLayout, { 0: this.view, 1: this.image, 2: this.pixels });
  }

  // A pool that keeps the GPU busy: many paths, but fewer than there are to trace.
  ensurePool(s) {
    const bounces = Math.max(1, s.depth);
    const limit = Math.min(this.device.limits.maxStorageBufferBindingSize, this.device.limits.maxBufferSize);
    const most = Math.min(MAX_PATHS, Math.floor(limit / (FRAME_BYTES * bounces)), Math.floor(limit / PATH_BYTES));
    const slots = Math.max(64, Math.floor(Math.min(most, s.width * s.height * s.samples / 4) / 64) * 64);
    if (this.pool && this.pool.slots === slots && this.pool.bounces === bounces) return;
    if (this.pool) {
      this.pool.paths.destroy();
      this.pool.frames.destroy();
    }
    const usage = GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST;
    this.pool = {
      slots, bounces,
      paths: this.device.createBuffer({ size: slots * PATH_BYTES, usage, label: 'paths' }),
      frames: this.device.createBuffer({ size: slots * bounces * FRAME_BYTES, usage, label: 'frames' }),
    };
    this.groups = null;
  }

  group(layout, buffers) {
    return this.device.createBindGroup({
      layout, entries: Object.entries(buffers).map(([binding, buffer]) => ({ binding: Number(binding), resource: { buffer } })),
    });
  }

  writeParams(s) {
    const h = this.scene.header;
    const data = new ArrayBuffer(PARAMS_SIZE);
    const u = new Uint32Array(data);
    const f = new Float32Array(data);
    const tilesX = Math.ceil(s.width / 8);
    u.set([s.width, s.height, s.samples, Math.max(1, Math.floor(Math.sqrt(s.samples))), s.depth, s.lightSamples,
      (s.shadows ? 1 : 0) | 2 | (h.hasHorizon ? 4 : 0), s.seed >>> 0], 0);
    f[8] = s.minWeight;
    u.set([h.lightCount, h.boundedCount, h.unboundedCount, h.texturesOffset, this.pool.slots, tilesX,
      tilesX * Math.ceil(s.height / 8) * 64], 9);
    const c = h.camera;
    const halfW = c.halfHeight * s.width / s.height;
    f.set([...c.position, halfW, ...c.right, c.halfHeight, ...c.up, c.focus, ...c.back, c.aperture,
      ...h.ambient, h.ior, ...h.background], 16);
    u[39] = h.lightsOffset;
    f.set(h.horizon, 40);
    u[43] = h.csgOffset;
    this.device.queue.writeBuffer(this.params, 0, data);
  }

  // Asks for the image to be shown soon; frames are at least FRAME_MS apart.
  requestFrame() {
    this.dirty = true;
    if (!this.presenting) this.presenting = this.presentLoop().finally(() => { this.presenting = null; });
  }

  async presentLoop() {
    while (this.dirty && !this.lost) {
      this.dirty = false;
      const start = performance.now();
      const run = this.run;
      const { width, height } = this;
      const bytes = width * height * 4;
      if (!this.staging || this.staging.size !== bytes) {
        if (this.staging) this.staging.destroy();
        this.staging = this.device.createBuffer({ size: bytes, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST, label: 'staging' });
      }
      const view = new ArrayBuffer(16);
      new Uint32Array(view, 0, 2).set([width, height]);
      new Float32Array(view, 8, 1)[0] = this.gamma > 0 ? 1 / this.gamma : 1;
      this.device.queue.writeBuffer(this.view, 0, view);
      const encoder = this.device.createCommandEncoder();
      const pass = encoder.beginComputePass();
      pass.setPipeline(this.convert);
      pass.setBindGroup(0, this.convertGroup);
      pass.dispatchWorkgroups(Math.ceil(width / 8), Math.ceil(height / 8));
      pass.end();
      encoder.copyBufferToBuffer(this.pixels, 0, this.staging, 0, bytes);
      this.device.queue.submit([encoder.finish()]);
      try {
        await this.staging.mapAsync(GPUMapMode.READ);
      } catch (error) {
        return this.explain(error);
      }
      const rgba = new Uint8ClampedArray(this.staging.getMappedRange().slice(0));
      this.staging.unmap();
      if (run === this.run && this.onFrame) this.onFrame({ width, height, rgba });
      const wait = start + FRAME_MS - performance.now();
      if (this.dirty && !this.flush && wait > 0) await new Promise((resolve) => setTimeout(resolve, wait));
    }
  }

  // Renders `settings` (width, height, samples, depth, lightSamples, shadows,
  // gamma, minWeight, seed) progressively. Calls onFrame({width, height,
  // rgba}) with the image as it fills in and onProgress({done, rays, ms}) with
  // the fraction done, the rays traced (about) and the time taken so far;
  // resolves with 'done' or 'stopped'; then `rays` has their exact number.
  async render(settings, { onFrame, onProgress } = {}) {
    const run = ++this.run;
    const s = settings;
    const trace = await this.tracePipeline(this.scene.header);
    // The last render may still have batches and a frame on their way.
    while (this.settling || this.presenting) await Promise.allSettled([this.settling, this.presenting]);
    if (run !== this.run) return 'stopped';
    this.ensureImage(s.width, s.height);
    this.ensurePool(s);
    if (!this.groups) {
      const [nodes, objects, triangles, normals, materials, misc] = this.scene.buffers;
      const { paths, frames } = this.pool;
      this.groups = {
        trace: this.group(this.traceLayout, { 0: this.params, 1: nodes, 2: objects, 3: triangles, 5: materials, 6: misc,
          7: paths, 9: this.image }),
        shade: this.group(this.shadeLayout, { 0: this.params, 2: objects, 3: triangles, 4: normals, 5: materials, 6: misc,
          7: paths, 8: frames, 9: this.image }),
      };
    }
    this.writeParams(s);
    this.onFrame = onFrame;
    this.gamma = s.gamma;
    this.flush = false;
    this.rays = 0;
    this.settling = this.batches(run, s, trace, onProgress).finally(() => { this.settling = null; });
    const finished = await this.settling;
    if (this.lost) throw new Error(this.lost);
    if (!finished || run !== this.run) return 'stopped';
    this.flush = true;  // the last frame without waiting
    this.requestFrame();
    await this.presenting;
    if (this.lost) throw new Error(this.lost);
    return run === this.run ? 'done' : 'stopped';
  }

  // Sends batches of steps until every path is done; false if stopped.
  async batches(run, s, trace, onProgress) {
    const total = s.width * s.height * s.samples;
    const counters = [];  // buffers to read the image's counters back with
    const inFlight = [];
    const start = performance.now();
    let steps = 1, lastDone = start, done = 0, traced = 0, first = true;
    const settle = async () => {
      const batch = inFlight.shift();
      await batch.ready;
      const now = performance.now();
      const [, paths, low, high, listed] = new Uint32Array(batch.buffer.getMappedRange());
      batch.buffer.unmap();
      counters.push(batch.buffer);
      done = paths;
      traced += batch.steps * listed;  // the exact count only has the paths that are done
      // The GPU had the next batch waiting, so a batch took the time since
      // the last one was done.
      const perStep = Math.max(0.5, now - Math.max(lastDone, batch.submitted)) / batch.steps;
      lastDone = now;
      const wanted = Math.min(batch.steps * 4, Math.round(TARGET_MS / perStep));
      const least = Math.min(batch.steps * 4, MIN_STEPS, Math.floor(SLOW_MS / perStep));
      steps = Math.max(1, Math.min(MAX_STEPS, Math.max(wanted, least)));
      if (run !== this.run) return;
      this.rays = low + high * 2 ** 32;
      this.requestFrame();
      if (onProgress) onProgress({ done: done / total, rays: traced, ms: now - start });
    };
    try {
      while (done < total && run === this.run && !this.lost) {
        const encoder = this.device.createCommandEncoder();
        if (first) {
          encoder.clearBuffer(this.image);
          encoder.clearBuffer(this.pool.paths);  // every slot idle
          first = false;
        }
        const groups = Math.ceil(Math.min(this.pool.slots, total - done) / 64);  // no more than this many paths are left
        for (let i = 0; i < steps; i += GATHER_STEPS) {
          encoder.clearBuffer(this.image, LISTED_OFFSET, 4);
          const pass = encoder.beginComputePass();
          pass.setBindGroup(0, this.groups.shade);
          pass.setPipeline(this.gather);
          pass.dispatchWorkgroups(this.pool.slots / 64);
          for (let j = i; j < Math.min(steps, i + GATHER_STEPS); ++j) {
            pass.setPipeline(this.shade);
            pass.setBindGroup(0, this.groups.shade);
            pass.dispatchWorkgroups(groups);
            pass.setPipeline(trace);
            pass.setBindGroup(0, this.groups.trace);
            pass.dispatchWorkgroups(groups);
          }
          pass.end();
        }
        const buffer = counters.pop() ??
          this.device.createBuffer({ size: IMAGE_HEADER, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST, label: 'counters' });
        encoder.copyBufferToBuffer(this.image, 0, buffer, 0, IMAGE_HEADER);
        this.device.queue.submit([encoder.finish()]);
        const ready = buffer.mapAsync(GPUMapMode.READ);
        ready.catch(() => {});  // handled in settle
        inFlight.push({ buffer, ready, steps, submitted: performance.now() });
        if (inFlight.length === AHEAD) await settle();
        if (this.held) {
          while (inFlight.length) await settle();
          this.onIdle?.();
          await this.held;
          lastDone = performance.now();
        }
      }
      while (inFlight.length) await settle();
    } catch (error) {
      await this.explain(error);
    } finally {
      for (const b of counters) b.destroy();
    }
    return done >= total;
  }

  stop() { ++this.run; }

  // Between these, a render sends nothing new to the GPU. Resolves once the GPU
  // is idle (or the render over).
  hold() {
    this.held ??= new Promise((resolve) => { this.release = () => { this.held = null; resolve(); }; });
    return Promise.race([this.settling, new Promise((resolve) => { this.onIdle = resolve; })]);
  }
  release() {}

  // Waiting for the GPU failed: finds out why, for `lost`.
  async explain(error) {
    await Promise.race([this.device.lost, new Promise((resolve) => setTimeout(resolve, 200))]);
    this.lost ??= error.message;
  }
}
