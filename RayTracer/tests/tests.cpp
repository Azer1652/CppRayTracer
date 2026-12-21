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

// A solid just after time t on the ray: whether the ray is inside it, since
// when and through which surface, and a time before which that cannot change.
struct State {
    bool inside = false;
    double next = kInf;
    double since = -kInf;
    Bound at{};
};

State leafState(const GpuScene& g, uint32_t leaf, const Ray& ray, double t) {
    Bound in{}, out{};
    if (!leafSpan(g.objects[leaf], ray, in, out, leaf)) return {};
    if (t < in.t) return {false, in.t, -kInf, {}};
    if (t < out.t) return {true, out.t, in.t, in};
    return {false, kInf, out.t, out};
}

// a & b, with the operands or the result negated for the other operations. The
// ray cannot enter a & b before it is in both, nor leave it before it leaves
// one. Where two surfaces coincide, the choice is that of Csg::combine, which
// handles entries before exits and a before b.
State combine(uint32_t op, const State& a, const State& b) {
    const bool isUnion = op == GpuScene::Union, isDifference = op == GpuScene::Difference;
    const bool inA = a.inside != isUnion, inB = b.inside != (isUnion || isDifference);
    const bool nextIsA = inA == inB ? (a.next <= b.next) == inA : !inA;
    const bool sinceIsA = inA == inB ? (inA ? a.since > b.since : a.since < b.since || (a.since == b.since && !isDifference))
                                     : !inA;
    return {(inA && inB) != isUnion, (nextIsA ? a : b).next, (sinceIsA ? a : b).since, (sinceIsA ? a : b).at};
}

struct Stats {
    size_t csgStack = 0;     // results held at once
    size_t levels = 0;       // of a BVH, remembered at once
};

State runProgram(const GpuScene& g, const GpuScene::Object& o, const Ray& ray, double t, bool wasInside, Stats& stats) {
    std::vector<State> stack;
    for (uint32_t i = o.a; i < o.a + o.b; ++i) {
        const uint32_t word = g.misc[g.csgOffset + i];
        const uint32_t op = word >> 29, leaf = word & ((1u << 29) - 1);
        if (op == GpuScene::Push) {
            stack.push_back(leafState(g, leaf, ray, t));
        } else if (op >= 5) {
            // The top already decides: outside a in a - b and a & b, inside a in
            // a | b. (Leaving a - b, b's surface may coincide with a's and win.)
            if (stack.back().inside == (op == GpuScene::UnionLeaf) && !(wasInside && op == GpuScene::DifferenceLeaf)) continue;
            stack.back() = combine(op - 4, stack.back(), leafState(g, leaf, ray, t));
        } else {
            const State b = stack.back();
            stack.pop_back();
            stack.back() = combine(op, stack.back(), b);
            continue;
        }
        stats.csgStack = std::max(stats.csgStack, stack.size());
    }
    return stack.back();
}

void testObject(const GpuScene& g, uint32_t index, const Ray& ray, double tmin, Hit& best, Stats& stats) {
    const GpuScene::Object& o = g.objects[index];
    auto take = [&](const Bound& b) {
        best = Hit{};
        best.t = b.t;
        best.object = b.leaf;
        best.localNormal = b.localNormal;
    };
    if (o.kind <= GpuScene::Plane) {
        Bound in{}, out{};
        if (!leafSpan(o, ray, in, out, index)) return;
        const Bound& at = in.t > tmin ? in : out;
        if (at.t > tmin && at.t < best.t) take(at);
    } else if (o.kind == GpuScene::CsgObject) {
        // From one time the solid may change to the next, until it does. Looking
        // a little past each skips slivers and gaps that are rounding errors.
        State s = runProgram(g, o, ray, tmin, false, stats);
        const bool inside = s.inside;
        while (s.next < best.t) {
            s = runProgram(g, o, ray, s.next + 4e-6 * (1 + std::fabs(s.next)), inside, stats);
            if (s.inside != inside) {
                if (s.since < best.t) take(s.at);
                break;
            }
        }
    }
}

double word(const GpuScene& g, size_t i) {
    float v;
    std::memcpy(&v, &g.triangles[i], sizeof v);
    return v;
}

// Triangles of the mesh object `index`, with the ray in the mesh's space.
void testTriangles(const GpuScene& g, uint32_t index, const Ray& local, uint32_t first, uint32_t count, double tmin,
                   Hit& best) {
    for (uint32_t tri = first; tri < first + count; ++tri) {
        const size_t w = GpuScene::kTriangleWords * static_cast<size_t>(tri);
        const Vec3 p0{word(g, w), word(g, w + 1), word(g, w + 2)}, e1{word(g, w + 4), word(g, w + 5), word(g, w + 6)},
            e2{word(g, w + 8), word(g, w + 9), word(g, w + 10)};
        const Vec3 pv = cross(local.dir, e2);
        const double det = dot(e1, pv);
        if (det == 0) continue;
        const Vec3 tv = local.origin - p0;
        const double u = dot(tv, pv) / det;
        const Vec3 qv = cross(tv, e1);
        const double v = dot(local.dir, qv) / det;
        const double t = dot(e2, qv) / det;
        if (u < 0 || u > 1 || v < 0 || u + v > 1 || t <= tmin || t >= best.t) continue;
        best = Hit{};
        best.t = t;
        best.object = index;
        best.triangle = true;
        best.worldNormal = normalToWorld(g.objects[index], normalize(cross(e1, e2)));
    }
}

// Where the ray enters a box, or infinity if it misses it.
double boxEntry(const float (&lo)[3], const float (&hi)[3], const Ray& ray, double tmin, double tmax) {
    double t;
    return AABB{{lo[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]}}.hit(ray, tmin, tmax, &t) ? t : kInf;
}

// Walks the BVHs without a stack, as the shader does. `trail` has a bit for
// every level above the current node, the node itself in the lowest: whether
// its farther child is still to be visited. To go back up, follow the parents
// to the lowest level with its bit set, and visit the farther child there.
Hit intersect(const GpuScene& g, const Ray& ray, double tmin, Stats& stats) {
    constexpr uint32_t kNone = GpuScene::kNone;
    Hit best;
    Ray walked = ray;                  // the ray in the space of the BVH being walked
    uint32_t instance = kNone;         // the mesh object whose BVH is being walked
    uint32_t node = g.boundedCount > 0 ? 0 : kNone, trail = 0;
    bool fresh = true;                 // first visit of the node, or back for the farther child
    uint32_t backNode = kNone, backTrail = 0;  // where the scene's BVH goes on after a mesh
    uint32_t object = 0, objectEnd = 0;        // objects of the leaf still to test
    bool unboundedLeft = g.unboundedCount > 0;
    size_t level = 0, backLevel = 0;
    for (;;) {
        uint32_t leaf = 0;
        while (node != kNone && leaf == 0) {
            const GpuScene::Node& n = g.nodes[node];
            const double t0 = boxEntry(n.lo0, n.hi0, walked, tmin, best.t), t1 = boxEntry(n.lo1, n.hi1, walked, tmin, best.t);
            const bool firstIsNearer = t0 <= t1;
            uint32_t child = kNone;
            if (fresh) {
                stats.levels = std::max(stats.levels, ++level);
                trail = trail << 1 | (t0 < kInf && t1 < kInf ? 1u : 0u);
                if (std::min(t0, t1) < kInf) child = firstIsNearer ? n.child0 : n.child1;
            } else {
                trail &= ~1u;
                if (std::max(t0, t1) < kInf) child = firstIsNearer ? n.child1 : n.child0;
            }
            if (child != kNone && !(child & GpuScene::kLeaf)) {
                node = child;
                fresh = true;
                continue;
            }
            if (child != kNone) leaf = child;
            if (trail == 0) {
                node = kNone;
                level = 0;
            } else {
                for (; !(trail & 1); trail >>= 1, --level) node = g.nodes[node].parent;
                fresh = false;
            }
        }
        if (leaf != 0) {
            const uint32_t first = leaf & 0x0fffffffu, count = leaf >> 28 & 7;
            if (instance != kNone) testTriangles(g, instance, walked, first, count, tmin, best);
            else object = first, objectEnd = first + count;
        }
        if (instance != kNone) {
            if (node != kNone) continue;
            instance = kNone;  // done with the mesh
            walked = ray;
            node = backNode;
            trail = backTrail;
            fresh = false;
            level = backLevel;
        }
        while (object < objectEnd && instance == kNone) {
            const uint32_t i = object++;
            const GpuScene::Object& o = g.objects[i];
            if (o.kind != GpuScene::MeshObject) {
                testObject(g, i, ray, tmin, best, stats);
            } else if (o.a != kNone) {
                instance = i;
                walked = Ray(toLocal(o, ray.origin, 1), toLocal(o, ray.dir, 0));
                backNode = node;
                backTrail = trail;
                backLevel = level;
                node = o.a;
                trail = 0;
                fresh = true;
                level = 0;
            }
        }
        if (node != kNone || instance != kNone) continue;
        if (!unboundedLeft) break;
        unboundedLeft = false;
        object = g.boundedCount;
        objectEnd = g.boundedCount + g.unboundedCount;
    }
    if (best.object != kNone && !best.triangle) {
        const GpuScene::Object& o = g.objects[best.object];
        best.worldNormal = normalToWorld(o, best.localNormal);
        if (o.b & GpuScene::kFlipped) best.worldNormal = -best.worldNormal;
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
            CHECK(leaf.b == (i == 0 ? 0u : GpuScene::kFlipped));
            CHECK_VEC(gpuref::diffuseOf(g, leaf.material), Vec3(0.5, 0.5, 0), 1e-6);
        }
    }
    CHECK(foundColumn);

    // Random rays through the scene hit the same surfaces in both.
    Rng rng(7);
    int hits = 0, mismatches = 0;
    gpuref::Stats stats;
    for (int i = 0; i < 20000; ++i) {
        const Vec3 origin{rng.uniform() * 24 - 12, rng.uniform() * 10 - 3, rng.uniform() * 24 - 12};
        const Vec3 target{rng.uniform() * 16 - 8, rng.uniform() * 4 - 2, rng.uniform() * 12 - 6};
        const Ray ray(origin, normalize(target - origin));
        SurfaceHit cpu;
        const bool found = scene.intersect(ray, 1e-9, kInf, cpu);
        const gpuref::Hit ref = gpuref::intersect(g, ray, 1e-9, stats);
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
    CHECK(stats.csgStack == 2);
    CHECK(g.bvhDepth >= 2 && g.bvhDepth <= GpuScene::kMaxBvhDepth);
    std::printf("  %d hits, %d mismatches\n", hits, mismatches);
}

TEST(gpu_scene_coincident_faces) {
    // Solids that share faces: which one's material shows is a matter of the
    // order Csg::combine handles their surfaces in, on the way in and out.
    const char* ops[] = {"ADD", "SUBSTRACT", "MULTIPLY"};
    const char* seconds[] = {"BAR{ POSITION(0 0 0.5) MATERIAL(diffuse=0 0.6 0;) }",
                             "BAR{ POSITION(0 0 1.5) MATERIAL(diffuse=0 0.6 0;) }",
                             "BAR{ DIMENSIONS(1 0.5 1) POSITION(0 0.5 0) MATERIAL(diffuse=0 0.6 0;) }"};
    std::string text = "OBJECTS[ CAMERA{ POSITION(0 0 -20) LOOKAT(0 0 0) } LIGHT{ POSITION(0 20 0) }\n";
    for (int i = 0; i < 9; ++i)
        text += std::string("BOOL< ") + ops[i / 3] + ": BAR{ MATERIAL(diffuse=0 0 0.6;) } " + seconds[i % 3] + " POSITION(" +
                std::to_string(4 * (i % 3) - 4) + " " + std::to_string(4 * (i / 3) - 4) + " 0) >\n";
    Scene scene;
    parseSceneString(text + "]", ".", scene);
    GpuScene g;
    std::string error;
    CHECK(GpuScene::build(scene, g, error));
    CHECK(g.csgPrograms == 9);
    Rng rng(5);
    int hits = 0, mismatches = 0;
    gpuref::Stats stats;
    for (int i = 0; i < 20000; ++i) {
        // Half of the rays start inside the solids' bounds, to see them from within.
        const double reach = i % 2 ? 6 : 14;
        const Vec3 origin{rng.uniform() * 2 * reach - reach, rng.uniform() * 2 * reach - reach, rng.uniform() * 4 - 2 + (i % 2 ? 0 : 9)};
        const Vec3 target{rng.uniform() * 11 - 5.5, rng.uniform() * 11 - 5.5, rng.uniform() * 2 - 1};
        const Ray ray(origin, normalize(target - origin));
        SurfaceHit cpu;
        const bool found = scene.intersect(ray, 1e-9, kInf, cpu);
        const gpuref::Hit ref = gpuref::intersect(g, ray, 1e-9, stats);
        bool same = found == (ref.object != GpuScene::kNone);
        if (same && found) {
            ++hits;
            same = std::fabs(cpu.t - ref.t) <= 1e-4 * (1 + cpu.t) && dot(cpu.normal, ref.worldNormal) > 0.999 &&
                   length(cpu.material->diffuse - gpuref::diffuseOf(g, g.objects[ref.object].material)) < 1e-6;
        }
        if (!same) ++mismatches;
    }
    CHECK(hits > 5000);
    CHECK(mismatches <= 20);
    std::printf("  %d hits, %d mismatches\n", hits, mismatches);
}

TEST(gpu_scene_deep_bvhs) {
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
    CHECK(g.bvhDepth > 8);
    CHECK(g.bvhDepth <= GpuScene::kMaxBvhDepth);

    Rng rng(11);
    int hits = 0, mismatches = 0;
    gpuref::Stats stats;
    for (int i = 0; i < 5000; ++i) {
        const Vec3 origin{rng.uniform() * 30 - 15, rng.uniform() * 30 - 15, rng.uniform() * 30 - 15};
        const Vec3 target{rng.uniform() * 8 - 4, rng.uniform() * 8 - 4, rng.uniform() * 8 - 4};
        const Ray ray(origin, normalize(target - origin));
        SurfaceHit cpu;
        const bool found = scene.intersect(ray, 1e-9, kInf, cpu);
        const gpuref::Hit ref = gpuref::intersect(g, ray, 1e-9, stats);
        bool same = found == (ref.object != GpuScene::kNone);
        if (same && found) {
            ++hits;
            same = std::fabs(cpu.t - ref.t) <= 1e-4 * (1 + cpu.t);
        }
        if (!same) ++mismatches;
    }
    CHECK(hits > 1000);
    CHECK(mismatches <= 10);
    CHECK(stats.levels > 6);
    CHECK(stats.levels <= static_cast<size_t>(g.bvhDepth));
    std::printf("  %d hits, %d mismatches; went down %zu of %d levels\n", hits, mismatches, stats.levels, g.bvhDepth);
}

TEST(bvh_depth_is_bounded) {
    // Boxes at exponentially growing distances make the area heuristic split
    // off one at a time; without a limit the tree would be 200 levels deep.
    std::vector<AABB> boxes;
    double x = 1;
    for (int i = 0; i < 200; ++i, x *= 1.5) boxes.push_back({{x, 0, 0}, {x * 1.01, 1, 1}});
    Bvh bvh;
    bvh.build(boxes);
    const std::vector<Bvh::Node>& nodes = bvh.nodes();
    std::vector<int> depth(nodes.size(), 0);
    int deepest = 0;
    size_t items = 0;
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].count > 0) {
            CHECK(nodes[i].count <= 4);
            items += nodes[i].count;
            continue;
        }
        depth[i + 1] = depth[nodes[i].first] = depth[i] + 1;
        deepest = std::max(deepest, depth[i] + 1);
    }
    CHECK(items == boxes.size());
    CHECK(deepest > 16);
    CHECK(deepest <= Bvh::kMaxDepth);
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
