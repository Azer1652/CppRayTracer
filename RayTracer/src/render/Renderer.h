// Whitted-style recursive ray tracer (the thesis' Tracer/RayManager/Ray
// trio), now with a tile-based thread pool, supersampling, soft shadows,
// Fresnel glass and depth of field.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>

#include "../math/Random.h"
#include "../scene/Scene.h"
#include "Image.h"

namespace rt {

struct RenderSettings {
    int width = 800;
    int height = 800;
    int samplesPerPixel = 1;  // anti-aliasing; also drives soft shadows and depth of field
    int maxDepth = 4;         // reflection / refraction bounces (the thesis' recursion depth)
    // Adaptive depth (Hall & Greenberg, 1983): a reflected or refracted ray is
    // not traced when it can change the pixel by less than this. 0 = always trace.
    double minWeight = 0.002;
    bool shadows = true;
    int lightSamples = 1;     // shadow rays per area light per sample
    int threads = 0;          // 0 = one per hardware thread
    int tileSize = 16;
    uint64_t seed = 1;
    bool clampEachBounce = true;  // 2017 behaviour: every ray's colour is clamped to [0, 1]
};

struct RenderStats {
    double seconds = 0;
    uint64_t rays = 0;
    int threads = 0;
};

struct Tile {
    int x0, y0, x1, y1;  // half-open pixel rectangle
};

class Renderer {
public:
    Renderer(const Scene& scene, const RenderSettings& settings);

    // Renders the whole image. `onTile` is called from worker threads after a
    // tile is finished (it may read that tile's pixels). Setting `cancel` to
    // true stops the render early.
    Image render(const std::function<void(const Tile&, const Image&)>& onTile = {},
                 const std::atomic<bool>* cancel = nullptr);

    const RenderStats& stats() const { return stats_; }

    // Colour seen along a ray; public for tests.
    struct Context {
        Rng rng;
        uint64_t rays = 0;
    };
    Color trace(const Ray& ray, int depth, double weight, Context& ctx) const;
    Color renderPixel(int x, int y, Context& ctx) const;

private:
    Color shade(const Ray& ray, const SurfaceHit& hit, int depth, double weight, Context& ctx) const;
    Color transmittance(const Vec3& origin, const Vec3& dir, double maxDist, Context& ctx) const;

    const Scene& scene_;
    RenderSettings settings_;
    Camera camera_;
    RenderStats stats_;
};

}  // namespace rt
