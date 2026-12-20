// The ray tracer of RayTracer/src/render/Renderer.cpp as a WebGPU compute
// shader. The scene arrives flattened by RayTracer/src/render/GpuScene.cpp,
// whose structs the ones below mirror. One invocation traces one sample of
// one pixel and adds it to `accum`; the page runs one pass per sample.
//
// Differences from the CPU renderer: single precision (so surfaces are left
// with a larger offset), its own random numbers, and at most MAX_SPANS spans
// per CSG span list. Reflections and refractions are traced with an explicit
// stack instead of recursion, so each bounce is still clamped as in 2017.
//
// Written for the GPU: there is one call of trace() in the whole shader, and
// every ray goes through it (camera rays, reflections, refractions, shadow
// rays), so the traversal is compiled once and the threads of a group meet
// there; shading is a small state machine around it. trace() walks the
// scene's BVH and the meshes' BVHs in one loop with one stack. Shadow rays
// look for any surface rather than the closest: an opaque one ends them, a
// transparent one dims the light (in any order, the product is the same).

const BIG: f32 = 1e30;
const NONE: u32 = 0xffffffffu;
const TMIN: f32 = 1e-6;
const MAX_SPANS: u32 = 8u;
const SLOTS: u32 = 5u;          // GpuScene::kMaxCsgStack span lists, plus one for a leaf operand
const SLOT_SIZE: u32 = 16u;     // 2 * MAX_SPANS boundaries
const MERGED: u32 = 80u;        // SLOTS * SLOT_SIZE: where combine() builds its result
// GpuScene::kMaxTraversalStack. Deep enough for every scene here (Temple
// needs at most 43), and over 256 bytes: some drivers keep smaller arrays in
// registers, which for this one would halve the threads a GPU core can run.
const STACK: u32 = 72u;
const MAX_FRAMES: u32 = 16u;    // deepest recursion; the page allows 16 bounces
const PI: f32 = 3.14159265358979;

// Stack entries of trace(): a node index and what it is.
const TAG_SCENE: u32 = 0x00000000u;    // a node of the scene's BVH
const TAG_MESH: u32 = 0x40000000u;     // a node of the BVH of the mesh being visited
const TAG_INSTANCE: u32 = 0x80000000u; // a mesh object still to visit
const TAG_RESTORE: u32 = 0xc0000000u;  // done with a mesh: back to the world ray
const TAG_MASK: u32 = 0xc0000000u;
const INDEX_MASK: u32 = 0x3fffffffu;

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
      // Up to two pieces of the double cone, (a0, a1) and (b0, b1).
      var pieces = 0u;
      var a0 = -BIG;
      var a1 = BIG;
      var b0 = -BIG;
      let b1 = BIG;
      if (abs(a) < 1e-7 * dot(d, d)) {
        if (abs(b) < 1e-30) {
          if (c > 0.0) { s.ok = false; return s; }
          pieces = 1u;
        } else {
          let r = -c / b;
          if (b > 0.0) { a1 = r; } else { a0 = r; }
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
            a0 = r1; a1 = r2; pieces = 1u;
          } else {
            a1 = r1; b0 = r2; pieces = 2u;
          }
        }
      }
      var z = Span(true, -BIG, BIG, 0u, 0u);
      clipSlab(&z, o.z, d.z, 0.0, 1.0, 8u);
      if (!z.ok) { s.ok = false; return s; }
      var best = -1.0;
      s.ok = false;
      for (var i = 0u; i < pieces; i++) {
        var p = Span(true, select(a0, b0, i == 1u), select(a1, b1, i == 1u), 2u, 2u);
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
// Span lists for the CSG programs: SLOTS lists of up to MAX_SPANS spans,
// then room for the list combine() is building. Boundary 2i of a list is
// where span i is entered, 2i + 1 where it is left; its id is leaf * 16 + face.
var<private> spanT: array<f32, 96>;
var<private> spanId: array<u32, 96>;
var<private> spanN: array<u32, 5>;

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
        if (n > 0u && curT - spanT[MERGED + 2u * n - 1u] <= sliver) {
          spanT[MERGED + 2u * n - 1u] = t;
          spanId[MERGED + 2u * n - 1u] = id;
        } else if (n < MAX_SPANS) {
          spanT[MERGED + 2u * n] = curT; spanId[MERGED + 2u * n] = curId;
          spanT[MERGED + 2u * n + 1u] = t; spanId[MERGED + 2u * n + 1u] = id;
          n++;
        }
      }
    }
  }
  for (var i = 0u; i < 2u * n; i++) {
    spanT[ba + i] = spanT[MERGED + i];
    spanId[ba + i] = spanId[MERGED + i];
  }
  spanN[k] = n;
}

// --------------------------------------------------------------- the query
// What a shadow ray lets through, and whether something opaque blocked it.
var<private> shadowLight: vec3f;
var<private> occluded: bool;

// A shadow ray passes through a surface of `obj`.
fn passThrough(obj: u32) {
  let m = objects[obj].material;
  let transparency = materials[m].transparency;
  if (transparency <= 0.0) {
    occluded = true;
    return;
  }
  shadowLight *= materials[m].tint * transparency;
  if (maxComponent(shadowLight) < 1e-3) { occluded = true; }
}

// The closest surface along the ray in (tmin, tmax); or, for a shadow ray,
// the light that gets through (shadowLight, occluded).
fn trace(ray: Ray, tmin: f32, tmax: f32, shadow: bool) -> Hit {
  var hit = Hit(tmax, NONE, 0u, NONE, 0.0, 0.0);
  shadowLight = vec3f(1.0);
  occluded = false;
  let worldInv = safeInverse(ray.d);
  // The ray in the space of the BVH being walked (a mesh's, inside a mesh).
  var o = ray.o;
  var d = ray.d;
  var inv = worldInv;
  var instance = NONE;
  var stack: array<u32, STACK>;
  var sp = 0u;
  var node = select(NONE, TAG_SCENE, P.boundedCount > 0u);
  var check = true;  // test the node's own box: it may have waited on the stack while hit.t shrank
  var unboundedLeft = P.unboundedCount > 0u;
  loop {
    var first = 0u;
    var count = 0u;
    var meshLeaf = false;
    if (node == NONE) {
      if (sp > 0u) {
        sp--;
        let e = stack[sp];
        let tag = e & TAG_MASK;
        if (tag == TAG_RESTORE) {
          o = ray.o;
          d = ray.d;
          inv = worldInv;
          instance = NONE;
          continue;
        }
        if (tag == TAG_INSTANCE) {
          instance = e & INDEX_MASK;
          let io = objects[instance];
          o = toLocalPoint(io, ray.o);
          d = toLocalVector(io, ray.d);
          inv = safeInverse(d);
          stack[sp] = TAG_RESTORE;
          sp++;
          node = TAG_MESH | io.a;
        } else {
          node = e;
        }
        check = true;
      } else if (unboundedLeft) {
        // Last, the objects outside the BVH (planes and what contains them).
        unboundedLeft = false;
        first = P.boundedCount;
        count = P.unboundedCount;
      } else {
        break;
      }
    }
    if (node != NONE) {
      let index = node & INDEX_MASK;
      let tag = node & TAG_MASK;
      let n = nodes[index];
      if (check && boxEntry(n.lo, n.hi, o, inv, tmin, hit.t) >= BIG) {
        node = NONE;
        continue;
      }
      check = false;
      if (n.count == 0u) {
        // Go on with the nearer child; keep the farther one for later.
        let left = index + 1u;
        let right = n.a;
        let tl = boxEntry(nodes[left].lo, nodes[left].hi, o, inv, tmin, hit.t);
        let tr = boxEntry(nodes[right].lo, nodes[right].hi, o, inv, tmin, hit.t);
        if (tl < BIG && tr < BIG) {
          let leftFirst = tl <= tr;
          node = tag | select(right, left, leftFirst);
          if (sp < STACK) {  // always: GpuScene checks the depth of the BVHs
            stack[sp] = tag | select(left, right, leftFirst);
            sp++;
          }
        } else if (tl < BIG) {
          node = tag | left;
        } else if (tr < BIG) {
          node = tag | right;
        } else {
          node = NONE;
        }
        continue;
      }
      first = n.a;
      count = n.count;
      meshLeaf = tag == TAG_MESH;
      node = NONE;
    }

    if (meshLeaf) {
      for (var k = first; k < first + count; k++) {
        // Moller-Trumbore, with a hair of tolerance so rays do not slip
        // between neighbouring triangles.
        let b = k * 6u;
        let p0 = verts[tris[b]].xyz;
        let e1 = verts[tris[b + 1u]].xyz - p0;
        let e2 = verts[tris[b + 2u]].xyz - p0;
        let pv = cross(d, e2);
        let det = dot(e1, pv);
        if (det == 0.0) { continue; }
        let invDet = 1.0 / det;
        let tv = o - p0;
        let u = dot(tv, pv) * invDet;
        if (u < -1e-6 || u > 1.000001) { continue; }
        let qv = cross(tv, e1);
        let v = dot(d, qv) * invDet;
        if (v < -1e-6 || u + v > 1.000001) { continue; }
        let t = dot(e2, qv) * invDet;
        if (t <= tmin || t >= hit.t) { continue; }
        if (shadow) {
          passThrough(instance);
          if (occluded) { break; }
        } else {
          hit = Hit(t, instance, 0u, k, u, v);
        }
      }
    } else {
      for (var i = first; i < first + count; i++) {
        let obj = objects[i];
        if (obj.kind == 6u) {  // a mesh: visit it after this leaf
          if (sp < STACK) {
            stack[sp] = TAG_INSTANCE | i;
            sp++;
          }
          continue;
        }
        // A primitive is a CSG program of one leaf, without the span lists.
        let isCsg = obj.kind == 5u;
        let steps = select(1u, obj.b, isCsg);
        var top = 0u;
        for (var k = 0u; k < steps; k++) {
          var op = 0u;
          var leaf = i;
          if (isCsg) {
            let word = misc[P.csgOffset + obj.a + k];
            op = word >> 29u;
            leaf = word & 0x1fffffffu;
            // A leaf to subtract from or intersect with nothing changes nothing.
            if (op >= 6u && spanN[top - 1u] == 0u) { continue; }
          }
          var combineWith = 0u;
          if (op >= 1u && op <= 3u) {
            top--;
            combineWith = op;
          } else {
            let lo = objects[leaf];
            let s = localSpan(lo.kind, toLocalPoint(lo, ray.o), toLocalVector(lo, ray.d));
            if (!isCsg) {
              if (!s.ok) { break; }
              if (shadow) {
                if (s.t0 > tmin && s.t0 < tmax) { passThrough(i); }
                if (!occluded && s.t1 > tmin && s.t1 < tmax) { passThrough(i); }
              } else if (s.t0 > tmin && s.t0 < hit.t) {
                hit = Hit(s.t0, i, s.f0, NONE, 0.0, 0.0);
              } else if (s.t1 > tmin && s.t1 < hit.t) {
                hit = Hit(s.t1, i, s.f1, NONE, 0.0, 0.0);
              }
              break;
            }
            // Only what can matter in (tmin, hit.t) goes on the list.
            spanN[top] = 0u;
            if (s.ok && s.t1 > tmin && s.t0 < hit.t) {
              let base = top * SLOT_SIZE;
              spanT[base] = s.t0;
              spanId[base] = leaf * 16u + s.f0;
              spanT[base + 1u] = s.t1;
              spanId[base + 1u] = leaf * 16u + s.f1;
              spanN[top] = 1u;
            }
            if (op == 0u) {
              top++;
              continue;
            }
            combineWith = op - 4u;
          }
          combine(combineWith, top - 1u);
        }
        if (isCsg) {
          let nb = spanN[0] * 2u;
          for (var j = 0u; j < nb; j++) {
            let t = spanT[j];
            if (t >= hit.t) { break; }
            if (t <= tmin) { continue; }
            if (shadow) {
              passThrough(spanId[j] / 16u);
              if (occluded) { break; }
            } else {
              hit = Hit(t, spanId[j] / 16u, spanId[j] % 16u, NONE, 0.0, 0.0);
              break;
            }
          }
        }
        if (occluded) { break; }
      }
    }
    if (occluded) { break; }
  }
  return hit;
}

// ------------------------------------------------------------------- shading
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

// One wave of the procedural ripples (rippleGradient in Renderer.cpp).
fn ripple(p: vec3f, scale: f32, dx: f32, dz: f32, freq: f32, amp: f32, phase: f32) -> vec3f {
  let k = freq * scale;
  let c = amp * cos(k * (dx * p.x + dz * p.z) + phase) * k;
  return vec3f(c * dx, 0.3 * amp * k * cos(k * p.y + phase), c * dz);
}

fn rippleGradient(p: vec3f, scale: f32) -> vec3f {
  var g = ripple(p, scale, 0.80, 0.60, 1.00, 1.00, 0.0);
  g += ripple(p, scale, -0.45, 0.89, 1.73, 0.55, 1.7);
  g += ripple(p, scale, 0.97, -0.24, 2.91, 0.33, 4.1);
  g += ripple(p, scale, -0.70, -0.71, 4.37, 0.21, 2.3);
  g += ripple(p, scale, 0.20, 0.98, 6.13, 0.14, 5.5);
  g += ripple(p, scale, -0.93, 0.37, 8.71, 0.09, 0.9);
  return g;
}

// The surface being shaded, kept while its shadow rays are traced.
var<private> sPoint: vec3f;
var<private> sNormal: vec3f;     // shading normal (rippled), facing the viewer
var<private> sGeometric: vec3f;  // geometric normal facing the viewer
var<private> sView: vec3f;       // towards the viewer: minus the ray's direction
var<private> sDiffuse: vec3f;
var<private> sMaterial: u32;
var<private> sEntering: bool;
var<private> sEps: f32;
var<private> sColor: vec3f;      // light gathered so far
var<private> sSum: vec3f;        // of the samples of the current light
var<private> sLight: u32;        // the current light
var<private> sSample: u32;       // samples taken of it
var<private> sCarried: vec3f;    // what the shadow ray in flight brings if it gets through

// Starts shading a hit: works out the surface and its colour without lights.
fn beginSurface(ray: Ray, h: Hit) {
  let s = surfaceAt(ray, h);
  let m = materials[s.material];
  sMaterial = s.material;
  sPoint = ray.o + ray.d * h.t;
  sEntering = dot(ray.d, s.normal) < 0.0;
  sGeometric = select(-s.normal, s.normal, sEntering);
  sView = -ray.d;
  sNormal = sGeometric;
  if (m.bump > 0.0) {
    let g = rippleGradient(sPoint, m.bumpScale);
    let perturbed = normalize(sGeometric - (g - sGeometric * dot(g, sGeometric)) * m.bump);
    if (dot(perturbed, sView) > 0.02) { sNormal = perturbed; }
  }
  sEps = surfaceEpsilon(sPoint);
  sDiffuse = m.diffuse;
  var emissive = m.emissive;
  if ((m.flags & 2u) != 0u) {
    let tex = textureColor(m, s);
    if ((m.flags & 4u) != 0u) { emissive = tex; } else { sDiffuse = tex; }
  }
  sColor = emissive + P.ambient * m.ambient;
  sLight = 0u;
  sSample = 0u;
  sSum = vec3f(0.0);
}

// Gathers light at the surface up to the next shadow ray to trace, which it
// puts in *next; false when every light is done.
fn nextShadowRay(next: ptr<function, Ray>, dist: ptr<function, f32>) -> bool {
  let m = materials[sMaterial];
  loop {
    if (sLight >= P.lightCount) { break; }
    let lb = P.lightsOffset + 8u * sLight;
    let radius = bitcast<f32>(misc[lb + 3u]);
    let samples = select(1u, P.lightSamples, radius > 0.0);
    if (sSample >= samples) {
      sColor += sSum / f32(samples);
      sSum = vec3f(0.0);
      sSample = 0u;
      sLight++;
      continue;
    }
    sSample++;
    var lp = vec3f(bitcast<f32>(misc[lb]), bitcast<f32>(misc[lb + 1u]), bitcast<f32>(misc[lb + 2u]));
    if (radius > 0.0) {
      let su = rand();
      let sv = rand();
      lp += sampleSphere(su, sv) * radius;
    }
    let toLight = lp - sPoint;
    let len = length(toLight);
    if (len <= 0.0) { continue; }
    let l = toLight / len;
    let ndl = dot(sNormal, l);
    if (ndl <= 0.0 || dot(sGeometric, l) <= 0.0) { continue; }
    var c = sDiffuse * ndl;  // Lambert
    let ndh = dot(sNormal, normalize(l + sView));
    if (ndh > 0.0) { c += m.specular * pow(ndh, m.specExp); }  // Blinn-Phong highlight
    let lcolor = vec3f(bitcast<f32>(misc[lb + 4u]), bitcast<f32>(misc[lb + 5u]), bitcast<f32>(misc[lb + 6u]));
    if ((P.flags & 1u) == 0u) {
      sSum += c * lcolor;
      continue;
    }
    sCarried = c * lcolor;
    *next = Ray(sPoint + sGeometric * sEps, l);
    *dist = len;
    return true;
  }
  return false;
}

// Up to two rays still to trace from a surface (reflection first, then
// refraction) with the factors their colours are added with.
struct Shaded {
  color: vec3f, count: u32,
  o0: vec3f, w0: f32, d0: vec3f, c0: vec3f,
  o1: vec3f, w1: f32, d1: vec3f, c1: vec3f,
}

// Once the lights are done: the checkerboard, and the rays to trace next.
fn endSurface(depth: u32, weight: f32) -> Shaded {
  var res: Shaded;
  res.count = 0u;
  let m = materials[sMaterial];
  let p = sPoint;
  let n = sNormal;
  let ng = sGeometric;
  let dir = -sView;
  var color = sColor;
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
      let n1 = select(m.ior, P.ior, sEntering);
      let n2 = select(P.ior, m.ior, sEntering);
      let eta = n1 / n2;
      let cosi = clamp(-dot(n, dir), 0.0, 1.0);
      let k = 1.0 - eta * eta * (1.0 - cosi * cosi);
      if (k < 0.0) {
        kr += kt;  // total internal reflection
        kt = 0.0;
      } else {
        let cost = sqrt(k);
        refracted = normalize(dir * eta + n * (eta * cosi - cost));  // Snell's law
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
      var r = reflect(dir, n);
      if (dot(r, ng) <= 0.0) { r = reflect(dir, ng); }
      res.o0 = p + ng * sEps;
      res.d0 = r;
      res.c0 = kr * m.reflectTint;
      res.w0 = wr;
      res.count = 1u;
    }
    if (kt > 1e-3 && wt >= P.minWeight) {
      var t = refracted;
      if (dot(t, ng) >= 0.0) { t = dir; }  // a ripple pushed it out of the surface
      if (res.count == 0u) {
        res.o0 = p - ng * sEps; res.d0 = t; res.c0 = kt * m.tint; res.w0 = wt;
      } else {
        res.o1 = p - ng * sEps; res.d1 = t; res.c1 = kt * m.tint; res.w1 = wt;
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
  var shadowRay = false;
  var tmax = BIG;
  loop {
    rayCount++;
    let h = trace(ray, TMIN, tmax, shadowRay);  // the only call: every ray is traced here
    var done = false;  // the ray of the path has its colour (ret)
    if (shadowRay) {
      if (!occluded) { sSum += sCarried * shadowLight; }
    } else if (h.obj == NONE) {
      ret = background(ray.d);
      done = true;
    } else {
      beginSurface(ray, h);
    }
    if (!done) {
      var next: Ray;
      var dist: f32;
      if (nextShadowRay(&next, &dist)) {
        shadowRay = true;
        ray = next;
        tmax = dist;
        continue;
      }
      shadowRay = false;
      tmax = BIG;
      let r = endSurface(depth, weight);
      if (r.count > 0u) {
        frames[sp] = Frame(r.color, depth - 1u, r.c0, select(0u, 1u, r.count == 2u), r.c1, r.w1, r.o1, r.d1);
        sp++;
        ray = Ray(r.o0, r.d0);
        depth -= 1u;
        weight = r.w0;
        continue;
      }
      ret = finishColor(r.color);
    }
    // A ray of the path is finished: hand its colour to the surface that sent it.
    var resumed = false;
    loop {
      if (sp == 0u) { break; }
      let i = sp - 1u;
      frames[i].acc += frames[i].coef * ret;
      if (frames[i].pending == 1u) {
        frames[i].pending = 0u;
        frames[i].coef = frames[i].pCoef;
        ray = Ray(frames[i].pOrigin, frames[i].pDir);
        depth = frames[i].depth;
        weight = frames[i].pWeight;
        resumed = true;
        break;
      }
      ret = finishColor(frames[i].acc);
      sp = i;
    }
    if (!resumed) { break; }
  }
  return ret;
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
