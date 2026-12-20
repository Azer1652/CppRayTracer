// The ray tracer of RayTracer/src/render/Renderer.cpp as a WebGPU compute
// shader. The scene arrives flattened by RayTracer/src/render/GpuScene.cpp,
// whose structs the ones below mirror. One invocation traces one sample of
// one pixel and adds it to `accum`; the page runs one pass per sample.
//
// Differences from the CPU renderer: single precision (so surfaces are left
// with a larger offset), its own random numbers, and at most MAX_SPANS spans
// per CSG span list. Reflections and refractions are traced with an explicit
// stack instead of recursion, so each bounce is still clamped as in 2017.

const BIG: f32 = 1e30;
const NONE: u32 = 0xffffffffu;
const TMIN: f32 = 1e-6;
const MAX_SPANS: u32 = 8u;
const SLOTS: u32 = 5u;          // GpuScene::kMaxCsgStack span lists, plus one for a leaf operand
const SLOT_SIZE: u32 = 16u;     // 2 * MAX_SPANS boundaries
const BVH_STACK: u32 = 48u;
const MAX_FRAMES: u32 = 16u;    // deepest recursion; the page allows 16 bounces
const PI: f32 = 3.14159265358979;

struct Params {
  width: u32, height: u32, sampleIndex: u32, spp: u32,
  grid: u32, maxDepth: u32, lightSamples: u32, flags: u32,   // flags: 1 shadows, 2 clamp each bounce, 4 sky gradient
  minWeight: f32, seed: u32, lightCount: u32, boundedCount: u32,
  unboundedCount: u32, texturesOffset: u32, y0: u32, y1: u32,  // this dispatch renders rows y0 .. y1-1
  camPos: vec3f, halfW: f32,
  camRight: vec3f, halfH: f32,
  camUp: vec3f, focus: f32,
  camBack: vec3f, aperture: f32,
  ambient: vec3f, ior: f32,
  background: vec3f, lightsOffset: u32,
  horizon: vec3f, csgOffset: u32,
}

struct Node { lo: vec3f, a: u32, hi: vec3f, count: u32 }

struct Object { kind: u32, material: u32, a: u32, b: u32, r0: vec4f, r1: vec4f, r2: vec4f }

struct Material {
  ambient: vec3f, specExp: f32,
  diffuse: vec3f, reflectivity: f32,
  specular: vec3f, transparency: f32,
  emissive: vec3f, ior: f32,
  tint: vec3f, flags: u32,          // 1 fresnel, 2 texture, 4 texture is emissive, 8 checker, mapping << 4
  reflectTint: vec3f, texScale: f32,
  texture: u32, checkerScale: f32, checkerFactor: f32, bump: f32,
  bumpScale: f32, pad0: f32, pad1: f32, pad2: f32,
}

@group(0) @binding(0) var<uniform> P: Params;
@group(0) @binding(1) var<storage, read> nodes: array<Node>;
@group(0) @binding(2) var<storage, read> objects: array<Object>;
@group(0) @binding(3) var<storage, read> tris: array<u32>;
@group(0) @binding(4) var<storage, read> verts: array<vec4f>;
@group(0) @binding(5) var<storage, read> materials: array<Material>;
@group(0) @binding(6) var<storage, read> misc: array<u32>;
@group(0) @binding(7) var<storage, read_write> accum: array<vec4f>;

struct Ray { o: vec3f, d: vec3f }

// The closest surface found so far. obj is the leaf primitive (or the mesh
// instance, with tri set); face says which surface of the primitive.
struct Hit { t: f32, obj: u32, face: u32, tri: u32, u: f32, v: f32 }

// ------------------------------------------------------------ random numbers
var<private> rngState: u32;
var<private> rayCount: u32;

fn hash(v: u32) -> u32 {
  let s = v * 747796405u + 2891336453u;
  let w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
  return (w >> 22u) ^ w;
}

fn rand() -> f32 {
  rngState = rngState * 747796405u + 2891336453u;
  var w = ((rngState >> ((rngState >> 28u) + 4u)) ^ rngState) * 277803737u;
  w = (w >> 22u) ^ w;
  return f32(w >> 8u) * (1.0 / 16777216.0);
}

fn sampleDisk(u: f32, v: f32) -> vec2f {
  let a = 2.0 * u - 1.0;
  let b = 2.0 * v - 1.0;
  if (a == 0.0 && b == 0.0) { return vec2f(0.0); }
  var r: f32;
  var phi: f32;
  if (abs(a) > abs(b)) { r = a; phi = (PI / 4.0) * (b / a); }
  else { r = b; phi = (PI / 2.0) - (PI / 4.0) * (a / b); }
  return vec2f(r * cos(phi), r * sin(phi));
}

fn sampleSphere(u: f32, v: f32) -> vec3f {
  let z = 1.0 - 2.0 * u;
  let r = sqrt(max(0.0, 1.0 - z * z));
  let phi = 2.0 * PI * v;
  return vec3f(r * cos(phi), r * sin(phi), z);
}

// ------------------------------------------------------------------ helpers
fn maxComponent(c: vec3f) -> f32 { return max(c.x, max(c.y, c.z)); }

fn surfaceEpsilon(p: vec3f) -> f32 {
  let a = abs(p);
  return 2e-5 * (1.0 + max(a.x, max(a.y, a.z)));
}

fn safeInverse(d: vec3f) -> vec3f {
  let tiny = abs(d) < vec3f(1e-30);
  let inv = 1.0 / select(d, vec3f(1.0), tiny);
  return select(inv, select(vec3f(BIG), vec3f(-BIG), d < vec3f(0.0)), tiny);
}

// Where the ray enters the box within [tmin, tmax], or BIG if it misses.
fn boxEntry(lo: vec3f, hi: vec3f, o: vec3f, inv: vec3f, tmin: f32, tmax: f32) -> f32 {
  let t0 = (lo - o) * inv;
  let t1 = (hi - o) * inv;
  let tn = min(t0, t1);
  let tf = max(t0, t1);
  let a = max(max(tn.x, tn.y), max(tn.z, tmin));
  let b = min(min(tf.x, tf.y), min(tf.z, tmax));
  return select(BIG, a, a <= b);
}

fn toLocalPoint(o: Object, p: vec3f) -> vec3f {
  return vec3f(dot(o.r0.xyz, p) + o.r0.w, dot(o.r1.xyz, p) + o.r1.w, dot(o.r2.xyz, p) + o.r2.w);
}
fn toLocalVector(o: Object, v: vec3f) -> vec3f {
  return vec3f(dot(o.r0.xyz, v), dot(o.r1.xyz, v), dot(o.r2.xyz, v));
}
// Normals go to the world with the inverse transpose of the object's matrix.
fn normalToWorld(o: Object, n: vec3f) -> vec3f {
  return normalize(o.r0.xyz * n.x + o.r1.xyz * n.y + o.r2.xyz * n.z);
}

// ------------------------------------------------------------- primitives
// The inside-interval of a local-space line, as Primitive::localSpan, with
// a face code for each end instead of the normal: 0 sphere, 1 cylinder side,
// 2 cone side, 3 plane, 4 + 2 * axis + (1 at the upper end) for a flat face.
struct Span { ok: bool, t0: f32, t1: f32, f0: u32, f1: u32 }

fn clipSlab(s: ptr<function, Span>, o: f32, d: f32, lo: f32, hi: f32, faceLo: u32) {
  if (abs(d) < 1e-30) {
    if (o < lo || o > hi) { (*s).ok = false; }
    return;
  }
  var ta = (lo - o) / d;
  var tb = (hi - o) / d;
  var fa = faceLo;
  var fb = faceLo + 1u;
  if (ta > tb) {
    let t = ta; ta = tb; tb = t;
    let f = fa; fa = fb; fb = f;
  }
  if (ta > (*s).t0) { (*s).t0 = ta; (*s).f0 = fa; }
  if (tb < (*s).t1) { (*s).t1 = tb; (*s).f1 = fb; }
  if ((*s).t0 > (*s).t1) { (*s).ok = false; }
}

// Interval of t where a line is inside the unit circle (2D), or false.
// Computed from the closest approach, which keeps single precision accurate
// for distant objects.
fn circleSpan(s: ptr<function, Span>, o: vec2f, d: vec2f, face: u32) -> bool {
  let a = dot(d, d);
  let len = sqrt(a);
  let dn = d / len;
  let tc = -dot(o, dn);
  let perp = o + dn * tc;
  let h2 = 1.0 - dot(perp, perp);
  if (h2 < 0.0) { return false; }
  let h = sqrt(h2);
  (*s).t0 = (tc - h) / len;
  (*s).t1 = (tc + h) / len;
  (*s).f0 = face;
  (*s).f1 = face;
  return true;
}

fn localSpan(kind: u32, o: vec3f, d: vec3f) -> Span {
  var s = Span(true, -BIG, BIG, 0u, 0u);
  switch kind {
    case 0u: {  // sphere: radius 1 at the origin
      let a = dot(d, d);
      if (a < 1e-30) { s.ok = false; return s; }
      let len = sqrt(a);
      let dn = d / len;
      let tc = -dot(o, dn);
      let perp = o + dn * tc;
      let h2 = 1.0 - dot(perp, perp);
      if (h2 < 0.0) { s.ok = false; return s; }
      let h = sqrt(h2);
      s.t0 = (tc - h) / len;
      s.t1 = (tc + h) / len;
    }
    case 1u: {  // box: -1 .. 1 on every axis
      clipSlab(&s, o.x, d.x, -1.0, 1.0, 4u);
      clipSlab(&s, o.y, d.y, -1.0, 1.0, 6u);
      clipSlab(&s, o.z, d.z, -1.0, 1.0, 8u);
      s.ok = s.ok && s.t0 > -BIG && s.t1 < BIG;
    }
    case 2u: {  // cylinder: radius 1 around z, 0 <= z <= 1
      let a = d.x * d.x + d.y * d.y;
      if (a < 1e-12 * dot(d, d)) {
        if (o.x * o.x + o.y * o.y > 1.0) { s.ok = false; return s; }
      } else if (!circleSpan(&s, o.xy, d.xy, 1u)) {
        s.ok = false;
        return s;
      }
      clipSlab(&s, o.z, d.z, 0.0, 1.0, 8u);
    }
    case 3u: {  // cone: apex at the origin, radius 1 at z = 1, with a base
      let a = d.x * d.x + d.y * d.y - d.z * d.z;
      let b = 2.0 * (o.x * d.x + o.y * d.y - o.z * d.z);
      let c = o.x * o.x + o.y * o.y - o.z * o.z;
      var pieces = 0u;
      var u0 = array<f32, 2>(-BIG, -BIG);
      var u1 = array<f32, 2>(BIG, BIG);
      if (abs(a) < 1e-7 * dot(d, d)) {
        if (abs(b) < 1e-30) {
          if (c > 0.0) { s.ok = false; return s; }
          pieces = 1u;
        } else {
          let r = -c / b;
          if (b > 0.0) { u1[0] = r; } else { u0[0] = r; }
          pieces = 1u;
        }
      } else {
        let disc = b * b - 4.0 * a * c;
        if (disc < 0.0) {
          if (a > 0.0) { s.ok = false; return s; }
          pieces = 1u;
        } else {
          let root = sqrt(disc);
          var r1 = (-b - root) / (2.0 * a);
          var r2 = (-b + root) / (2.0 * a);
          if (r1 > r2) { let t = r1; r1 = r2; r2 = t; }
          if (a > 0.0) {
            u0[0] = r1; u1[0] = r2; pieces = 1u;
          } else {
            u1[0] = r1; u0[1] = r2; pieces = 2u;
          }
        }
      }
      var z = Span(true, -BIG, BIG, 0u, 0u);
      clipSlab(&z, o.z, d.z, 0.0, 1.0, 8u);
      if (!z.ok) { s.ok = false; return s; }
      var best = -1.0;
      s.ok = false;
      for (var i = 0u; i < pieces; i++) {
        var p = Span(true, u0[i], u1[i], 2u, 2u);
        if (z.t0 > p.t0) { p.t0 = z.t0; p.f0 = z.f0; }
        if (z.t1 < p.t1) { p.t1 = z.t1; p.f1 = z.f1; }
        if (p.t0 > p.t1) { continue; }
        if (o.z + d.z * (0.5 * (p.t0 + p.t1)) < -1e-6) { continue; }  // lower nappe
        if (p.t1 - p.t0 > best) { best = p.t1 - p.t0; s = p; }
      }
      s.ok = s.ok && s.t0 > -BIG && s.t1 < BIG;
    }
    default: {  // plane: the half-space y <= 0
      s.f0 = 3u;
      s.f1 = 3u;
      if (abs(d.y) < 1e-30) {
        if (o.y > 0.0) { s.ok = false; }
      } else {
        let t = -o.y / d.y;
        if (d.y > 0.0) { s.t1 = t; } else { s.t0 = t; }
      }
    }
  }
  return s;
}

fn faceNormal(face: u32, p: vec3f) -> vec3f {
  switch face {
    case 0u: { return p; }
    case 1u: { return vec3f(p.x, p.y, 0.0); }
    case 2u: { return vec3f(p.x, p.y, -p.z); }
    case 3u: { return vec3f(0.0, 1.0, 0.0); }
    default: {
      var n = vec3f(0.0);
      n[(face - 4u) / 2u] = select(-1.0, 1.0, (face & 1u) == 1u);
      return n;
    }
  }
}

// ----------------------------------------------------------------------- CSG
// Span lists for the CSG programs: SLOTS lists of up to MAX_SPANS spans.
// Boundary 2i of a list is where span i is entered, 2i + 1 where it is left;
// its id is leaf * 16 + face.
var<private> spanT: array<f32, 80>;   // SLOTS * SLOT_SIZE
var<private> spanId: array<u32, 80>;
var<private> spanN: array<u32, 5>;
var<private> outT: array<f32, 16>;
var<private> outId: array<u32, 16>;

// Puts a leaf's span into a slot, keeping only what can matter in (tmin, tmax).
fn loadLeaf(slot: u32, leaf: u32, ray: Ray, tmin: f32, tmax: f32) {
  let o = objects[leaf];
  let s = localSpan(o.kind, toLocalPoint(o, ray.o), toLocalVector(o, ray.d));
  spanN[slot] = 0u;
  if (s.ok && s.t1 > tmin && s.t0 < tmax) {
    let base = slot * SLOT_SIZE;
    spanT[base] = s.t0;
    spanId[base] = leaf * 16u + s.f0;
    spanT[base + 1u] = s.t1;
    spanId[base + 1u] = leaf * 16u + s.f1;
    spanN[slot] = 1u;
  }
}

fn inside(op: u32, a: bool, b: bool) -> bool {
  switch op {
    case 1u: { return a || b; }
    case 2u: { return a && !b; }
    default: { return a && b; }
  }
}

// Combines the lists in slots k and k + 1 into slot k (Csg::combine).
fn combine(op: u32, k: u32) {
  let na = spanN[k] * 2u;
  let nb = spanN[k + 1u] * 2u;
  let ba = k * SLOT_SIZE;
  let bb = ba + SLOT_SIZE;
  var ia = 0u;
  var ib = 0u;
  var inA = false;
  var inB = false;
  var state = false;
  var n = 0u;
  var curT = 0.0;
  var curId = 0u;
  loop {
    if (ia >= na && ib >= nb) { break; }
    var takeA: bool;
    if (ib >= nb) {
      takeA = true;
    } else if (ia >= na) {
      takeA = false;
    } else {
      let tA = spanT[ba + ia];
      let tB = spanT[bb + ib];
      // At equal t, entries before exits, and a before b.
      takeA = tA < tB || (tA == tB && ((ia & 1u) == 0u || (ib & 1u) == 1u));
    }
    var t: f32;
    var id: u32;
    if (takeA) {
      t = spanT[ba + ia]; id = spanId[ba + ia]; inA = (ia & 1u) == 0u; ia++;
    } else {
      t = spanT[bb + ib]; id = spanId[bb + ib]; inB = (ib & 1u) == 0u; ib++;
    }
    let now = inside(op, inA, inB);
    if (now == state) { continue; }
    state = now;
    if (now) {
      curT = t;
      curId = id;
    } else {
      let sliver = 4e-6 * (1.0 + abs(curT));  // gaps and slivers this thin are rounding errors
      if (t - curT > sliver) {
        if (n > 0u && curT - outT[2u * n - 1u] <= sliver) {
          outT[2u * n - 1u] = t;
          outId[2u * n - 1u] = id;
        } else if (n < MAX_SPANS) {
          outT[2u * n] = curT; outId[2u * n] = curId;
          outT[2u * n + 1u] = t; outId[2u * n + 1u] = id;
          n++;
        }
      }
    }
  }
  for (var i = 0u; i < 2u * n; i++) {
    spanT[ba + i] = outT[i];
    spanId[ba + i] = outId[i];
  }
  spanN[k] = n;
}

fn intersectCsg(o: Object, ray: Ray, tmin: f32, hit: ptr<function, Hit>) {
  var top = 0u;  // lists on the stack
  for (var i = 0u; i < o.b; i++) {
    let word = misc[P.csgOffset + o.a + i];
    let op = word >> 29u;
    let leaf = word & 0x1fffffffu;
    if (op == 0u) {
      loadLeaf(top, leaf, ray, tmin, (*hit).t);
      top++;
    } else if (op >= 5u) {
      if (spanN[top - 1u] == 0u && op != 5u) { continue; }  // nothing left to subtract from or intersect
      loadLeaf(top, leaf, ray, tmin, (*hit).t);
      combine(op - 4u, top - 1u);
    } else {
      combine(op, top - 2u);
      top--;
    }
  }
  let n = spanN[0] * 2u;
  for (var i = 0u; i < n; i++) {
    let t = spanT[i];
    if (t >= (*hit).t) { return; }
    if (t > tmin) {
      *hit = Hit(t, spanId[i] / 16u, spanId[i] % 16u, NONE, 0.0, 0.0);
      return;
    }
  }
}

// --------------------------------------------------------------------- meshes
fn intersectMesh(index: u32, o: Object, ray: Ray, tmin: f32, hit: ptr<function, Hit>) {
  if (o.a == NONE) { return; }
  let lo = toLocalPoint(o, ray.o);
  let ld = toLocalVector(o, ray.d);
  let inv = safeInverse(ld);
  var stackNode: array<u32, BVH_STACK>;
  var stackT: array<f32, BVH_STACK>;
  let root = nodes[o.a];
  let t0 = boxEntry(root.lo, root.hi, lo, inv, tmin, (*hit).t);
  if (t0 >= BIG) { return; }
  stackNode[0] = o.a;
  stackT[0] = t0;
  var sp = 1u;
  loop {
    if (sp == 0u) { break; }
    sp--;
    if (stackT[sp] > (*hit).t) { continue; }
    let ni = stackNode[sp];
    let n = nodes[ni];
    if (n.count > 0u) {
      for (var k = n.a; k < n.a + n.count; k++) {
        // Moller-Trumbore, with a hair of tolerance so rays do not slip
        // between neighbouring triangles.
        let b = k * 6u;
        let p0 = verts[tris[b]].xyz;
        let e1 = verts[tris[b + 1u]].xyz - p0;
        let e2 = verts[tris[b + 2u]].xyz - p0;
        let pv = cross(ld, e2);
        let det = dot(e1, pv);
        if (det == 0.0) { continue; }
        let invDet = 1.0 / det;
        let tv = lo - p0;
        let u = dot(tv, pv) * invDet;
        if (u < -1e-6 || u > 1.000001) { continue; }
        let qv = cross(tv, e1);
        let v = dot(ld, qv) * invDet;
        if (v < -1e-6 || u + v > 1.000001) { continue; }
        let t = dot(e2, qv) * invDet;
        if (t <= tmin || t >= (*hit).t) { continue; }
        *hit = Hit(t, index, 0u, k, u, v);
      }
      continue;
    }
    let left = ni + 1u;
    let right = n.a;
    let tl = boxEntry(nodes[left].lo, nodes[left].hi, lo, inv, tmin, (*hit).t);
    let tr = boxEntry(nodes[right].lo, nodes[right].hi, lo, inv, tmin, (*hit).t);
    if (sp + 2u > BVH_STACK) { continue; }
    if (tl < BIG && tr < BIG) {
      if (tl <= tr) {
        stackNode[sp] = right; stackT[sp] = tr; stackNode[sp + 1u] = left; stackT[sp + 1u] = tl;
      } else {
        stackNode[sp] = left; stackT[sp] = tl; stackNode[sp + 1u] = right; stackT[sp + 1u] = tr;
      }
      sp += 2u;
    } else if (tl < BIG) {
      stackNode[sp] = left; stackT[sp] = tl; sp++;
    } else if (tr < BIG) {
      stackNode[sp] = right; stackT[sp] = tr; sp++;
    }
  }
}

// ---------------------------------------------------------------------- scene
fn intersectObject(index: u32, ray: Ray, tmin: f32, hit: ptr<function, Hit>) {
  let o = objects[index];
  if (o.kind <= 4u) {
    let s = localSpan(o.kind, toLocalPoint(o, ray.o), toLocalVector(o, ray.d));
    if (!s.ok) { return; }
    if (s.t0 > tmin && s.t0 < (*hit).t) {
      *hit = Hit(s.t0, index, s.f0, NONE, 0.0, 0.0);
    } else if (s.t1 > tmin && s.t1 < (*hit).t) {
      *hit = Hit(s.t1, index, s.f1, NONE, 0.0, 0.0);
    }
  } else if (o.kind == 5u) {
    intersectCsg(o, ray, tmin, hit);
  } else {
    intersectMesh(index, o, ray, tmin, hit);
  }
}

fn intersectScene(ray: Ray, tmin: f32, tmax: f32) -> Hit {
  var hit = Hit(tmax, NONE, 0u, NONE, 0.0, 0.0);
  if (P.boundedCount > 0u) {
    let inv = safeInverse(ray.d);
    var stackNode: array<u32, BVH_STACK>;
    var stackT: array<f32, BVH_STACK>;
    let t0 = boxEntry(nodes[0].lo, nodes[0].hi, ray.o, inv, tmin, tmax);
    var sp = 0u;
    if (t0 < BIG) { stackNode[0] = 0u; stackT[0] = t0; sp = 1u; }
    loop {
      if (sp == 0u) { break; }
      sp--;
      if (stackT[sp] > hit.t) { continue; }
      let ni = stackNode[sp];
      let n = nodes[ni];
      if (n.count > 0u) {
        for (var i = n.a; i < n.a + n.count; i++) { intersectObject(i, ray, tmin, &hit); }
        continue;
      }
      let left = ni + 1u;
      let right = n.a;
      let tl = boxEntry(nodes[left].lo, nodes[left].hi, ray.o, inv, tmin, hit.t);
      let tr = boxEntry(nodes[right].lo, nodes[right].hi, ray.o, inv, tmin, hit.t);
      if (sp + 2u > BVH_STACK) { continue; }
      if (tl < BIG && tr < BIG) {
        if (tl <= tr) {
          stackNode[sp] = right; stackT[sp] = tr; stackNode[sp + 1u] = left; stackT[sp + 1u] = tl;
        } else {
          stackNode[sp] = left; stackT[sp] = tl; stackNode[sp + 1u] = right; stackT[sp + 1u] = tr;
        }
        sp += 2u;
      } else if (tl < BIG) {
        stackNode[sp] = left; stackT[sp] = tl; sp++;
      } else if (tr < BIG) {
        stackNode[sp] = right; stackT[sp] = tr; sp++;
      }
    }
  }
  for (var i = P.boundedCount; i < P.boundedCount + P.unboundedCount; i++) {
    intersectObject(i, ray, tmin, &hit);
  }
  return hit;
}

struct Surface { normal: vec3f, local: vec3f, localNormal: vec3f, material: u32 }

fn surfaceAt(ray: Ray, h: Hit) -> Surface {
  let o = objects[h.obj];
  let local = toLocalPoint(o, ray.o) + toLocalVector(o, ray.d) * h.t;
  if (h.tri != NONE) {
    let b = h.tri * 6u;
    let p0 = verts[tris[b]].xyz;
    let geometric = normalize(cross(verts[tris[b + 1u]].xyz - p0, verts[tris[b + 2u]].xyz - p0));
    var n = geometric;
    let n0 = tris[b + 3u];
    let n1 = tris[b + 4u];
    let n2 = tris[b + 5u];
    if (n0 != NONE && n1 != NONE && n2 != NONE) {
      let s = verts[n0].xyz * (1.0 - h.u - h.v) + verts[n1].xyz * h.u + verts[n2].xyz * h.v;
      if (dot(s, s) > 1e-24) {
        n = normalize(s);
        if (dot(n, geometric) < 0.0) { n = -n; }
      }
    }
    return Surface(normalToWorld(o, n), local, n, o.material);
  }
  let ln = faceNormal(h.face, local);
  var s = Surface(normalToWorld(o, ln), local, normalize(ln), o.material);
  if (o.b == 1u) {  // a surface of a subtracted solid faces the other way
    s.normal = -s.normal;
    s.localNormal = -s.localNormal;
  }
  return s;
}

fn background(d: vec3f) -> vec3f {
  if ((P.flags & 4u) == 0u) { return P.background; }
  return mix(P.horizon, P.background, sqrt(clamp(d.y, 0.0, 1.0)));
}

// ------------------------------------------------------------------- shading
fn texel(base: u32, w: i32, h: i32, x: i32, y: i32, wrap: bool) -> vec3f {
  var xx = clamp(x, 0, w - 1);
  if (wrap) { xx = ((x % w) + w) % w; }
  let yy = clamp(y, 0, h - 1);
  return unpack4x8unorm(misc[base + u32(yy * w + xx)]).rgb;
}

// Bilinear lookup, as Texture::sample.
fn sampleTexture(index: u32, uIn: f32, v: f32, wrap: bool) -> vec3f {
  let header = P.texturesOffset + 4u * index;
  let base = misc[header];
  let w = i32(misc[header + 1u]);
  let h = i32(misc[header + 2u]);
  if (w <= 0 || h <= 0) { return vec3f(1.0, 0.0, 1.0); }
  var u = uIn;
  if (wrap) { u = u - floor(u); }
  let fx = u * f32(w) - 0.5;
  let fy = (1.0 - v) * f32(h) - 0.5;
  let x0 = i32(floor(fx));
  let y0 = i32(floor(fy));
  let ax = fx - floor(fx);
  let ay = fy - floor(fy);
  let c00 = texel(base, w, h, x0, y0, wrap);
  let c10 = texel(base, w, h, x0 + 1, y0, wrap);
  let c01 = texel(base, w, h, x0, y0 + 1, wrap);
  let c11 = texel(base, w, h, x0 + 1, y0 + 1, wrap);
  return mix(mix(c00, c10, ax), mix(c01, c11, ax), ay);
}

fn textureColor(m: Material, s: Surface) -> vec3f {
  let p = s.local;
  var u = 0.0;
  var v = 0.0;
  var wrap = m.texScale != 1.0;
  let mapping = (m.flags >> 4u) & 3u;
  switch mapping {
    case 0u: {  // planar
      u = (p.z + 1.0) / 2.0;
      v = (p.y + 1.0) / 2.0;
    }
    case 1u: {  // box
      let n = abs(s.localNormal);
      if (n.x >= n.y && n.x >= n.z) { u = (p.z + 1.0) / 2.0; v = (p.y + 1.0) / 2.0; }
      else if (n.y >= n.z) { u = (p.x + 1.0) / 2.0; v = (p.z + 1.0) / 2.0; }
      else { u = (p.x + 1.0) / 2.0; v = (p.y + 1.0) / 2.0; }
    }
    case 2u: {  // spherical
      var d = vec3f(0.0);
      if (dot(p, p) > 0.0) { d = normalize(p); }
      u = 0.5 + atan2(d.x, d.z) / (2.0 * PI);
      v = 0.5 + asin(clamp(d.y, -1.0, 1.0)) / PI;
      wrap = true;
    }
    default: {  // cylindrical
      u = 0.5 + atan2(p.y, p.x) / (2.0 * PI);
      v = p.z;
      wrap = true;
    }
  }
  return sampleTexture(m.texture, u * m.texScale, v * m.texScale, wrap);
}

// Gradient of the procedural ripples (rippleGradient in Renderer.cpp).
fn rippleGradient(p: vec3f, scale: f32) -> vec3f {
  var dx = array<f32, 6>(0.80, -0.45, 0.97, -0.70, 0.20, -0.93);
  var dz = array<f32, 6>(0.60, 0.89, -0.24, -0.71, 0.98, 0.37);
  var freq = array<f32, 6>(1.00, 1.73, 2.91, 4.37, 6.13, 8.71);
  var amp = array<f32, 6>(1.00, 0.55, 0.33, 0.21, 0.14, 0.09);
  var phase = array<f32, 6>(0.0, 1.7, 4.1, 2.3, 5.5, 0.9);
  var g = vec3f(0.0);
  for (var i = 0; i < 6; i++) {
    let k = freq[i] * scale;
    let c = amp[i] * cos(k * (dx[i] * p.x + dz[i] * p.z) + phase[i]) * k;
    g.x += c * dx[i];
    g.z += c * dz[i];
    g.y += 0.3 * amp[i] * k * cos(k * p.y + phase[i]);
  }
  return g;
}

// Light that gets through to a light source: transparent objects pass some.
fn transmittance(origin: vec3f, dir: vec3f, maxDist: f32) -> vec3f {
  var t = vec3f(1.0);
  let ray = Ray(origin, dir);
  var tmin = TMIN;
  for (var i = 0; i < 32; i++) {
    rayCount++;
    let h = intersectScene(ray, tmin, maxDist);
    if (h.obj == NONE) { return t; }
    let mi = objects[h.obj].material;
    let transparency = materials[mi].transparency;
    if (transparency <= 0.0) { return vec3f(0.0); }
    t *= materials[mi].tint * transparency;
    if (maxComponent(t) < 1e-3) { return vec3f(0.0); }
    tmin = h.t + surfaceEpsilon(ray.o + ray.d * h.t);
  }
  return t;
}

// Local shading at a hit, plus up to two rays still to trace (reflection
// first, then refraction) with the factors their colours are added with.
struct Shaded {
  color: vec3f, count: u32,
  o0: vec3f, w0: f32, d0: vec3f, c0: vec3f,
  o1: vec3f, w1: f32, d1: vec3f, c1: vec3f,
}

fn shade(ray: Ray, h: Hit, depth: u32, weight: f32) -> Shaded {
  var res: Shaded;
  res.count = 0u;
  let s = surfaceAt(ray, h);
  let m = materials[s.material];
  let p = ray.o + ray.d * h.t;
  let entering = dot(ray.d, s.normal) < 0.0;
  let ng = select(-s.normal, s.normal, entering);  // geometric normal facing the viewer
  let view = -ray.d;
  var n = ng;
  if (m.bump > 0.0) {
    let g = rippleGradient(p, m.bumpScale);
    let perturbed = normalize(ng - (g - ng * dot(g, ng)) * m.bump);
    if (dot(perturbed, view) > 0.02) { n = perturbed; }
  }
  let eps = surfaceEpsilon(p);

  var diffuse = m.diffuse;
  var emissive = m.emissive;
  if ((m.flags & 2u) != 0u) {
    let tex = textureColor(m, s);
    if ((m.flags & 4u) != 0u) { emissive = tex; } else { diffuse = tex; }
  }

  var color = emissive + P.ambient * m.ambient;
  for (var li = 0u; li < P.lightCount; li++) {
    let lb = P.lightsOffset + 8u * li;
    let lpos = vec3f(bitcast<f32>(misc[lb]), bitcast<f32>(misc[lb + 1u]), bitcast<f32>(misc[lb + 2u]));
    let radius = bitcast<f32>(misc[lb + 3u]);
    let lcolor = vec3f(bitcast<f32>(misc[lb + 4u]), bitcast<f32>(misc[lb + 5u]), bitcast<f32>(misc[lb + 6u]));
    let samples = select(1u, P.lightSamples, radius > 0.0);
    var sum = vec3f(0.0);
    for (var si = 0u; si < samples; si++) {
      var lp = lpos;
      if (radius > 0.0) {
        let su = rand();
        let sv = rand();
        lp += sampleSphere(su, sv) * radius;
      }
      let toLight = lp - p;
      let dist = length(toLight);
      if (dist <= 0.0) { continue; }
      let l = toLight / dist;
      let ndl = dot(n, l);
      if (ndl <= 0.0 || dot(ng, l) <= 0.0) { continue; }
      var visibility = vec3f(1.0);
      if ((P.flags & 1u) != 0u) {
        visibility = transmittance(p + ng * eps, l, dist);
        if (maxComponent(visibility) <= 0.0) { continue; }
      }
      var c = diffuse * ndl;  // Lambert
      let ndh = dot(n, normalize(l + view));
      if (ndh > 0.0) { c += m.specular * pow(ndh, m.specExp); }  // Blinn-Phong highlight
      sum += c * lcolor * visibility;
    }
    color += sum / f32(samples);
  }

  if ((m.flags & 8u) != 0u) {  // 3D checkerboard
    let q = floor(p * m.checkerScale + vec3f(1e-4));
    let cell = i32(q.x) + i32(q.y) + i32(q.z);
    if ((cell & 1) != 0) { color *= m.checkerFactor; }
  }
  res.color = color;

  if (depth > 0u) {
    var kr = m.reflectivity;
    var kt = m.transparency;
    var refracted = vec3f(0.0);
    if (kt > 0.0) {
      let n1 = select(m.ior, P.ior, entering);
      let n2 = select(P.ior, m.ior, entering);
      let eta = n1 / n2;
      let cosi = clamp(-dot(n, ray.d), 0.0, 1.0);
      let k = 1.0 - eta * eta * (1.0 - cosi * cosi);
      if (k < 0.0) {
        kr += kt;  // total internal reflection
        kt = 0.0;
      } else {
        let cost = sqrt(k);
        refracted = normalize(ray.d * eta + n * (eta * cosi - cost));  // Snell's law
        if ((m.flags & 1u) != 0u) {
          let r0 = ((n1 - n2) / (n1 + n2)) * ((n1 - n2) / (n1 + n2));
          let c = select(cost, cosi, n1 <= n2);
          let q = 1.0 - c;
          let f = r0 + (1.0 - r0) * q * q * q * q * q;  // Schlick
          kr += kt * f;
          kt *= 1.0 - f;
        }
      }
    }
    let wr = weight * kr * maxComponent(m.reflectTint);
    let wt = weight * kt * maxComponent(m.tint);
    if (kr > 1e-3 && wr >= P.minWeight) {
      var dir = reflect(ray.d, n);
      if (dot(dir, ng) <= 0.0) { dir = reflect(ray.d, ng); }
      res.o0 = p + ng * eps;
      res.d0 = dir;
      res.c0 = kr * m.reflectTint;
      res.w0 = wr;
      res.count = 1u;
    }
    if (kt > 1e-3 && wt >= P.minWeight) {
      var dir = refracted;
      if (dot(dir, ng) >= 0.0) { dir = ray.d; }  // a ripple pushed it res of the surface
      if (res.count == 0u) {
        res.o0 = p - ng * eps; res.d0 = dir; res.c0 = kt * m.tint; res.w0 = wt;
      } else {
        res.o1 = p - ng * eps; res.d1 = dir; res.c1 = kt * m.tint; res.w1 = wt;
      }
      res.count += 1u;
    }
  }
  return res;
}

fn finishColor(c: vec3f) -> vec3f {
  if ((P.flags & 2u) != 0u) { return min(c, vec3f(1.0)); }
  return c;
}

// Renderer::trace without recursion. A frame is a surface whose reflected
// and refracted rays are being traced; its colour is complete (and clamped)
// once both have returned.
struct Frame {
  acc: vec3f, depth: u32,
  coef: vec3f, pending: u32,
  pCoef: vec3f, pWeight: f32,
  pOrigin: vec3f, pDir: vec3f,
}

fn radiance(primary: Ray) -> vec3f {
  var frames: array<Frame, MAX_FRAMES>;
  var sp = 0u;
  var ray = primary;
  var depth = min(P.maxDepth, MAX_FRAMES);
  var weight = 1.0;
  var ret = vec3f(0.0);
  loop {
    rayCount++;
    let h = intersectScene(ray, TMIN, BIG);
    if (h.obj == NONE) {
      ret = background(ray.d);
    } else {
      let r = shade(ray, h, depth, weight);
      if (r.count == 0u) {
        ret = finishColor(r.color);
      } else {
        frames[sp] = Frame(r.color, depth - 1u, r.c0, select(0u, 1u, r.count == 2u), r.c1, r.w1, r.o1, r.d1);
        sp++;
        ray = Ray(r.o0, r.d0);
        depth -= 1u;
        weight = r.w0;
        continue;
      }
    }
    // A ray is finished: hand its colour to the surface that sent it.
    loop {
      if (sp == 0u) { return ret; }
      let i = sp - 1u;
      frames[i].acc += frames[i].coef * ret;
      if (frames[i].pending == 1u) {
        frames[i].pending = 0u;
        frames[i].coef = frames[i].pCoef;
        ray = Ray(frames[i].pOrigin, frames[i].pDir);
        depth = frames[i].depth;
        weight = frames[i].pWeight;
        break;
      }
      ret = finishColor(frames[i].acc);
      sp = i;
    }
  }
}

fn cameraRay(px: f32, py: f32, lensU: f32, lensV: f32) -> Ray {
  let x = -P.halfW + px * (2.0 * P.halfW / f32(P.width));
  let y = P.halfH - py * (2.0 * P.halfH / f32(P.height));
  let dir = normalize(-P.camBack + P.camRight * x + P.camUp * y);
  if (P.aperture <= 0.0) { return Ray(P.camPos, dir); }
  // Thin lens: all rays through the same pixel meet on the focal plane.
  let focal = P.camPos + dir * (P.focus / dot(dir, -P.camBack));
  let disk = sampleDisk(lensU, lensV);
  let origin = P.camPos + (P.camRight * disk.x + P.camUp * disk.y) * P.aperture;
  return Ray(origin, normalize(focal - origin));
}

@compute @workgroup_size(8, 8)
fn main(@builtin(global_invocation_id) gid: vec3u) {
  let x = gid.x;
  let y = gid.y + P.y0;
  if (x >= P.width || y >= P.y1) { return; }
  rngState = hash(x ^ hash(y ^ hash(P.sampleIndex ^ hash(P.seed))));
  rayCount = 0u;
  var px = f32(x) + 0.5;
  var py = f32(y) + 0.5;
  if (P.spp > 1u) {
    // Stratified samples (jittered grid), taken in a scrambled order so that
    // the image is unbiased after every pass, not just the last.
    let s = (P.sampleIndex * 7919u + 13u) % P.spp;
    let g = P.grid;
    if (s < g * g) {
      px = f32(x) + (f32(s % g) + rand()) / f32(g);
      py = f32(y) + (f32(s / g) + rand()) / f32(g);
    } else {
      px = f32(x) + rand();
      py = f32(y) + rand();
    }
  }
  let lensU = rand();
  let lensV = rand();
  let c = radiance(cameraRay(px, py, lensU, lensV));
  let i = y * P.width + x;
  let value = vec4f(c, f32(rayCount));
  if (P.sampleIndex == 0u) { accum[i] = value; } else { accum[i] += value; }
}
