// The ray tracer of RayTracer/src/render/Renderer.cpp as WebGPU compute
// shaders. The scene arrives flattened by RayTracer/src/render/GpuScene.cpp,
// whose structs the ones below mirror.
//
// Two small kernels take turns over a pool of paths (a path is one sample of
// one pixel, with all the reflections and shadows it needs):
//
//   shade      looks at what each path's ray found, works out the next ray it
//              needs, and starts a new path when one is finished;
//   traceRays  traces that one ray for every path.
//
// So every slot of the pool has a ray to trace in every step, however long the
// paths are, and neither kernel has to hold what only the other one needs. When
// no paths are left to start, the slots empty one by one; a third kernel,
// gather, regularly lists the ones still in use, so the others cost nothing.
//
// That matters most on phones: their GPUs have few registers, and what does
// not fit goes to main memory. For the same reason there are no arrays in the
// kernels: the BVHs are walked with one bit per level instead of a stack, and
// CSG is evaluated at one time after another instead of with lists of spans.
//
// Differences from the CPU renderer: single precision (so surfaces are left
// with a larger offset) and its own random numbers. Reflections and
// refractions wait in a buffer instead of on the call stack, so each bounce is
// still clamped as in 2017.

const BIG: f32 = 1e30;
const NONE: u32 = 0xffffffffu;
const TMIN: f32 = 1e-6;
const PI: f32 = 3.14159265358979;
const LEAF: u32 = 0x80000000u;  // GpuScene::kLeaf
const FLIPPED: u32 = 1u;        // GpuScene::kFlipped
const LETS_LIGHT_THROUGH: u32 = 2u;

// What the scene needs of traceRays; gpu.js rewrites these for each scene, so
// the kernel has no code for what is not there.
const HAS_CSG: bool = true;
const HAS_CSG_STACK: bool = true;  // programs that hold more than one result
const HAS_MESH: bool = true;

struct Params {
  width: u32, height: u32, spp: u32, grid: u32,
  maxDepth: u32, lightSamples: u32, flags: u32, seed: u32,   // flags: 1 shadows, 2 clamp each bounce, 4 sky gradient
  minWeight: f32, lightCount: u32, boundedCount: u32, unboundedCount: u32,
  texturesOffset: u32, slots: u32, tilesX: u32, passItems: u32,
  camPos: vec3f, halfW: f32,
  camRight: vec3f, halfH: f32,
  camUp: vec3f, focus: f32,
  camBack: vec3f, aperture: f32,
  ambient: vec3f, ior: f32,
  background: vec3f, lightsOffset: u32,
  horizon: vec3f, csgOffset: u32,
}

// The boxes of a node's two children, and what they are (GpuScene::Node).
struct Node { lo0: vec3f, child0: u32, hi0: vec3f, child1: u32, lo1: vec3f, parent: u32, hi1: vec3f, pad: u32 }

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
@group(0) @binding(3) var<storage, read> tris: array<vec4u>;  // 3 per triangle: corner, edge, edge; normals in w
@group(0) @binding(4) var<storage, read> normals: array<vec4f>;
@group(0) @binding(5) var<storage, read> materials: array<Material>;
@group(0) @binding(6) var<storage, read> misc: array<u32>;

// The pool. Field f of slot s is paths[f * P.slots + s]; floats are stored as
// their bits.
@group(0) @binding(7) var<storage, read_write> paths: array<vec4u>;
const RAY_O: u32 = 0u;       // origin; how far the ray may go
const RAY_D: u32 = 1u;       // direction; IDLE, CLOSEST or SHADOW
const RESULT: u32 = 2u;      // CLOSEST: t, object, triangle or face, uv. SHADOW: the light that gets through
const POINT: u32 = 3u;       // the surface being shaded; its material (ENTERING: hit from outside)
const NORMAL: u32 = 4u;      // shading normal (rippled); light | samples taken of it << 16
const GEOMETRIC: u32 = 5u;   // geometric normal facing the viewer; random number state
const VIEW: u32 = 6u;        // towards the viewer; bounces left | frames << 8
const DIFFUSE: u32 = 7u;     // its colour; weight of the path
const COLOR: u32 = 8u;       // light gathered so far; pixel
const SUM: u32 = 9u;         // light of the samples of the current light; rays traced for this path
const CARRIED: u32 = 10u;    // what the shadow ray brings if it gets through
const LIST: u32 = 11u;       // not of this slot: x is the slot that thread s works on (see gather)
const IDLE: u32 = 0u;
const CLOSEST: u32 = 1u;
const SHADOW: u32 = 2u;
const ENTERING: u32 = 0x80000000u;

// Surfaces whose reflected or refracted ray is being traced: field f of frame
// i of slot s is frames[(i * 5 + f) * P.slots + s]. A frame's colour is
// complete (and clamped) once its rays have returned.
//   0: colour so far; bounces left | (second ray waiting) << 8
//   1: factor for the ray being traced; weight of the second ray
//   2, 3, 4: factor, origin and direction of the second ray
@group(0) @binding(8) var<storage, read_write> frames: array<vec4u>;

// The image: eight words of counters, then per pixel the sum of its samples (fixed
// point) and their number. Atomic, as two slots may finish the same pixel.
@group(0) @binding(9) var<storage, read_write> image: array<atomic<u32>>;
const NEXT_ITEM: u32 = 0u;
const PATHS_DONE: u32 = 1u;
const RAYS_LOW: u32 = 2u;
const RAYS_HIGH: u32 = 3u;
const LISTED: u32 = 4u;      // slots on the LIST
const PIXELS: u32 = 8u;
const FIXED_POINT: f32 = 1048576.0;

struct Ray { o: vec3f, d: vec3f }

// ------------------------------------------------------------ random numbers
var<private> rngState: u32;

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
// A solid just after some time on the ray: whether the ray is inside it, a time
// before which that cannot change, and since when it has been so, through which
// surface (leaf * 16 + face).
struct State { inside: bool, next: f32, since: f32, id: u32 }

fn stateAt(s: Span, t: f32, leaf: u32) -> State {
  if (!s.ok || t < s.t0) { return State(false, select(BIG, s.t0, s.ok), -BIG, 0u); }
  if (t < s.t1) { return State(true, s.t1, s.t0, leaf * 16u + s.f0); }
  return State(false, BIG, s.t1, leaf * 16u + s.f1);
}

// op: 1 a | b, 2 a - b, 3 a & b. Worked out as a & b, with the operands or the
// result negated for the others. The ray cannot enter a & b before it is in
// both, nor leave it before it leaves one of them. Where two surfaces coincide,
// the choice is that of Csg::combine: entries before exits, and a before b.
fn combine(op: u32, a: State, b: State) -> State {
  let isUnion = op == 1u;
  let inA = a.inside != isUnion;
  let inB = b.inside != (op != 3u);
  let same = inA == inB;
  let nextIsA = select(!inA, (a.next <= b.next) == inA, same);
  let later = a.since > b.since;
  let sinceIsA = select(!inA, select(!later && (a.since < b.since || op != 2u), later, inA), same);
  return State((inA && inB) != isUnion, select(b.next, a.next, nextIsA),
    select(b.since, a.since, sinceIsA), select(b.id, a.id, sinceIsA));
}

// --------------------------------------------------------------- traceRays
// What a shadow ray lets through, and whether something opaque blocked it.
var<private> light: vec3f;
var<private> occluded: bool;

// A shadow ray passes through a surface of `obj`.
fn passThrough(obj: u32) {
  let o = objects[obj].b;
  if ((o & LETS_LIGHT_THROUGH) == 0u) {
    occluded = true;
    return;
  }
  let m = objects[obj].material;
  light *= materials[m].tint * materials[m].transparency;
  if (maxComponent(light) < 1e-3) { occluded = true; }
}

// The closest surface along the ray; or, for a shadow ray, the light that gets
// through (any surface will do: an opaque one ends the ray, a transparent one
// dims the light, in any order).
//
// The BVHs are walked without a stack. `trail` has a bit for every level above
// the current node, the node itself in the lowest: whether its farther child
// is still to be visited. To go back up, follow the parents to the lowest
// level with its bit set and visit the farther child there.
@compute @workgroup_size(64)
fn traceRays(@builtin(global_invocation_id) gid: vec3u) {
  if (gid.x >= atomicLoad(&image[LISTED])) { return; }
  let slot = paths[LIST * P.slots + gid.x].x;
  let rayD = paths[RAY_D * P.slots + slot];
  if (rayD.w == IDLE) { return; }
  let rayO = paths[RAY_O * P.slots + slot];
  let shadow = rayD.w == SHADOW;
  let worldO = bitcast<vec3f>(rayO.xyz);
  let worldD = bitcast<vec3f>(rayD.xyz);

  var hitT = bitcast<f32>(rayO.w);
  var hitObj = NONE;
  var hitWhat = 0u;  // triangle or face
  var hitUv = vec2f(0.0);
  light = vec3f(1.0);
  occluded = false;

  // The ray in the space of the BVH being walked (a mesh's, inside a mesh).
  var o = worldO;
  var d = worldD;
  var inv = safeInverse(d);
  var instance = NONE;
  var node = select(NONE, 0u, P.boundedCount > 0u);
  var trail = 0u;
  var fresh = true;  // first visit of the node, or back for its farther child
  var backNode = NONE;  // where the scene's BVH goes on after a mesh
  var backTrail = 0u;
  var next = 0u;  // objects of the leaf still to test
  var end = 0u;
  var unboundedLeft = P.unboundedCount > 0u;

  loop {
    // Walk to the next leaf the ray reaches.
    var leaf = 0u;
    while (node != NONE && leaf == 0u) {
      let parent = nodes[node].parent;
      if (!fresh && (trail & 1u) == 0u) {
        node = parent;
        trail >>= 1u;
        continue;
      }
      let t0 = boxEntry(nodes[node].lo0, nodes[node].hi0, o, inv, TMIN, hitT);
      let t1 = boxEntry(nodes[node].lo1, nodes[node].hi1, o, inv, TMIN, hitT);
      // The nearer child first, then (with fresh unset) the farther one.
      let entry = select(max(t0, t1), min(t0, t1), fresh);
      let child = select(nodes[node].child1, nodes[node].child0, (t0 <= t1) == fresh);
      trail = select(trail & ~1u, (trail << 1u) | select(0u, 1u, max(t0, t1) < BIG), fresh);
      if (entry < BIG) {
        if (child < LEAF) {
          node = child;
          fresh = true;
          continue;
        }
        leaf = child;
      }
      fresh = false;
      if (trail == 0u) {
        node = NONE;
      } else if ((trail & 1u) == 0u) {
        node = parent;
        trail >>= 1u;
      }
    }

    if (leaf != 0u) {
      let first = leaf & 0x0fffffffu;
      let count = (leaf >> 28u) & 7u;
      if (HAS_MESH && instance != NONE) {
        for (var k = first; k < first + count; k++) {
          // Moller-Trumbore, with a hair of tolerance so rays do not slip
          // between neighbouring triangles.
          let e1 = bitcast<vec3f>(tris[3u * k + 1u].xyz);
          let e2 = bitcast<vec3f>(tris[3u * k + 2u].xyz);
          let tv = o - bitcast<vec3f>(tris[3u * k].xyz);
          let pv = cross(d, e2);
          let det = dot(e1, pv);
          if (det == 0.0) { continue; }
          let invDet = 1.0 / det;
          let u = dot(tv, pv) * invDet;
          let qv = cross(tv, e1);
          let v = dot(d, qv) * invDet;
          let t = dot(e2, qv) * invDet;
          if (u < -1e-6 || v < -1e-6 || u + v > 1.000001 || t <= TMIN || t >= hitT) { continue; }
          if (shadow) {
            passThrough(instance);
            if (occluded) { break; }
          } else {
            hitT = t;
            hitObj = instance;
            hitWhat = k;
            hitUv = vec2f(u, v);
          }
        }
        if (occluded) { break; }
      } else {
        next = first;
        end = first + count;
      }
    }

    if (HAS_MESH && instance != NONE) {
      if (node != NONE) { continue; }
      instance = NONE;  // done with the mesh: back to the world ray
      o = worldO;
      d = worldD;
      inv = safeInverse(d);
      node = backNode;
      trail = backTrail;
      fresh = false;
    }

    while (next < end) {
      let i = next;
      next++;
      let kind = objects[i].kind;
      if (HAS_MESH && kind == 6u) {
        let root = objects[i].a;
        if (root == NONE) { continue; }
        instance = i;
        backNode = node;
        backTrail = trail;
        node = root;
        trail = 0u;
        fresh = true;
        let obj = objects[i];
        o = toLocalPoint(obj, worldO);
        d = toLocalVector(obj, worldD);
        inv = safeInverse(d);
        break;  // the rest of the leaf waits
      }
      // A primitive is a CSG program of one leaf. For a solid of several, go
      // from one time it may change to the next, until it does. Looking a
      // little past each skips slivers and gaps that are rounding errors.
      let isCsg = HAS_CSG && kind == 5u;
      let steps = select(1u, objects[i].b, isCsg);
      let program = P.csgOffset + objects[i].a;
      var looking = TMIN;
      var started = false;
      var wasInside = false;
      loop {
        var top = State(false, BIG, -BIG, 0u);
        var held = 0u;  // results below the top, one per component
        var heldInside = 0u;
        var heldNext = vec4f(0.0);
        var heldSince = vec4f(0.0);
        var heldId = vec4u(0u);
        for (var k = 0u; k < steps; k++) {
          var op = 0u;
          var leafObj = i;
          if (isCsg) {
            let word = misc[program + k];
            op = word >> 29u;
            leafObj = word & 0x1fffffffu;
            if (HAS_CSG_STACK && op >= 1u && op <= 3u) {
              held--;
              top = combine(op, State(((heldInside >> held) & 1u) == 1u, heldNext[held], heldSince[held], heldId[held]), top);
              continue;
            }
            // Outside a in a - b and a & b, inside a in a | b: b cannot matter.
            // (Leaving a - b, b's surface may coincide with a's and win.)
            if (op >= 5u && top.inside == (op == 5u) && !(wasInside && op == 6u)) { continue; }
          }
          let obj = objects[leafObj];
          let s = localSpan(obj.kind, toLocalPoint(obj, worldO), toLocalVector(obj, worldD));
          if (!isCsg) {
            let enters = s.t0 > TMIN;
            let t = select(s.t1, s.t0, enters);
            if (!s.ok || t <= TMIN || t >= hitT) { break; }
            if (!shadow) {
              hitT = t;
              hitObj = i;
              hitWhat = select(s.f1, s.f0, enters);
            } else {
              passThrough(i);
              if (!occluded && enters && s.t1 < hitT) { passThrough(i); }
            }
            break;
          }
          let at = stateAt(s, looking, leafObj);
          if (op >= 5u) {
            top = combine(op - 4u, top, at);
          } else {
            if (HAS_CSG_STACK && k > 0u) {
              heldInside = (heldInside & ~(1u << held)) | (select(0u, 1u, top.inside) << held);
              heldNext[held] = top.next;
              heldSince[held] = top.since;
              heldId[held] = top.id;
              held++;
            }
            top = at;
          }
        }
        if (!isCsg) { break; }
        if (started && top.inside != wasInside && top.since < hitT) {
          if (!shadow) {
            hitT = top.since;
            hitObj = top.id / 16u;
            hitWhat = top.id % 16u;
            break;
          }
          passThrough(top.id / 16u);
          if (occluded) { break; }
        }
        started = true;
        wasInside = top.inside;
        if (top.next >= hitT) { break; }
        looking = top.next + 4e-6 * (1.0 + abs(top.next));
      }
      if (occluded) { break; }
    }
    if (occluded) { break; }
    if (node != NONE) { continue; }
    if (!unboundedLeft) { break; }
    // Last, the objects outside the BVH (planes and what contains them).
    unboundedLeft = false;
    next = P.boundedCount;
    end = P.boundedCount + P.unboundedCount;
  }

  var result = vec4u(bitcast<u32>(hitT), hitObj, hitWhat, pack2x16unorm(hitUv));
  if (shadow) { result = bitcast<vec4u>(vec4f(select(light, vec3f(0.0), occluded), 0.0)); }
  paths[RESULT * P.slots + slot] = result;
}

// ------------------------------------------------------------------- shading
struct Surface { normal: vec3f, local: vec3f, localNormal: vec3f, material: u32 }

fn surfaceAt(ray: Ray, hit: vec4u) -> Surface {
  let o = objects[hit.y];
  let local = toLocalPoint(o, ray.o) + toLocalVector(o, ray.d) * bitcast<f32>(hit.x);
  if (o.kind == 6u) {
    let c0 = tris[3u * hit.z];
    let c1 = tris[3u * hit.z + 1u];
    let c2 = tris[3u * hit.z + 2u];
    let geometric = normalize(cross(bitcast<vec3f>(c1.xyz), bitcast<vec3f>(c2.xyz)));
    var n = geometric;
    if (c0.w != NONE && c1.w != NONE && c2.w != NONE) {
      let uv = unpack2x16unorm(hit.w);
      let s = normals[c0.w].xyz * (1.0 - uv.x - uv.y) + normals[c1.w].xyz * uv.x + normals[c2.w].xyz * uv.y;
      if (dot(s, s) > 1e-24) {
        n = normalize(s);
        if (dot(n, geometric) < 0.0) { n = -n; }
      }
    }
    return Surface(normalToWorld(o, n), local, n, o.material);
  }
  let ln = faceNormal(hit.z, local);
  var s = Surface(normalToWorld(o, ln), local, normalize(ln), o.material);
  if ((o.b & FLIPPED) != 0u) {  // a surface of a subtracted solid faces the other way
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

// The surface being shaded, kept in the pool while its shadow rays are traced.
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
fn beginSurface(ray: Ray, hit: vec4u) {
  let s = surfaceAt(ray, hit);
  let m = materials[s.material];
  sMaterial = s.material;
  sPoint = ray.o + ray.d * bitcast<f32>(hit.x);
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

// The camera ray of a sample of a pixel; seeds its random numbers.
fn samplePixel(x: u32, y: u32, sampleIndex: u32) -> Ray {
  rngState = hash(x ^ hash(y ^ hash(sampleIndex ^ hash(P.seed))));
  var px = f32(x) + 0.5;
  var py = f32(y) + 0.5;
  if (P.spp > 1u) {
    // Stratified samples (jittered grid), taken in a scrambled order so that
    // the image is unbiased after every pass, not just the last.
    let s = (sampleIndex * 7919u + 13u) % P.spp;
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
  return cameraRay(px, py, lensU, lensV);
}

// ------------------------------------------------------------------- shade
fn store(field: u32, slot: u32, v: vec3f, w: u32) {
  paths[field * P.slots + slot] = vec4u(bitcast<vec3u>(v), w);
}

fn addSample(pixel: u32, color: vec3f, rays: u32) {
  let c = vec3u(max(color, vec3f(0.0)) * FIXED_POINT + 0.5);
  let i = PIXELS + 4u * pixel;
  atomicAdd(&image[i], c.x);
  atomicAdd(&image[i + 1u], c.y);
  atomicAdd(&image[i + 2u], c.z);
  atomicAdd(&image[i + 3u], 1u);
  let before = atomicAdd(&image[RAYS_LOW], rays);
  if (before + rays < before) { atomicAdd(&image[RAYS_HIGH], 1u); }
  atomicAdd(&image[PATHS_DONE], 1u);
}

// Renderer::trace without recursion, one ray at a time: takes the result of
// the ray that was traced for this slot and leaves the next one to trace.
@compute @workgroup_size(64)
fn shade(@builtin(global_invocation_id) gid: vec3u) {
  if (gid.x >= atomicLoad(&image[LISTED])) { return; }
  let slot = paths[LIST * P.slots + gid.x].x;
  let rayD = paths[RAY_D * P.slots + slot];
  var ray: Ray;
  var tmax = BIG;
  var kind = IDLE;      // of the ray to trace next
  var rays = 0u;
  var pixel = 0u;
  var depth = 0u;
  var level = 0u;       // frames in use
  var weight = 1.0;
  var ret = vec3f(0.0); // the colour of a ray of the path that is done
  var returned = false;
  var starts = false;   // a new surface: all of it goes to the pool

  if (rayD.w != IDLE) {
    let result = paths[RESULT * P.slots + slot];
    let geometric = paths[GEOMETRIC * P.slots + slot];
    let view = paths[VIEW * P.slots + slot];
    let diffuse = paths[DIFFUSE * P.slots + slot];
    let color = paths[COLOR * P.slots + slot];
    let sum = paths[SUM * P.slots + slot];
    rngState = geometric.w;
    depth = view.w & 0xffu;
    level = view.w >> 8u;
    weight = bitcast<f32>(diffuse.w);
    pixel = color.w;
    rays = sum.w;
    if (rayD.w == SHADOW) {
      let point = paths[POINT * P.slots + slot];
      let normal = paths[NORMAL * P.slots + slot];
      sPoint = bitcast<vec3f>(point.xyz);
      sMaterial = point.w & ~ENTERING;
      sEntering = (point.w & ENTERING) != 0u;
      sEps = surfaceEpsilon(sPoint);
      sNormal = bitcast<vec3f>(normal.xyz);
      sLight = normal.w & 0xffffu;
      sSample = normal.w >> 16u;
      sGeometric = bitcast<vec3f>(geometric.xyz);
      sView = bitcast<vec3f>(view.xyz);
      sDiffuse = bitcast<vec3f>(diffuse.xyz);
      sColor = bitcast<vec3f>(color.xyz);
      sSum = bitcast<vec3f>(sum.xyz) +
        bitcast<vec3f>(paths[CARRIED * P.slots + slot].xyz) * bitcast<vec3f>(result.xyz);
    } else if (result.y == NONE) {
      ret = background(bitcast<vec3f>(rayD.xyz));
      returned = true;
    } else {
      beginSurface(Ray(bitcast<vec3f>(paths[RAY_O * P.slots + slot].xyz), bitcast<vec3f>(rayD.xyz)), result);
      starts = true;
    }

    if (!returned) {
      if (nextShadowRay(&ray, &tmax)) {
        kind = SHADOW;
      } else {
        tmax = BIG;
        let r = endSurface(depth, weight);
        if (r.count > 0u) {
          depth -= 1u;
          let f = level * 5u * P.slots + slot;
          frames[f] = vec4u(bitcast<vec3u>(r.color), depth | select(0u, 256u, r.count == 2u));
          frames[f + P.slots] = vec4u(bitcast<vec3u>(r.c0), bitcast<u32>(r.w1));
          if (r.count == 2u) {
            frames[f + 2u * P.slots] = vec4u(bitcast<vec3u>(r.c1), 0u);
            frames[f + 3u * P.slots] = vec4u(bitcast<vec3u>(r.o1), 0u);
            frames[f + 4u * P.slots] = vec4u(bitcast<vec3u>(r.d1), 0u);
          }
          level += 1u;
          weight = r.w0;
          ray = Ray(r.o0, r.d0);
          kind = CLOSEST;
        } else {
          ret = finishColor(r.color);
          returned = true;
        }
      }
    }
    // A ray of the path is done: hand its colour to the surface that sent it.
    if (returned) {
      while (level > 0u) {
        let f = (level - 1u) * 5u * P.slots + slot;
        let f0 = frames[f];
        let f1 = frames[f + P.slots];
        let acc = bitcast<vec3f>(f0.xyz) + bitcast<vec3f>(f1.xyz) * ret;
        if (f0.w >= 256u) {
          depth = f0.w - 256u;
          weight = bitcast<f32>(f1.w);
          frames[f] = vec4u(bitcast<vec3u>(acc), depth);
          frames[f + P.slots] = frames[f + 2u * P.slots];
          ray = Ray(bitcast<vec3f>(frames[f + 3u * P.slots].xyz), bitcast<vec3f>(frames[f + 4u * P.slots].xyz));
          kind = CLOSEST;
          break;
        }
        ret = finishColor(acc);
        level -= 1u;
      }
      if (kind == IDLE) { addSample(pixel, ret, rays); }
    }
  }

  // The slot is free: start the next path. Pixels are handed out in tiles of
  // 8 x 8, one pass over the image per sample.
  if (kind == IDLE) {
    for (var tries = 0u; tries < 4u; tries++) {
      let items = P.passItems * P.spp;
      if (atomicLoad(&image[NEXT_ITEM]) >= items) { break; }
      let item = atomicAdd(&image[NEXT_ITEM], 1u);
      if (item >= items) { break; }
      let i = item % P.passItems;
      let tile = i / 64u;
      let x = (tile % P.tilesX) * 8u + i % 8u;
      let y = (tile / P.tilesX) * 8u + (i % 64u) / 8u;
      if (x >= P.width || y >= P.height) { continue; }
      pixel = y * P.width + x;
      ray = samplePixel(x, y, item / P.passItems);
      kind = CLOSEST;
      rays = 0u;
      depth = P.maxDepth;
      level = 0u;
      weight = 1.0;
      break;
    }
    if (kind == IDLE) {
      if (rayD.w != IDLE) { paths[RAY_D * P.slots + slot] = vec4u(0u); }
      return;
    }
  }

  paths[RAY_O * P.slots + slot] = vec4u(bitcast<vec3u>(ray.o), bitcast<u32>(tmax));
  paths[RAY_D * P.slots + slot] = vec4u(bitcast<vec3u>(ray.d), kind);
  if (kind == SHADOW) {
    if (starts) { store(POINT, slot, sPoint, sMaterial | select(0u, ENTERING, sEntering)); }
    store(CARRIED, slot, sCarried, 0u);
    store(NORMAL, slot, sNormal, sLight | (sSample << 16u));
  }
  // The words that go with the path are in these, so they are always written.
  store(GEOMETRIC, slot, sGeometric, rngState);
  store(VIEW, slot, sView, depth | (level << 8u));
  store(DIFFUSE, slot, sDiffuse, bitcast<u32>(weight));
  store(COLOR, slot, sColor, pixel);
  store(SUM, slot, sSum, rays + 1u);
}

// Lists the slots to work on: all of them while there are paths to start, then
// those with a path. The page sets LISTED to 0 first.
@compute @workgroup_size(64)
fn gather(@builtin(global_invocation_id) gid: vec3u) {
  let slot = gid.x;
  if (slot >= P.slots) { return; }
  if (atomicLoad(&image[NEXT_ITEM]) < P.passItems * P.spp) {
    paths[LIST * P.slots + slot].x = slot;
    if (slot == 0u) { atomicStore(&image[LISTED], P.slots); }
  } else if (paths[RAY_D * P.slots + slot].w != IDLE) {
    paths[LIST * P.slots + atomicAdd(&image[LISTED], 1u)].x = slot;
  }
}
