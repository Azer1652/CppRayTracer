// The WebGPU renderer: runs trace.wgsl over a scene that the WebAssembly
// module flattened (rt_gpu_export, RayTracer/src/render/GpuScene.cpp).
// Each pass adds one sample per pixel to a floating-point image, so the
// picture sharpens while you watch; a pass is split into bands of rows that
// take a few tens of milliseconds each, so the browser stays responsive and
// the GPU's watchdog is never triggered.
//
// The image is shown on an ordinary 2D canvas: a small compute pass converts
// it to 8-bit pixels exactly as the desktop program writes its files, and
// those are read back a few times a second. That costs a little bandwidth,
// but it works wherever WebGPU compute works, also where a WebGPU canvas
// cannot be shown (some Linux drivers, headless browsers in tests).

const CONVERT_WGSL = `
struct View { width: u32, height: u32, split: u32, samples: u32, invGamma: f32 }
@group(0) @binding(0) var<uniform> V: View;
@group(0) @binding(1) var<storage, read> accum: array<vec4f>;
@group(0) @binding(2) var<storage, read_write> pixels: array<u32>;

// The same conversion as Image::toRgb8: clamp to [0, 1], gamma, round.
// Rows above V.split already have one sample more than the rest.
@compute @workgroup_size(8, 8)
fn main(@builtin(global_invocation_id) g: vec3u) {
  if (g.x >= V.width || g.y >= V.height) { return; }
  let i = g.y * V.width + g.x;
  let n = V.samples + select(0u, 1u, g.y < V.split);
  var c = accum[i].rgb / f32(max(n, 1u));
  c = min(select(vec3f(0.0), c, c > vec3f(0.0)), vec3f(1.0));
  if (V.invGamma != 1.0) { c = select(pow(c, vec3f(V.invGamma)), vec3f(0.0), c <= vec3f(0.0)); }
  let b = vec3u(floor(c * 255.0 + 0.5));
  pixels[i] = b.x | (b.y << 8u) | (b.z << 16u) | (255u << 24u);
}`;

const BUFFER_NAMES = ['nodes', 'objects', 'triangles', 'vertices', 'materials', 'misc'];
const PARAMS_SIZE = 176;
const TARGET_MS = 40;   // aim for bands of rows that take about this long
const FRAME_MS = 100;   // show the image at most this often while rendering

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
  const [trace, convert] = await Promise.all([
    device.createComputePipelineAsync({ layout: 'auto', compute: { module, entryPoint: 'main' }, label: 'trace' }),
    device.createComputePipelineAsync({
      layout: 'auto', label: 'convert',
      compute: { module: device.createShaderModule({ code: CONVERT_WGSL, label: 'convert' }), entryPoint: 'main' },
    }),
  ]);
  const name = [adapter.info?.vendor, adapter.info?.architecture, adapter.info?.description].filter(Boolean).join(' ');
  return new GpuRenderer(device, trace, convert, name || 'GPU');
}

class GpuRenderer {
  constructor(device, trace, convert, adapterName) {
    this.device = device;
    this.trace = trace;
    this.convert = convert;
    this.adapterName = adapterName;
    this.params = device.createBuffer({ size: PARAMS_SIZE, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.view = device.createBuffer({ size: 32, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.scene = null;
    this.accum = null;
    this.width = 0;
    this.height = 0;
    this.samplesDone = 0;
    this.run = 0;
    this.lost = null;
    // What the image holds: rows above `split` have `samples` + 1 samples,
    // the rest `samples`. Updated in the same step as each submit, so a
    // conversion encoded later always sees a matching image.
    this.shown = { split: 0, samples: 0 };
    this.presenting = null;
    this.dirty = false;
    this.flush = false;
    device.lost.then((info) => { this.lost = info.message || 'the GPU device was lost'; });
  }

  // header: the JSON of rt_gpu_export; buffers: six ArrayBuffers (BUFFER_NAMES).
  setScene(header, buffers) {
    if (this.scene) for (const b of this.scene.buffers) b.destroy();
    this.scene = null;
    this.bindGroup = null;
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
    if (this.accum && this.width === width && this.height === height) return;
    if (this.accum) {
      this.accum.destroy();
      this.pixels.destroy();
    }
    this.width = width;
    this.height = height;
    this.accum = this.device.createBuffer({
      size: width * height * 16, label: 'accum',
      usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC | GPUBufferUsage.COPY_DST,
    });
    this.pixels = this.device.createBuffer({
      size: width * height * 4, usage: GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_SRC, label: 'pixels',
    });
    this.bindGroup = null;
    this.convertGroup = this.device.createBindGroup({
      layout: this.convert.getBindGroupLayout(0),
      entries: [this.view, this.accum, this.pixels].map((buffer, binding) => ({ binding, resource: { buffer } })),
    });
  }

  writeParams(s, sampleIndex, y0, y1) {
    const h = this.scene.header;
    const data = new ArrayBuffer(PARAMS_SIZE);
    const u = new Uint32Array(data);
    const f = new Float32Array(data);
    const grid = Math.max(1, Math.floor(Math.sqrt(s.samples)));
    u.set([s.width, s.height, sampleIndex, s.samples, grid, s.depth, s.lightSamples,
      (s.shadows ? 1 : 0) | 2 | (h.hasHorizon ? 4 : 0)], 0);
    f[8] = s.minWeight;
    u.set([s.seed >>> 0, h.lightCount, h.boundedCount, h.unboundedCount, h.texturesOffset, y0, y1], 9);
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
      const view = new ArrayBuffer(32);
      new Uint32Array(view, 0, 4).set([width, height, this.shown.split, this.shown.samples]);
      new Float32Array(view, 16, 1)[0] = this.gamma > 0 ? 1 / this.gamma : 1;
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
        if (this.lost) return;
        throw error;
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
  // rgba}) with the image as it fills in and onProgress(samplesDone,
  // fractionOfPass) as it goes; resolves with 'done' or 'stopped'.
  async render(settings, { onFrame, onProgress } = {}) {
    const run = ++this.run;
    if (this.presenting) await this.presenting.catch(() => {});  // a frame of the last render may be on its way
    if (run !== this.run) return 'stopped';
    const s = settings;
    this.ensureImage(s.width, s.height);
    if (!this.bindGroup) {
      this.bindGroup = this.device.createBindGroup({
        layout: this.trace.getBindGroupLayout(0),
        entries: [this.params, ...this.scene.buffers, this.accum].map((buffer, binding) => ({ binding, resource: { buffer } })),
      });
    }
    this.onFrame = onFrame;
    this.samplesDone = 0;
    this.gamma = s.gamma;
    this.flush = false;
    this.shown = { split: 0, samples: 0 };
    // Two bands are kept in flight, so the GPU has the next one while the
    // page hears about the last; a band's time is then the time between two
    // completions.
    let rows = Math.min(s.height, 16);
    const inFlight = [];
    let lastDone = performance.now();
    const settle = async () => {
      const band = inFlight.shift();
      await band.done;
      const now = performance.now();
      const ms = Math.max(0.5, now - Math.max(lastDone, band.submitted));
      lastDone = now;
      if (band.full) rows = Math.max(8, Math.min(s.height, Math.round(band.rows * Math.min(4, TARGET_MS / ms) / 8) * 8));
      if (run !== this.run) return;
      this.samplesDone = band.samplesAfter;
      this.requestFrame();
      if (onProgress) onProgress(band.sample, band.y1 / s.height);
    };
    for (let sample = 0; sample < s.samples; ++sample) {
      for (let y = 0; y < s.height;) {
        if (run !== this.run) return 'stopped';
        if (this.lost) throw new Error(this.lost);
        const y1 = Math.min(s.height, y + rows);
        this.writeParams(s, sample, y, y1);
        const encoder = this.device.createCommandEncoder();
        if (sample === 0 && y === 0) encoder.clearBuffer(this.accum);  // rows not rendered yet show black
        const pass = encoder.beginComputePass();
        pass.setPipeline(this.trace);
        pass.setBindGroup(0, this.bindGroup);
        pass.dispatchWorkgroups(Math.ceil(s.width / 8), Math.ceil((y1 - y) / 8));
        pass.end();
        const submitted = performance.now();
        this.device.queue.submit([encoder.finish()]);
        this.shown = y1 === s.height ? { split: 0, samples: sample + 1 } : { split: y1, samples: sample };
        inFlight.push({ done: this.device.queue.onSubmittedWorkDone(), submitted, rows: y1 - y, full: y1 - y === rows,
          sample, y1, samplesAfter: this.shown.samples });
        y = y1;
        if (inFlight.length === 2) await settle();
      }
    }
    while (inFlight.length) await settle();
    if (run !== this.run) return 'stopped';
    this.flush = true;  // the last frame without waiting
    this.requestFrame();
    await this.presenting;
    if (this.lost) throw new Error(this.lost);
    return run === this.run ? 'done' : 'stopped';
  }

  stop() { ++this.run; }

  // The number of rays traced for the image (the sum of its per-pixel counts).
  async countRays() {
    const size = this.width * this.height * 16;
    const staging = this.device.createBuffer({ size, usage: GPUBufferUsage.MAP_READ | GPUBufferUsage.COPY_DST });
    const encoder = this.device.createCommandEncoder();
    encoder.copyBufferToBuffer(this.accum, 0, staging, 0, size);
    this.device.queue.submit([encoder.finish()]);
    await staging.mapAsync(GPUMapMode.READ);
    const sums = new Float32Array(staging.getMappedRange());
    let rays = 0;
    for (let i = 3; i < sums.length; i += 4) rays += sums[i];
    staging.unmap();
    staging.destroy();
    return rays;
  }
}
