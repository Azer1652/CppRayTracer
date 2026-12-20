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

}  // extern "C"
