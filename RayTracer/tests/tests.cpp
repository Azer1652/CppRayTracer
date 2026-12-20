// Unit and integration tests. No framework needed: run the binary, it prints
// every failed check and returns non-zero if anything failed.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "geometry/Bvh.h"
#include "geometry/Csg.h"
#include "geometry/Mesh.h"
#include "geometry/Primitive.h"
#include "math/Random.h"
#include "render/GpuScene.h"
#include "render/Renderer.h"
#include "scene/Scene.h"
#include "sdl/Parser.h"

using namespace rt;

namespace {

int g_failures = 0;
int g_checks = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        ++g_checks;                                                                    \
        if (!(cond)) {                                                                 \
            ++g_failures;                                                              \
            std::printf("  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                              \
    } while (0)

#define CHECK_NEAR(a, b, eps)                                                                      \
    do {                                                                                           \
        ++g_checks;                                                                                \
        const double va_ = (a), vb_ = (b);                                                         \
        if (!(std::fabs(va_ - vb_) <= (eps))) {                                                    \
            ++g_failures;                                                                          \
            std::printf("  FAILED %s:%d: %s = %.9g, expected %.9g\n", __FILE__, __LINE__, #a, va_, vb_); \
        }                                                                                          \
    } while (0)

void checkVec(const Vec3& a, const Vec3& b, double eps, int line) {
    ++g_checks;
    if (length(a - b) > eps) {
        ++g_failures;
        std::printf("  FAILED line %d: (%g %g %g) != (%g %g %g)\n", line, a.x, a.y, a.z, b.x, b.y, b.z);
    }
}
#define CHECK_VEC(a, b, eps) checkVec((a), (b), (eps), __LINE__)

std::vector<std::pair<const char*, std::function<void()>>>& registry() {
    static std::vector<std::pair<const char*, std::function<void()>>> tests;
    return tests;
}
struct Register {
    Register(const char* name, std::function<void()> fn) { registry().emplace_back(name, std::move(fn)); }
};
#define TEST(name)                                     \
    void name();                                       \
    const Register reg_##name(#name, name);            \
    void name()

std::shared_ptr<const Material> mat() { return std::make_shared<const Material>(Material::wall()); }

std::unique_ptr<Primitive> prim(Primitive::Kind k, Vec3 scale = Vec3{1}, Vec3 rot = Vec3{0}, Vec3 pos = Vec3{0}) {
    return std::make_unique<Primitive>(k, Transform::fromSRT(scale, rot, pos), mat());
}

std::vector<Span> spansOf(const Shape& s, const Ray& r) {
    std::vector<Span> out;
    s.spans(r, out);
    return out;
}

// Renders a scene description to an image (small, single-threaded, deterministic).
Image renderString(const std::string& sdl, int size, int depth, int spp = 1) {
    Scene scene;
    parseSceneString(sdl, ".", scene);
    RenderSettings rs;
    rs.width = rs.height = size;
    rs.maxDepth = depth;
    rs.samplesPerPixel = spp;
    rs.threads = 1;
    Renderer r(scene, rs);
    return r.render();
}

// ------------------------------------------------------------------ primitives

TEST(sphere_span_and_normals) {
    auto s = prim(Primitive::Kind::Sphere);
    auto sp = spansOf(*s, Ray({0, 0, -5}, {0, 0, 1}));
    CHECK(sp.size() == 1);
    CHECK_NEAR(sp[0].in.t, 4, 1e-12);
    CHECK_NEAR(sp[0].out.t, 6, 1e-12);
    CHECK_VEC(sp[0].in.normal, Vec3(0, 0, -1), 1e-12);
    CHECK_VEC(sp[0].out.normal, Vec3(0, 0, 1), 1e-12);
    CHECK(spansOf(*s, Ray({0, 2, -5}, {0, 0, 1})).empty());
}

TEST(sphere_exit_normal_from_inside) {
    // The 2017 code computed this normal as L - D*t instead of -(L + D*t).
    auto s = prim(Primitive::Kind::Sphere);
    SurfaceHit h;
    CHECK(s->intersect(Ray({-0.8, 0.6, 0}, {1, 0, 0}), 1e-9, kInf, h));
    CHECK_NEAR(h.t, 1.6, 1e-9);
    CHECK_VEC(h.normal, Vec3(0.8, 0.6, 0), 1e-9);  // outward at the exit point
}

TEST(box_span) {
    auto b = prim(Primitive::Kind::Box);
    auto sp = spansOf(*b, Ray({-5, 0.5, 0}, {1, 0, 0}));
    CHECK(sp.size() == 1);
    CHECK_NEAR(sp[0].in.t, 4, 1e-12);
    CHECK_NEAR(sp[0].out.t, 6, 1e-12);
    CHECK_VEC(sp[0].in.normal, Vec3(-1, 0, 0), 1e-12);
    CHECK_VEC(sp[0].out.normal, Vec3(1, 0, 0), 1e-12);
    CHECK(spansOf(*b, Ray({-5, 1.5, 0}, {1, 0, 0})).empty());
}

TEST(cylinder_side_and_caps) {
    auto c = prim(Primitive::Kind::Cylinder);
    auto side = spansOf(*c, Ray({-5, 0, 0.5}, {1, 0, 0}));
    CHECK(side.size() == 1);
    CHECK_NEAR(side[0].in.t, 4, 1e-12);
    CHECK_VEC(side[0].in.normal, Vec3(-1, 0, 0), 1e-12);
    auto axial = spansOf(*c, Ray({0.2, 0, -3}, {0, 0, 1}));
    CHECK(axial.size() == 1);
    CHECK_NEAR(axial[0].in.t, 3, 1e-12);
    CHECK_NEAR(axial[0].out.t, 4, 1e-12);
    CHECK_VEC(axial[0].in.normal, Vec3(0, 0, -1), 1e-12);
    CHECK_VEC(axial[0].out.normal, Vec3(0, 0, 1), 1e-12);
}

TEST(cone_is_closed_solid) {
    auto c = prim(Primitive::Kind::Cone);
    auto side = spansOf(*c, Ray({-5, 0, 0.5}, {1, 0, 0}));
    CHECK(side.size() == 1);
    CHECK_NEAR(side[0].in.t, 4.5, 1e-12);
    CHECK_NEAR(side[0].out.t, 5.5, 1e-12);
    CHECK_VEC(side[0].in.normal, normalize(Vec3(-1, 0, -1)), 1e-9);
    // Along the axis: from the apex to the new base cap.
    auto axial = spansOf(*c, Ray({0, 0, -2}, {0, 0, 1}));
    CHECK(axial.size() == 1);
    CHECK_NEAR(axial[0].in.t, 2, 1e-9);
    CHECK_NEAR(axial[0].out.t, 3, 1e-12);
    CHECK_VEC(axial[0].out.normal, Vec3(0, 0, 1), 1e-12);
    // Never hits the lower nappe of the double cone.
    CHECK(spansOf(*c, Ray({-5, 0, -0.5}, {1, 0, 0})).empty());
}

TEST(plane_half_space) {
    auto p = prim(Primitive::Kind::Plane);
    SurfaceHit h;
    CHECK(p->intersect(Ray({0, 3, 0}, normalize(Vec3(1, -1, 0))), 1e-9, kInf, h));
    CHECK_NEAR(h.t, 3 * std::sqrt(2.0), 1e-9);
    CHECK_VEC(h.normal, Vec3(0, 1, 0), 1e-12);
    CHECK(!p->bounds().finite());
}

// ------------------------------------------------------------------ transforms

TEST(normals_use_inverse_transpose) {
    // Ellipsoid x^2/4 + y^2 = 1: at (sqrt2, sqrt(1/2)) the normal is along (x/4, y).
    auto e = prim(Primitive::Kind::Sphere, {2, 1, 1});
    const Vec3 p{std::sqrt(2.0), std::sqrt(0.5), 0};
    SurfaceHit h;
    CHECK(e->intersect(Ray(p * 2.0, normalize(-p)), 1e-9, kInf, h));
    CHECK_VEC(h.normal, normalize(Vec3(p.x / 4, p.y, 0)), 1e-9);
}

TEST(scale_then_rotate_keeps_boxes_rectangular) {
    // A 2x1x1 (half-size) box rotated 30 degrees about z must stay a box: its
    // corner (2,1) ends up at distance sqrt(5) from the centre.
    auto b = prim(Primitive::Kind::Box, {2, 1, 1}, {0, 0, 30});
    const double a = 30 * kPi / 180;
    const Vec3 corner{2 * std::cos(a) - 1 * std::sin(a), 2 * std::sin(a) + 1 * std::cos(a), 0};
    SurfaceHit h;
    // Ray towards the corner along the box's long diagonal direction hits exactly at the corner.
    CHECK(b->intersect(Ray(corner * 3.0, normalize(-corner)), 1e-9, kInf, h));
    CHECK_NEAR(h.t, 2 * length(corner), 1e-9);
    // Rotation about the view axis is visible (in 2017 it had no effect on scaled spheres).
    auto e = prim(Primitive::Kind::Sphere, {3, 1, 1}, {0, 0, 90});
    CHECK_NEAR(e->bounds().hi.y, 3, 1e-9);
    CHECK_NEAR(e->bounds().hi.x, 1, 1e-9);
}

// ------------------------------------------------------------------ CSG

TEST(csg_difference_flips_cavity_normals) {
    Csg c(Csg::Op::Difference, prim(Primitive::Kind::Box), prim(Primitive::Kind::Sphere, Vec3{0.5}));
    auto sp = spansOf(c, Ray({-5, 0, 0}, {1, 0, 0}));
    CHECK(sp.size() == 2);
    CHECK_NEAR(sp[0].in.t, 4, 1e-12);
    CHECK_NEAR(sp[0].out.t, 4.5, 1e-12);
    CHECK_VEC(sp[0].out.normal, Vec3(1, 0, 0), 1e-12);  // points into the cavity
    CHECK_NEAR(sp[1].in.t, 5.5, 1e-12);
    CHECK_VEC(sp[1].in.normal, Vec3(-1, 0, 0), 1e-12);
    CHECK_NEAR(sp[1].out.t, 6, 1e-12);
}

TEST(csg_union_and_intersection) {
    Csg u(Csg::Op::Union, prim(Primitive::Kind::Sphere, Vec3{1}, Vec3{0}, {-0.5, 0, 0}),
          prim(Primitive::Kind::Sphere, Vec3{1}, Vec3{0}, {0.5, 0, 0}));
    auto su = spansOf(u, Ray({-5, 0, 0}, {1, 0, 0}));
    CHECK(su.size() == 1);
    CHECK_NEAR(su[0].in.t, 3.5, 1e-12);
    CHECK_NEAR(su[0].out.t, 6.5, 1e-12);
    Csg i(Csg::Op::Intersection, prim(Primitive::Kind::Sphere, Vec3{1}, Vec3{0}, {-0.5, 0, 0}),
          prim(Primitive::Kind::Sphere, Vec3{1}, Vec3{0}, {0.5, 0, 0}));
    auto si = spansOf(i, Ray({-5, 0, 0}, {1, 0, 0}));
    CHECK(si.size() == 1);
    CHECK_NEAR(si[0].in.t, 4.5, 1e-12);
    CHECK_NEAR(si[0].out.t, 5.5, 1e-12);
    // Overlapping boxes: the 2017 MULTIPLY produced nothing for this case.
    Csg boxes(Csg::Op::Intersection, prim(Primitive::Kind::Box, Vec3{1}, Vec3{0}, {0, 0, -0.5}),
              prim(Primitive::Kind::Box, Vec3{1}, Vec3{0}, {0, 0, 0.5}));
    auto sb = spansOf(boxes, Ray({0, 0, -5}, {0, 0, 1}));
    CHECK(sb.size() == 1);
    CHECK_NEAR(sb[0].in.t, 4.5, 1e-12);
    CHECK_NEAR(sb[0].out.t, 5.5, 1e-12);
}

TEST(csg_ray_starting_inside) {
    Csg c(Csg::Op::Difference, prim(Primitive::Kind::Box), prim(Primitive::Kind::Sphere, Vec3{0.5}));
    SurfaceHit h;
    CHECK(c.intersect(Ray({0.75, 0, 0}, {1, 0, 0}), 1e-9, kInf, h));
    CHECK_NEAR(h.t, 0.25, 1e-12);
    CHECK_VEC(h.normal, Vec3(1, 0, 0), 1e-12);
    // Starting inside the cavity: first surface is the cavity wall.
    CHECK(c.intersect(Ray({0, 0, 0}, {1, 0, 0}), 1e-9, kInf, h));
    CHECK_NEAR(h.t, 0.5, 1e-12);
    CHECK_VEC(h.normal, Vec3(-1, 0, 0), 1e-12);
}

TEST(csg_nested) {
    // (box - sphere) intersected with a slab: two disjoint pieces along x.
    auto diff = std::make_unique<Csg>(Csg::Op::Difference, prim(Primitive::Kind::Box), prim(Primitive::Kind::Sphere, Vec3{0.5}));
    Csg c(Csg::Op::Intersection, std::move(diff), prim(Primitive::Kind::Box, {0.8, 2, 2}));
    auto sp = spansOf(c, Ray({-5, 0, 0}, {1, 0, 0}));
    CHECK(sp.size() == 2);
    CHECK_NEAR(sp[0].in.t, 4.2, 1e-12);
    CHECK_NEAR(sp[0].out.t, 4.5, 1e-12);
    CHECK_NEAR(sp[1].in.t, 5.5, 1e-12);
    CHECK_NEAR(sp[1].out.t, 5.8, 1e-12);
}

// ------------------------------------------------------------------ BVH and meshes

TEST(bvh_matches_brute_force) {
    Rng rng(42);
    std::vector<std::unique_ptr<Primitive>> spheres;
    std::vector<AABB> boxes;
    for (int i = 0; i < 2000; ++i) {
        const Vec3 c{rng.uniform() * 40 - 20, rng.uniform() * 40 - 20, rng.uniform() * 40 - 20};
        spheres.push_back(prim(Primitive::Kind::Sphere, Vec3{0.1 + rng.uniform() * 0.6}, Vec3{0}, c));
        boxes.push_back(spheres.back()->bounds());
    }
    Bvh bvh;
    bvh.build(boxes);
    int mismatches = 0, hits = 0;
    for (int i = 0; i < 2000; ++i) {
        const Ray ray({rng.uniform() * 50 - 25, rng.uniform() * 50 - 25, -40},
                      normalize(Vec3(rng.uniform() - 0.5, rng.uniform() - 0.5, 1)));
        double brute = kInf;
        for (const auto& s : spheres) {
            SurfaceHit h;
            if (s->intersect(ray, 1e-9, brute, h)) brute = h.t;
        }
        double tmax = kInf;
        bvh.closest(ray, 1e-9, tmax, [&](uint32_t idx, double lo, double& hi) {
            SurfaceHit h;
            if (!spheres[idx]->intersect(ray, lo, hi, h)) return false;
            hi = h.t;
            return true;
        });
        if (std::isfinite(brute)) ++hits;
        if (!(tmax == brute)) ++mismatches;
    }
    CHECK(hits > 100);
    CHECK(mismatches == 0);
}

TEST(mesh_obj_loading_and_hit) {
    const char* path = "test_quad.obj";
    {
        std::ofstream f(path);
        f << "# unit quad in the xy plane, as one polygon\nv -1 -1 0\nv 1 -1 0\nv 1 1 0\nv -1 1 0\nf 1 2 3 4\n";
    }
    std::string err;
    auto mesh = Mesh::load(path, Transform::fromSRT(Vec3{2}, Vec3{0}, Vec3{0, 0, 3}), mat(), false, err);
    CHECK(mesh != nullptr);
    if (!mesh) return;
    CHECK(mesh->primitiveCount() == 2);
    SurfaceHit h;
    CHECK(mesh->intersect(Ray({1.5, -1.5, 0}, {0, 0, 1}), 1e-9, kInf, h));
    CHECK_NEAR(h.t, 3, 1e-12);
    CHECK(!mesh->intersect(Ray({2.5, 0, 0}, {0, 0, 1}), 1e-9, kInf, h));
    std::remove(path);
    CHECK(Mesh::load("does_not_exist.obj", Transform(), mat(), false, err) == nullptr);
}

TEST(mesh_ply_ascii_and_binary) {
    // The same unit quad as above, as a polygon in ascii PLY and as two
    // triangles in big-endian binary PLY with an extra per-vertex property.
    const char* asciiPath = "test_quad_ascii.ply";
    {
        std::ofstream f(asciiPath, std::ios::binary);
        f << "ply\r\nformat ascii 1.0\r\ncomment made by the tests\r\nelement vertex 4\r\nproperty float x\r\n"
             "property float y\r\nproperty float z\r\nelement face 1\r\nproperty list uchar int vertex_indices\r\n"
             "end_header\r\n-1 -1 0\r\n1 -1 0\r\n1 1 0\r\n-1 1 0\r\n4 0 1 2 3\r\n";
    }
    const char* binaryPath = "test_quad_binary.ply";
    {
        std::ofstream f(binaryPath, std::ios::binary);
        f << "ply\nformat binary_big_endian 1.0\nelement vertex 4\nproperty double x\nproperty double y\n"
             "property uchar confidence\nproperty double z\nelement face 2\nproperty list uchar uint vertex_index\n"
             "end_header\n";
        auto putBigEndian = [&](uint64_t bits, int bytes) {
            for (int i = bytes - 1; i >= 0; --i) f.put(static_cast<char>((bits >> (8 * i)) & 0xff));
        };
        auto putDouble = [&](double d) {
            uint64_t bits;
            std::memcpy(&bits, &d, 8);
            putBigEndian(bits, 8);
        };
        const double xy[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (const auto& v : xy) {
            putDouble(v[0]);
            putDouble(v[1]);
            f.put(7);
            putDouble(0);
        }
        const uint32_t faces[2][3] = {{0, 1, 2}, {0, 2, 3}};
        for (const auto& t : faces) {
            f.put(3);
            for (uint32_t i : t) putBigEndian(i, 4);
        }
    }
    for (const char* path : {asciiPath, binaryPath}) {
        std::string err;
        auto mesh = Mesh::load(path, Transform::fromSRT(Vec3{2}, Vec3{0}, Vec3{0, 0, 3}), mat(), true, err);
        CHECK(mesh != nullptr);
        if (!mesh) {
            std::printf("    %s\n", err.c_str());
            continue;
        }
        CHECK(mesh->primitiveCount() == 2);
        SurfaceHit h;
        CHECK(mesh->intersect(Ray({1.5, -1.5, 0}, {0, 0, 1}), 1e-9, kInf, h));
        CHECK_NEAR(h.t, 3, 1e-12);
        CHECK_NEAR(std::fabs(h.normal.z), 1, 1e-12);
        CHECK(!mesh->intersect(Ray({2.5, 0, 0}, {0, 0, 1}), 1e-9, kInf, h));
        std::remove(path);
    }
    std::string err;
    {
        std::ofstream f("test_bad.ply", std::ios::binary);
        f << "ply\nformat ascii 1.0\nelement vertex 1\nproperty float x\nproperty float y\nproperty float z\n"
             "element face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n3 0 1 2\n";
    }
    CHECK(Mesh::load("test_bad.ply", Transform(), mat(), false, err) == nullptr);
    CHECK(err.find("out of range") != std::string::npos);
    std::remove("test_bad.ply");
}

// ------------------------------------------------------------------ optics

TEST(index_matched_glass_is_invisible) {
    // A transparent sphere with the refractive index of air must not bend
    // light. The 2017 refraction formula had a sign error that made it a lens.
    const std::string base =
        "OBJECTS[ CAMERA{ POSITION(0 0 6) LOOKAT(0 0 0) } SCENE{ AMBIENT(1 1 1) }\n"
        "BAR{ DIMENSIONS(6 6 0.01) POSITION(0 0 -4) MATERIAL(ambient=1; checker=1; checkerScale=2;) }\n";
    const Image without = renderString(base + "]", 48, 4);
    const Image with = renderString(
        base + "SPHERE{ DIMENSIONS(1.5 1.5 1.5) MATERIAL(transparency=1; ior=1.000293; fresnel=0;) } ]", 48, 4);
    double maxDiff = 0;
    for (int y = 0; y < 48; ++y)
        for (int x = 0; x < 48; ++x) maxDiff = std::max(maxDiff, maxAbsComponent(with.at(x, y) - without.at(x, y)));
    CHECK(maxDiff < 1e-9);
}

TEST(total_internal_reflection_keeps_energy) {
    // Lossless glass cube in a uniform environment: every pixel must show the
    // environment colour. Dropping totally reflected rays (2017) made it dark.
    const std::string sdl =
        "OBJECTS[ CAMERA{ POSITION(0 0.6 4) LOOKAT(0 0 0) fov=40; } SCENE{ AMBIENT(0 0 0) BACKGROUND(0.5 0.5 0.5) }\n"
        "BAR{ ROTATION(20 35 10) MATERIAL(transparency=1; ior=1.5; fresnel=0;) } ]";
    const Image img = renderString(sdl, 40, 40);
    int off = 0;
    for (int y = 0; y < 40; ++y)
        for (int x = 0; x < 40; ++x)
            if (maxAbsComponent(img.at(x, y) - Color{0.5}) > 1e-6) ++off;
    CHECK(off <= 8);  // a few pixels may exceed the bounce limit
}

TEST(snell_refraction_angle) {
    // A ray enters a glass half space (PLANE, y <= 0, ior 1.5) at 45 degrees
    // and lands on a detector 10 units below: red for x < 0, green for x > 0.
    // Snell's law puts the landing point 10 * tan(asin(sin45 / 1.5)) = 5.35
    // to the right of the entry point. (The 2017 formula bent it to ~2.6.)
    Scene scene;
    parseSceneString(
        "OBJECTS[ SCENE{ AMBIENT(1 1 1) }\n"
        "PLANE{ MATERIAL(transparency=1; ior=1.5;) }\n"
        "BAR{ DIMENSIONS(10 0.01 10) POSITION(0 -10 0) MATERIAL(ambient=1 0 0;) }\n"
        "BAR{ DIMENSIONS(10 0.02 10) POSITION(10 -10 0) MATERIAL(ambient=0 1 0;) } ]",
        ".", scene);
    Renderer r(scene, RenderSettings{});
    Renderer::Context ctx;
    const double shift = 10 * std::tan(std::asin(std::sin(kPi / 4) / 1.5));
    const Vec3 dir = normalize(Vec3(1, -1, 0));
    // Starting at (x0, 1, 0) the ray enters the glass at x0 + 1.
    const Color left = r.trace(Ray(Vec3(-1 - shift - 0.1, 1, 0), dir), 4, 1.0, ctx);
    const Color right = r.trace(Ray(Vec3(-1 - shift + 0.1, 1, 0), dir), 4, 1.0, ctx);
    CHECK(left.x > 0.5 && left.y < 0.1);
    CHECK(right.y > 0.5 && right.x < 0.1);
}

// ------------------------------------------------------------------ parser

TEST(parser_compact_syntax_and_named_materials) {
    Scene scene;
    auto out = parseSceneString(
        "// comment\nOBJECTS[\n CAMERA{ POSITION(1 2 3) LOOKAT(x=0; y=0; z=0;) fov=60; aperture=0.1; }\n"
        " LIGHT{ POSITION(0 5 0) COLOR(1 0.5 0.25) radius=0.3; }\n"
        " MATERIAL gold( MIRROR; reflectivity=0.6; diffuse=0.8 0.6 0.2; )\n"
        " SPHERE{ POSITION(0 1 0) MATERIAL(gold) }  BAR{ MATERIAL(gold; specularExponent=50;) }\n"
        " BOOL< SUBSTRACT: BAR{} SPHERE{} CYLINDER{} POSITION(5 0 0) MATERIAL(GLASS) >\n"
        "]\n",
        ".", scene);
    CHECK(out.warnings.empty());
    CHECK(scene.objectCount() == 3);
    CHECK(scene.primitiveCount() == 5);
    CHECK_NEAR(scene.camera.fovDegrees, 60, 0);
    CHECK_VEC(scene.camera.position, Vec3(1, 2, 3), 0);
    CHECK(scene.lights.size() == 1);
    CHECK_NEAR(scene.lights[0].radius, 0.3, 0);
    CHECK_VEC(scene.lights[0].color, Vec3(1, 0.5, 0.25), 0);
    // The BOOL's POSITION moves all of its children.
    SurfaceHit h;
    CHECK(scene.intersect(Ray({5.9, 0, -10}, {0, 0, 1}), 1e-9, kInf, h));
    CHECK_NEAR(h.t, 9, 1e-9);
    CHECK(h.material && h.material->transparency > 0.5);
}

TEST(parser_accepts_2017_quirks) {
    Scene scene;
    auto out = parseSceneString(
        "OBJECTS[\n\tCAMERA{\n\t\tPOSITION(\n\t\t\tx=0;\n\t\t\ty=0;\n\t\t\tz=5;\n\t\t)\n\t}\n"
        "\tBOOL<\n\t\tADD\n\t\tSPHERE{\n\t\t\tROTATION(\n\t\t\t\ta=;\n\t\t\t)\n\t\t\tMATERIAL(\n\t\t\t\tGLASS;\n"
        "\t\t\t\ttexture=checkered.bmp\n\t\t\t\tc=20;\n\t\t\t)\n\t\t}\n\t\tSPHERE{\n\t\t}\n",  // no '>' and no ']'
        ".", scene);
    CHECK(scene.objectCount() == 1);
    CHECK(out.warnings.size() >= 2);  // unclosed BOOL and OBJECTS, missing light
}

TEST(parser_reports_errors_with_line_numbers) {
    auto expectError = [](const std::string& sdl, const std::string& fragment) {
        Scene scene;
        try {
            parseSceneString(sdl, ".", scene, "test.sdl");
            ++g_checks;
            ++g_failures;
            std::printf("  FAILED: no error for: %s\n", sdl.c_str());
        } catch (const ParseError& e) {
            ++g_checks;
            if (std::string(e.what()).find(fragment) == std::string::npos) {
                ++g_failures;
                std::printf("  FAILED: error '%s' does not mention '%s'\n", e.what(), fragment.c_str());
            }
        }
    };
    expectError("OBJECTS[\n SPHERE{ MATERIAL(unobtainium) }\n]", "test.sdl:2");
    expectError("OBJECTS[\n\n TORUS{ }\n]", "unknown block 'TORUS'");
    expectError("OBJECTS[ SPHERE{ POSITION(x=abc;) } ]", "not a number");
    expectError("OBJECTS[ BOOL< XOR: SPHERE{} SPHERE{} > ]", "unknown BOOL operation");
    expectError("OBJECTS[ BOOL< ADD: MESH{ file=a.obj; } SPHERE{} > ]", "cannot be used inside BOOL");
    expectError("SPHERE{}", "must start with OBJECTS");
}

TEST(image_round_trip) {
    Image img(3, 2);
    img.at(0, 0) = {1, 0, 0};
    img.at(2, 1) = {0, 0.5, 1};
    std::string err;
    CHECK(img.save("test_roundtrip.png", 1.0, err));
    auto tex = Texture::load("test_roundtrip.png", err);
    CHECK(tex && tex->width() == 3 && tex->height() == 2);
    if (tex) {
        // Texture v runs bottom-up: v near 1 is the top row.
        CHECK_VEC(tex->sample(1.0 / 6, 0.75, false), Vec3(1, 0, 0), 1e-9);
        CHECK_VEC(tex->sample(5.0 / 6, 0.25, false), Vec3(0, 128 / 255.0, 1), 1e-9);
    }
    std::remove("test_roundtrip.png");
    CHECK(!img.save("test.xyz", 1.0, err));
}

// ------------------------------------------------------------- GPU export
// A small reference tracer that sees the scene only through the buffers
// GpuScene exports (the same data the WebGPU shader gets), checked against
// the CPU renderer's Scene::intersect.
namespace gpuref {

struct Bound {
    double t;
    uint32_t leaf;
    Vec3 localNormal;
};
using List = std::vector<std::pair<Bound, Bound>>;

struct Hit {
    double t = kInf;
    uint32_t object = GpuScene::kNone;
    Vec3 localNormal;  // primitives; for triangles the world normal is computed directly
    Vec3 worldNormal;
    bool triangle = false;
};

Vec3 toLocal(const GpuScene::Object& o, const Vec3& p, double w) {
    const float* r = o.rows;
    return {r[0] * p.x + r[1] * p.y + r[2] * p.z + r[3] * w, r[4] * p.x + r[5] * p.y + r[6] * p.z + r[7] * w,
            r[8] * p.x + r[9] * p.y + r[10] * p.z + r[11] * w};
}

Vec3 normalToWorld(const GpuScene::Object& o, const Vec3& n) {
    const float* r = o.rows;
    return normalize(Vec3{r[0], r[1], r[2]} * n.x + Vec3{r[4], r[5], r[6]} * n.y + Vec3{r[8], r[9], r[10]} * n.z);
}

bool leafSpan(const GpuScene::Object& o, const Ray& ray, Bound& in, Bound& out, uint32_t index) {
    Primitive p(static_cast<Primitive::Kind>(o.kind), Transform{}, nullptr);
    double t0, t1;
    Vec3 n0, n1;
    if (!p.localSpan(toLocal(o, ray.origin, 1), toLocal(o, ray.dir, 0), t0, n0, t1, n1)) return false;
    in = {t0, index, n0};
    out = {t1, index, n1};
    return true;
}

List combine(uint32_t op, const List& a, const List& b) {
    struct Event {
        Bound bound;
        bool enter, fromB;
    };
    std::vector<Event> events;
    for (const auto& s : a) events.push_back({s.first, true, false}), events.push_back({s.second, false, false});
    for (const auto& s : b) events.push_back({s.first, true, true}), events.push_back({s.second, false, true});
    std::stable_sort(events.begin(), events.end(), [](const Event& x, const Event& y) {
        if (x.bound.t != y.bound.t) return x.bound.t < y.bound.t;
        return x.enter && !y.enter;
    });
    List out;
    bool inA = false, inB = false, state = false;
    Bound current{};
    for (const Event& e : events) {
        (e.fromB ? inB : inA) = e.enter;
        const bool now = op == GpuScene::Union ? (inA || inB) : op == GpuScene::Difference ? (inA && !inB) : (inA && inB);
        if (now == state) continue;
        if (now) {
            current = e.bound;
        } else if (e.bound.t - current.t > 1e-9) {
            if (!out.empty() && current.t - out.back().second.t <= 1e-9) out.back().second = e.bound;
            else out.push_back({current, e.bound});
        }
        state = now;
    }
    return out;
}

List csgSpans(const GpuScene& g, const GpuScene::Object& o, const Ray& ray, size_t& maxStack) {
    std::vector<List> stack;
    for (uint32_t i = o.a; i < o.a + o.b; ++i) {
        const uint32_t word = g.misc[g.csgOffset + i];
        const uint32_t op = word >> 29, leaf = word & ((1u << 29) - 1);
        auto leafList = [&] {
            List l;
            Bound in{}, out{};
            if (leafSpan(g.objects[leaf], ray, in, out, leaf)) l.push_back({in, out});
            return l;
        };
        if (op == GpuScene::Push) {
            stack.push_back(leafList());
        } else if (op >= 5) {
            stack.back() = combine(op - 4, stack.back(), leafList());
        } else {
            List b = std::move(stack.back());
            stack.pop_back();
            stack.back() = combine(op, stack.back(), b);
        }
        maxStack = std::max(maxStack, stack.size());
    }
    return stack.size() == 1 ? stack.back() : List{};
}

void testObject(const GpuScene& g, uint32_t index, const Ray& ray, double tmin, Hit& best, size_t& maxStack) {
    const GpuScene::Object& o = g.objects[index];
    auto take = [&](const Bound& b) {
        if (!(b.t > tmin && b.t < best.t)) return false;
        best = Hit{};
        best.t = b.t;
        best.object = b.leaf;
        best.localNormal = b.localNormal;
        return true;
    };
    if (o.kind <= GpuScene::Plane) {
        Bound in{}, out{};
        if (leafSpan(o, ray, in, out, index) && !take(in)) take(out);
    } else if (o.kind == GpuScene::CsgObject) {
        for (const auto& s : csgSpans(g, o, ray, maxStack)) {
            if (take(s.first) || take(s.second) || s.first.t >= best.t) break;
        }
    }
}

// Triangles of the mesh object `index`, with the ray in the mesh's space.
void testTriangles(const GpuScene& g, uint32_t index, const Ray& local, uint32_t first, uint32_t count, double tmin,
                   Hit& best) {
    auto vertex = [&](uint32_t i) { return Vec3{g.vertices[4 * i], g.vertices[4 * i + 1], g.vertices[4 * i + 2]}; };
    for (uint32_t tri = first; tri < first + count; ++tri) {
        const uint32_t* v = &g.triangles[6 * tri];
        const Vec3 p0 = vertex(v[0]), e1 = vertex(v[1]) - p0, e2 = vertex(v[2]) - p0;
        const Vec3 pv = cross(local.dir, e2);
        const double det = dot(e1, pv);
        if (det == 0) continue;
        const Vec3 tv = local.origin - p0;
        const double u = dot(tv, pv) / det;
        const Vec3 qv = cross(tv, e1);
        const double w = dot(local.dir, qv) / det;
        const double t = dot(e2, qv) / det;
        if (u < 0 || u > 1 || w < 0 || u + w > 1 || t <= tmin || t >= best.t) continue;
        best = Hit{};
        best.t = t;
        best.object = index;
        best.triangle = true;
        best.worldNormal = normalToWorld(g.objects[index], normalize(cross(e1, e2)));
    }
}

// Where the ray enters a node's box, or infinity if it misses it.
double boxEntry(const GpuScene::Node& n, const Ray& ray, double tmin, double tmax) {
    double t;
    return AABB{{n.lo[0], n.lo[1], n.lo[2]}, {n.hi[0], n.hi[1], n.hi[2]}}.hit(ray, tmin, tmax, &t) ? t : kInf;
}

// Walks the scene's BVH and the meshes' with one stack, as the shader does: on
// with the nearer child, the farther one kept for later. A leaf's mesh objects
// wait on the stack, and entering one leaves an entry that restores the world
// ray. `maxTraversal` is the most entries the stack held.
Hit intersect(const GpuScene& g, const Ray& ray, double tmin, size_t& maxStack, size_t& maxTraversal) {
    constexpr uint32_t kMesh = 1u << 30, kInstance = 2u << 30, kRestore = 3u << 30, kTag = 3u << 30;
    constexpr uint32_t kNone = GpuScene::kNone;
    Hit best;
    Ray walked = ray;  // the ray in the space of the BVH being walked
    uint32_t instance = kNone;
    std::vector<uint32_t> stack;
    auto push = [&](uint32_t entry) {
        stack.push_back(entry);
        maxTraversal = std::max(maxTraversal, stack.size());
    };
    auto visitObjects = [&](uint32_t first, uint32_t count) {
        for (uint32_t i = first; i < first + count; ++i) {
            if (g.objects[i].kind == GpuScene::MeshObject) push(kInstance | i);
            else testObject(g, i, ray, tmin, best, maxStack);
        }
    };
    uint32_t node = g.boundedCount > 0 ? 0 : kNone;
    bool check = true;  // the node's own box: it may have waited on the stack while best.t shrank
    bool unboundedLeft = g.unboundedCount > 0;
    for (;;) {
        if (node == kNone) {
            if (stack.empty()) {
                if (!unboundedLeft) break;
                unboundedLeft = false;
                visitObjects(g.boundedCount, g.unboundedCount);
                continue;
            }
            const uint32_t entry = stack.back();
            stack.pop_back();
            if ((entry & kTag) == kRestore) {
                walked = ray;
                instance = kNone;
                continue;
            }
            if ((entry & kTag) == kInstance) {
                instance = entry & ~kTag;
                const GpuScene::Object& o = g.objects[instance];
                walked = Ray(toLocal(o, ray.origin, 1), toLocal(o, ray.dir, 0));
                push(kRestore);
                node = o.a == kNone ? kNone : kMesh | o.a;
            } else {
                node = entry;
            }
            check = true;
            continue;
        }
        const uint32_t tag = node & kTag, index = node & ~kTag;
        const GpuScene::Node& n = g.nodes[index];
        if (check && boxEntry(n, walked, tmin, best.t) == kInf) {
            node = kNone;
            continue;
        }
        check = false;
        if (n.count == 0) {
            const uint32_t left = index + 1, right = n.a;
            const double tl = boxEntry(g.nodes[left], walked, tmin, best.t);
            const double tr = boxEntry(g.nodes[right], walked, tmin, best.t);
            if (tl < kInf && tr < kInf) {
                node = tag | (tl <= tr ? left : right);
                push(tag | (tl <= tr ? right : left));
            } else {
                node = tl < kInf ? tag | left : tr < kInf ? tag | right : kNone;
            }
            continue;
        }
        node = kNone;
        if (tag == kMesh) testTriangles(g, instance, walked, n.a, n.count, tmin, best);
        else visitObjects(n.a, n.count);
    }
    if (best.object != kNone && !best.triangle) {
        const GpuScene::Object& o = g.objects[best.object];
        best.worldNormal = normalToWorld(o, best.localNormal);
        if (o.b == 1 && o.kind <= GpuScene::Plane) best.worldNormal = -best.worldNormal;
    }
    return best;
}

Vec3 diffuseOf(const GpuScene& g, uint32_t material) {
    auto f = [&](int word) {
        float v;
        std::memcpy(&v, &g.materials[material * GpuScene::kMaterialWords + word], sizeof v);
        return static_cast<double>(v);
    };
    return {f(4), f(5), f(6)};
}

}  // namespace gpuref

TEST(gpu_scene_matches_cpu_intersections) {
    {
        std::ofstream f("gpu_test_tetra.obj");
        f << "v 0 0 0\nv 1 0 0\nv 0 1 0\nv 0 0 1\nf 1 3 2\nf 1 2 4\nf 1 4 3\nf 2 3 4\n";
    }
    Scene scene;
    parseSceneString(
        "OBJECTS[ CAMERA{ POSITION(0 2 -12) LOOKAT(0 0 0) } LIGHT{ POSITION(0 9 0) }\n"
        "PLANE{ POSITION(0 -2 0) MATERIAL(diffuse=0.1 0.2 0.3;) }\n"
        "SPHERE{ POSITION(-3 0 0) DIMENSIONS(1 0.5 1) ROTATION(10 20 30) MATERIAL(diffuse=0.4 0 0;) }\n"
        "CONE{ POSITION(3 -1 0) ROTATION(-90 0 0) MATERIAL(diffuse=0 0.4 0;) }\n"
        "BOOL< SUBSTRACT: CYLINDER{ DIMENSIONS(1 1 2) ROTATION(-90 0 0) MATERIAL(diffuse=0.9 0 0;) }\n"
        "  BAR{ DIMENSIONS(0.2 3 0.2) POSITION(1 1 0) } SPHERE{ DIMENSIONS(0.6 0.6 0.6) POSITION(0 2 0) }\n"
        "  BAR{ DIMENSIONS(2 0.1 0.1) POSITION(0 1 0) } POSITION(0 0 3) MATERIAL(diffuse=0.5 0.5 0;) >\n"
        "BOOL< ADD: SPHERE{ POSITION(-1 0 -3) MATERIAL(diffuse=0.1 0.1 0.9;) }\n"
        "  BOOL< MULTIPLY: BAR{ POSITION(1 0 -3) MATERIAL(diffuse=0.2 0.7 0.2;) }\n"
        "    SPHERE{ DIMENSIONS(1.3 1.3 1.3) POSITION(1 0 -3) MATERIAL(diffuse=0.7 0.2 0.7;) } > >\n"
        "BOOL< SUBSTRACT: BOOL< SUBSTRACT: BAR{} SPHERE{ DIMENSIONS(1.2 1.2 1.2) } >\n"
        "  CYLINDER{ DIMENSIONS(0.5 0.5 3) POSITION(0 0 -1.5) } POSITION(0 0 -6) >\n"
        "BOOL< MULTIPLY: BOOL< ADD: SPHERE{} BAR{ DIMENSIONS(0.5 0.5 2) } >\n"
        "  BOOL< ADD: BAR{ DIMENSIONS(2 0.5 0.5) } CYLINDER{ DIMENSIONS(0.7 0.7 1) } > POSITION(-6 0 0) >\n"
        "MESH{ file=gpu_test_tetra.obj; POSITION(4 1 -3) DIMENSIONS(1 2 1) MATERIAL(diffuse=0.3 0.3 0.3;) }\n"
        "MESH{ file=gpu_test_tetra.obj; POSITION(-4 1 3) ROTATION(0 45 0) }\n"
        "BOOL< ADD: PLANE{ ROTATION(0 0 90) POSITION(9 0 0) } SPHERE{ POSITION(9 0 0) } > ]",
        ".", scene);
    std::remove("gpu_test_tetra.obj");

    GpuScene g;
    std::string error;
    CHECK(GpuScene::build(scene, g, error));
    CHECK(error.empty());
    CHECK(g.unboundedCount == 2);  // the floor and the union with a plane in it
    CHECK(g.boundedCount + g.unboundedCount == scene.objectCount());
    CHECK(g.meshCount == 1);  // both MESH objects share one copy of the triangles
    CHECK(g.triangleCount == 4);
    CHECK(g.csgPrograms == 5);
    CHECK(g.csgStack == 2);  // only the intersection of two unions needs a second list
    CHECK(g.lightCount == 1);

    // The column-like BOOL: a cylinder minus three solids is one push and three
    // "minus leaf" instructions; its leaves all wear the BOOL's material, and
    // the subtracted ones have flipped normals.
    bool foundColumn = false;
    for (const GpuScene::Object& o : g.objects) {
        if (o.kind != GpuScene::CsgObject || o.b != 4) continue;
        const uint32_t* code = &g.misc[g.csgOffset + o.a];
        if (code[0] >> 29 != GpuScene::Push || g.objects[code[0] & 0x1fffffff].kind != GpuScene::Cylinder) continue;
        foundColumn = true;
        for (int i = 0; i < 4; ++i) {
            const GpuScene::Object& leaf = g.objects[code[i] & 0x1fffffff];
            CHECK((code[i] >> 29) == (i == 0 ? GpuScene::Push : GpuScene::DifferenceLeaf));
            CHECK(leaf.b == (i == 0 ? 0u : 1u));
            CHECK_VEC(gpuref::diffuseOf(g, leaf.material), Vec3(0.5, 0.5, 0), 1e-6);
        }
    }
    CHECK(foundColumn);

    // Random rays through the scene hit the same surfaces in both.
    Rng rng(7);
    int hits = 0, mismatches = 0;
    size_t maxStack = 0, maxTraversal = 0;
    for (int i = 0; i < 20000; ++i) {
        const Vec3 origin{rng.uniform() * 24 - 12, rng.uniform() * 10 - 3, rng.uniform() * 24 - 12};
        const Vec3 target{rng.uniform() * 16 - 8, rng.uniform() * 4 - 2, rng.uniform() * 12 - 6};
        const Ray ray(origin, normalize(target - origin));
        SurfaceHit cpu;
        const bool found = scene.intersect(ray, 1e-9, kInf, cpu);
        const gpuref::Hit ref = gpuref::intersect(g, ray, 1e-9, maxStack, maxTraversal);
        bool same = found == (ref.object != GpuScene::kNone);
        if (same && found) {
            ++hits;
            same = std::fabs(cpu.t - ref.t) <= 1e-4 * (1 + cpu.t) && dot(cpu.normal, ref.worldNormal) > 0.999 &&
                   length(cpu.material->diffuse - gpuref::diffuseOf(g, g.objects[ref.object].material)) < 1e-6;
        }
        if (!same) ++mismatches;
    }
    CHECK(hits > 8000);
    CHECK(mismatches <= 20);  // rays that graze an edge may go either way in single precision
    CHECK(maxStack == 2);
    // The shader's one traversal stack never holds more than the exporter allows for.
    CHECK(maxTraversal >= 2);
    CHECK(maxTraversal <= static_cast<size_t>(g.traversalStack));
    CHECK(g.traversalStack <= GpuScene::kMaxTraversalStack);
    std::printf("  %d hits, %d mismatches, traversal stack %zu of %d\n", hits, mismatches, maxTraversal,
                g.traversalStack);
}

TEST(gpu_traversal_stack_stays_within_bound) {
    // Deeper BVHs than the scene above: a cloud of spheres, and a wavy sheet
    // of triangles placed three times over, so leaves hold several meshes.
    {
        std::ofstream f("gpu_test_sheet.obj");
        const int n = 30;
        for (int z = 0; z <= n; ++z)
            for (int x = 0; x <= n; ++x)
                f << "v " << x / double(n) << ' ' << 0.1 * std::sin(x * 0.7) * std::cos(z * 0.5) << ' '
                  << z / double(n) << '\n';
        for (int z = 0; z < n; ++z)
            for (int x = 0; x < n; ++x) {
                const int a = z * (n + 1) + x + 1, b = a + 1, c = a + n + 1, d = c + 1;
                f << "f " << a << ' ' << b << ' ' << d << "\nf " << a << ' ' << d << ' ' << c << '\n';
            }
    }
    std::string text = "OBJECTS[ CAMERA{ POSITION(0 0 -20) LOOKAT(0 0 0) } LIGHT{ POSITION(0 20 0) }\n";
    Rng place(3);
    for (int i = 0; i < 400; ++i) {
        const double r = 0.05 + 0.2 * place.uniform();
        text += "SPHERE{ POSITION(" + std::to_string(place.uniform() * 16 - 8) + ' ' +
                std::to_string(place.uniform() * 16 - 8) + ' ' + std::to_string(place.uniform() * 16 - 8) +
                ") DIMENSIONS(" + std::to_string(r) + ' ' + std::to_string(r) + ' ' + std::to_string(r) + ") }\n";
    }
    for (int i = 0; i < 3; ++i)
        text += "MESH{ file=gpu_test_sheet.obj; POSITION(-2 " + std::to_string(i * 0.3) + " -2) DIMENSIONS(4 4 4) }\n";
    text += "]";
    Scene scene;
    parseSceneString(text, ".", scene);
    std::remove("gpu_test_sheet.obj");

    GpuScene g;
    std::string error;
    CHECK(GpuScene::build(scene, g, error));
    CHECK(g.triangleCount == 1800);
    CHECK(g.traversalStack > 10);
    CHECK(g.traversalStack <= GpuScene::kMaxTraversalStack);

    Rng rng(11);
    int hits = 0, mismatches = 0;
    size_t maxStack = 0, maxTraversal = 0;
    for (int i = 0; i < 5000; ++i) {
        const Vec3 origin{rng.uniform() * 30 - 15, rng.uniform() * 30 - 15, rng.uniform() * 30 - 15};
        const Vec3 target{rng.uniform() * 8 - 4, rng.uniform() * 8 - 4, rng.uniform() * 8 - 4};
        const Ray ray(origin, normalize(target - origin));
        SurfaceHit cpu;
        const bool found = scene.intersect(ray, 1e-9, kInf, cpu);
        const gpuref::Hit ref = gpuref::intersect(g, ray, 1e-9, maxStack, maxTraversal);
        bool same = found == (ref.object != GpuScene::kNone);
        if (same && found) {
            ++hits;
            same = std::fabs(cpu.t - ref.t) <= 1e-4 * (1 + cpu.t);
        }
        if (!same) ++mismatches;
    }
    CHECK(hits > 1000);
    CHECK(mismatches <= 10);
    CHECK(maxTraversal > 6);
    CHECK(maxTraversal <= static_cast<size_t>(g.traversalStack));
    std::printf("  %d hits, %d mismatches, traversal stack %zu of %d\n", hits, mismatches, maxTraversal,
                g.traversalStack);
}

TEST(gpu_scene_rejects_too_deep_csg) {
    // Alternating unions and intersections of equally deep operands cannot be
    // flattened: each level needs one more span list.
    std::function<std::string(int)> nested = [&](int level) -> std::string {
        if (level == 0) return "SPHERE{ DIMENSIONS(1 0.8 0.6) }";
        return std::string("BOOL< ") + (level % 2 ? "ADD: " : "MULTIPLY: ") + nested(level - 1) + " " +
               nested(level - 1) + " POSITION(0.1 0 0) >";
    };
    for (int level : {4, 5}) {
        Scene scene;
        parseSceneString("OBJECTS[ " + nested(level) + " ]", ".", scene);
        GpuScene g;
        std::string error;
        const bool ok = GpuScene::build(scene, g, error);
        CHECK(ok == (level == 4));
        if (ok) CHECK(g.csgStack == 4);
        else CHECK(error.find("nested too deeply") != std::string::npos);
    }
}

}  // namespace

int main() {
    for (auto& [name, fn] : registry()) {
        const int before = g_failures;
        fn();
        std::printf("%s %s\n", g_failures == before ? "[ ok ]" : "[FAIL]", name);
    }
    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
