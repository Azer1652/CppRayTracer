// The C interface of the WebAssembly build (see web/). JavaScript writes the
// scene and the files it uses into Emscripten's in-memory file system, loads
// the scene, and then asks for the image one tile at a time. Every pixel has
// its own random sequence, so tiles can be rendered in any order, by any
// number of Web Workers, and the image is the same as the desktop program's.
#include <emscripten/emscripten.h>

#include <cstdint>
#include <exception>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "../render/GpuScene.h"
#include "../render/Image.h"
#include "../render/Renderer.h"
#include "../scene/Scene.h"
#include "../sdl/Parser.h"

namespace {

std::unique_ptr<rt::Scene> g_scene;
std::unique_ptr<rt::Renderer> g_renderer;
std::string g_message;
std::vector<unsigned char> g_tile;
double g_rays = 0;
std::unique_ptr<rt::GpuScene> g_gpu;

std::string jsonEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if (static_cast<unsigned char>(c) < 0x20) out += ' ';
        else out += c;
    }
    return out;
}

}  // namespace

extern "C" {

// Parses a scene file and builds its BVH. Returns 1 on success, 0 on a parse
// error. rt_message() then holds a JSON object: {"error": "..."} or
// {"objects": n, "primitives": n, "lights": n, "warnings": [...]}.
EMSCRIPTEN_KEEPALIVE int rt_load(const char* path) {
    g_renderer.reset();
    g_gpu.reset();
    g_scene = std::make_unique<rt::Scene>();
    try {
        const rt::ParseOutput out = rt::parseSceneFile(path, *g_scene);
        std::ostringstream json;
        json << "{\"objects\":" << g_scene->objectCount() << ",\"primitives\":" << g_scene->primitiveCount()
             << ",\"lights\":" << g_scene->lights.size() << ",\"warnings\":[";
        for (size_t i = 0; i < out.warnings.size(); ++i) json << (i ? "," : "") << '"' << jsonEscape(out.warnings[i]) << '"';
        json << "]}";
        g_message = json.str();
        return 1;
    } catch (const std::exception& e) {
        g_scene.reset();
        g_message = std::string("{\"error\":\"") + jsonEscape(e.what()) + "\"}";
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE const char* rt_message() { return g_message.c_str(); }

// Prepares a render of the loaded scene. Returns 0 if no scene is loaded.
EMSCRIPTEN_KEEPALIVE int rt_configure(int width, int height, int samples, int depth, int lightSamples, int shadows,
                                      int clamp, double minWeight, double seed) {
    if (!g_scene) return 0;
    rt::RenderSettings s;
    s.width = width;
    s.height = height;
    s.samplesPerPixel = samples;
    s.maxDepth = depth;
    s.lightSamples = lightSamples;
    s.shadows = shadows != 0;
    s.clampEachBounce = clamp != 0;
    s.minWeight = minWeight;
    s.seed = static_cast<uint64_t>(seed);
    s.threads = 1;
    g_renderer = std::make_unique<rt::Renderer>(*g_scene, s);
    g_rays = 0;
    return 1;
}

// Renders the pixels [x0, x1) x [y0, y1) and returns them as RGBA bytes, row
// by row, converted exactly like the desktop program's output files.
EMSCRIPTEN_KEEPALIVE unsigned char* rt_render_tile(int x0, int y0, int x1, int y1, double gamma) {
    if (!g_renderer || x1 <= x0 || y1 <= y0) return nullptr;
    rt::Image tile(x1 - x0, y1 - y0);
    rt::Renderer::Context ctx;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) tile.at(x - x0, y - y0) = g_renderer->renderPixel(x, y, ctx);
    g_rays += static_cast<double>(ctx.rays);
    const std::vector<unsigned char> rgb = tile.toRgb8(gamma);
    const size_t n = static_cast<size_t>(tile.width()) * tile.height();
    g_tile.resize(n * 4);
    for (size_t i = 0; i < n; ++i) {
        g_tile[4 * i] = rgb[3 * i];
        g_tile[4 * i + 1] = rgb[3 * i + 1];
        g_tile[4 * i + 2] = rgb[3 * i + 2];
        g_tile[4 * i + 3] = 255;
    }
    return g_tile.data();
}

// Rays traced by this instance since the last rt_configure.
EMSCRIPTEN_KEEPALIVE double rt_rays() { return g_rays; }

// Flattens the loaded scene for the WebGPU renderer (see GpuScene.h).
// Returns 1 on success; rt_message() then holds the camera, the scene
// settings and the buffer layout as JSON, and rt_gpu_data(i) /
// rt_gpu_size(i) give the six buffers: nodes, objects, triangles, normals,
// materials, misc. Returns 0 with {"error": "..."} when the GPU cannot
// render the scene.
EMSCRIPTEN_KEEPALIVE int rt_gpu_export() {
    if (!g_scene) {
        g_message = "{\"error\":\"no scene is loaded\"}";
        return 0;
    }
    g_gpu = std::make_unique<rt::GpuScene>();
    std::string error;
    if (!rt::GpuScene::build(*g_scene, *g_gpu, error)) {
        g_gpu.reset();
        g_message = std::string("{\"error\":\"") + jsonEscape(error) + "\"}";
        return 0;
    }
    rt::Camera camera = g_scene->camera;
    camera.prepare(1, 1);
    const rt::GpuScene& g = *g_gpu;
    std::ostringstream json;
    json.precision(9);
    auto vec = [&](const rt::Vec3& v) { json << '[' << v.x << ',' << v.y << ',' << v.z << ']'; };
    json << "{\"camera\":{\"position\":";
    vec(camera.position);
    json << ",\"right\":";
    vec(camera.right());
    json << ",\"up\":";
    vec(camera.upward());
    json << ",\"back\":";
    vec(camera.back());
    json << ",\"halfHeight\":" << camera.halfHeight() << ",\"focus\":" << camera.focus()
         << ",\"aperture\":" << camera.aperture << "},\"ambient\":";
    vec(g_scene->ambient);
    json << ",\"background\":";
    vec(g_scene->background);
    json << ",\"horizon\":";
    vec(g_scene->horizon);
    json << ",\"hasHorizon\":" << (g_scene->hasHorizon ? "true" : "false") << ",\"ior\":" << g_scene->ior
         << ",\"boundedCount\":" << g.boundedCount << ",\"unboundedCount\":" << g.unboundedCount
         << ",\"lightCount\":" << g.lightCount << ",\"lightsOffset\":" << g.lightsOffset
         << ",\"texturesOffset\":" << g.texturesOffset << ",\"csgOffset\":" << g.csgOffset
         << ",\"csgStack\":" << g.csgStack << ",\"csgPrograms\":" << g.csgPrograms << ",\"bvhDepth\":" << g.bvhDepth
         << ",\"nodes\":" << g.nodes.size() << ",\"objects\":" << g.objects.size() << ",\"triangles\":" << g.triangleCount
         << ",\"meshes\":" << g.meshCount << ",\"textures\":" << g.textureCount << '}';
    g_message = json.str();
    return 1;
}

EMSCRIPTEN_KEEPALIVE const void* rt_gpu_data(int which) {
    if (!g_gpu) return nullptr;
    switch (which) {
        case 0: return g_gpu->nodes.data();
        case 1: return g_gpu->objects.data();
        case 2: return g_gpu->triangles.data();
        case 3: return g_gpu->normals.data();
        case 4: return g_gpu->materials.data();
        case 5: return g_gpu->misc.data();
    }
    return nullptr;
}

EMSCRIPTEN_KEEPALIVE double rt_gpu_size(int which) {
    if (!g_gpu) return 0;
    switch (which) {
        case 0: return static_cast<double>(g_gpu->nodes.size() * sizeof(rt::GpuScene::Node));
        case 1: return static_cast<double>(g_gpu->objects.size() * sizeof(rt::GpuScene::Object));
        case 2: return static_cast<double>(g_gpu->triangles.size() * sizeof(uint32_t));
        case 3: return static_cast<double>(g_gpu->normals.size() * sizeof(float));
        case 4: return static_cast<double>(g_gpu->materials.size() * sizeof(uint32_t));
        case 5: return static_cast<double>(g_gpu->misc.size() * sizeof(uint32_t));
    }
    return 0;
}

// Releases the exported buffers once JavaScript has copied them.
EMSCRIPTEN_KEEPALIVE void rt_gpu_free() { g_gpu.reset(); }

}  // extern "C"
