// Unit and integration tests. No framework needed: run the binary, it prints
// every failed check and returns non-zero if anything failed.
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
