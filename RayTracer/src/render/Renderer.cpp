#include "Renderer.h"

#include <chrono>
#include <thread>
#include <vector>

namespace rt {

namespace {

constexpr double kTmin = 1e-9;
const Material kDefaultMaterial = Material::wall();

uint64_t mix64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

// Offset that moves a secondary ray's origin off the surface it starts on.
double surfaceEpsilon(const Vec3& p) { return 1e-6 * (1.0 + maxAbsComponent(p)); }

void textureCoordinates(const SurfaceHit& hit, const Material& m, double& u, double& v, bool& wrap) {
    u = v = 0;
    const Vec3& p = hit.local;
    wrap = m.textureScale != 1;
    switch (m.mapping) {
        case TextureMapping::Planar:
            u = (p.z + 1) / 2;
            v = (p.y + 1) / 2;
            break;
        case TextureMapping::Box: {
            const Vec3 n{std::fabs(hit.localNormal.x), std::fabs(hit.localNormal.y), std::fabs(hit.localNormal.z)};
            if (n.x >= n.y && n.x >= n.z) { u = (p.z + 1) / 2; v = (p.y + 1) / 2; }
            else if (n.y >= n.z) { u = (p.x + 1) / 2; v = (p.z + 1) / 2; }
            else { u = (p.x + 1) / 2; v = (p.y + 1) / 2; }
            break;
        }
        case TextureMapping::Spherical: {
            const Vec3 d = normalize(p);
            u = 0.5 + std::atan2(d.x, d.z) / (2 * kPi);
            v = 0.5 + std::asin(std::clamp(d.y, -1.0, 1.0)) / kPi;
            wrap = true;
            break;
        }
        case TextureMapping::Cylindrical:
            u = 0.5 + std::atan2(p.y, p.x) / (2 * kPi);
            v = p.z;
            wrap = true;
            break;
    }
    u *= m.textureScale;
    v *= m.textureScale;
}

// Gradient of a small sum of travelling waves; used to perturb normals so that
// flat surfaces look like rippled water. Frequencies and directions are fixed
// so the pattern is identical in every render.
Vec3 rippleGradient(const Vec3& p, double scale) {
    struct Wave { double dx, dz, freq, amp, phase; };
    static const Wave waves[] = {
        {0.80, 0.60, 1.00, 1.00, 0.0}, {-0.45, 0.89, 1.73, 0.55, 1.7}, {0.97, -0.24, 2.91, 0.33, 4.1},
        {-0.70, -0.71, 4.37, 0.21, 2.3}, {0.20, 0.98, 6.13, 0.14, 5.5}, {-0.93, 0.37, 8.71, 0.09, 0.9},
    };
    Vec3 g;
    for (const Wave& w : waves) {
        const double k = w.freq * scale;
        const double phase = k * (w.dx * p.x + w.dz * p.z) + w.phase;
        const double c = w.amp * std::cos(phase) * k;
        g.x += c * w.dx;
        g.z += c * w.dz;
        // A little vertical variation so ripples also show on walls.
        g.y += 0.3 * w.amp * k * std::cos(k * p.y + w.phase);
    }
    return g;
}

}  // namespace

Renderer::Renderer(const Scene& scene, const RenderSettings& settings) : scene_(scene), settings_(settings) {
    settings_.samplesPerPixel = std::max(1, settings_.samplesPerPixel);
    settings_.lightSamples = std::max(1, settings_.lightSamples);
    settings_.tileSize = std::max(4, settings_.tileSize);
    camera_ = scene_.camera;
    camera_.prepare(settings_.width, settings_.height);
}

Image Renderer::render(const std::function<void(const Tile&, const Image&)>& onTile, const std::atomic<bool>* cancel) {
    const auto start = std::chrono::steady_clock::now();
    Image image(settings_.width, settings_.height);

    std::vector<Tile> tiles;
    const int ts = settings_.tileSize;
    for (int y = 0; y < settings_.height; y += ts)
        for (int x = 0; x < settings_.width; x += ts)
            tiles.push_back({x, y, std::min(x + ts, settings_.width), std::min(y + ts, settings_.height)});

    int threadCount = settings_.threads > 0 ? settings_.threads : static_cast<int>(std::thread::hardware_concurrency());
    threadCount = std::max(1, std::min(threadCount, static_cast<int>(tiles.size())));

    std::atomic<size_t> nextTile{0};
    std::atomic<uint64_t> totalRays{0};
    auto worker = [&] {
        Context ctx;
        while (!(cancel && cancel->load())) {
            const size_t index = nextTile.fetch_add(1);
            if (index >= tiles.size()) break;
            const Tile& t = tiles[index];
            for (int y = t.y0; y < t.y1; ++y)
                for (int x = t.x0; x < t.x1; ++x) image.at(x, y) = renderPixel(x, y, ctx);
            if (onTile) onTile(t, image);
        }
        totalRays += ctx.rays;
    };

    std::vector<std::thread> pool;
    for (int i = 1; i < threadCount; ++i) pool.emplace_back(worker);
    worker();  // the calling thread works too
    for (std::thread& th : pool) th.join();

    stats_.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    stats_.rays = totalRays.load();
    stats_.threads = threadCount;
    return image;
}

Color Renderer::renderPixel(int x, int y, Context& ctx) const {
    const int spp = settings_.samplesPerPixel;
    ctx.rng = Rng(mix64(settings_.seed * 0x9E3779B97F4A7C15ULL + static_cast<uint64_t>(y) * 65537u + x),
                  static_cast<uint64_t>(x) * 2654435761u + static_cast<uint64_t>(y));
    if (spp == 1) {
        // One ray through the pixel centre: noise-free, like the original.
        const double lensU = ctx.rng.uniform();  // drawn one per statement: the order in which
        const double lensV = ctx.rng.uniform();  // function arguments are evaluated varies by compiler
        const Ray ray = camera_.generate(x + 0.5, y + 0.5, lensU, lensV);
        return trace(ray, settings_.maxDepth, 1.0, ctx);
    }
    // Stratified (jittered grid) supersampling.
    const int grid = std::max(1, static_cast<int>(std::sqrt(static_cast<double>(spp))));
    Color sum;
    for (int s = 0; s < spp; ++s) {
        double jx, jy;
        if (s < grid * grid) {
            jx = (s % grid + ctx.rng.uniform()) / grid;
            jy = (s / grid + ctx.rng.uniform()) / grid;
        } else {
            jx = ctx.rng.uniform();
            jy = ctx.rng.uniform();
        }
        const double lensU = ctx.rng.uniform();
        const double lensV = ctx.rng.uniform();
        const Ray ray = camera_.generate(x + jx, y + jy, lensU, lensV);
        sum += trace(ray, settings_.maxDepth, 1.0, ctx);
    }
    return sum / spp;
}

Color Renderer::trace(const Ray& ray, int depth, double weight, Context& ctx) const {
    ++ctx.rays;
    SurfaceHit hit;
    if (!scene_.intersect(ray, kTmin, kInf, hit)) return scene_.backgroundColor(ray.dir);
    return shade(ray, hit, depth, weight, ctx);
}

Color Renderer::transmittance(const Vec3& origin, const Vec3& dir, double maxDist, Context& ctx) const {
    Color t{1, 1, 1};
    const Ray ray(origin, dir);
    double tmin = kTmin;
    for (int i = 0; i < 32; ++i) {
        ++ctx.rays;
        SurfaceHit hit;
        if (!scene_.intersect(ray, tmin, maxDist, hit)) return t;
        const Material* m = hit.material ? hit.material : &kDefaultMaterial;
        if (m->transparency <= 0) return Color{0, 0, 0};
        // Transparent objects let some light through (no caustics).
        t *= m->tint * m->transparency;
        if (maxComponent(t) < 1e-3) return Color{0, 0, 0};
        tmin = hit.t + surfaceEpsilon(ray.at(hit.t));
    }
    return t;
}

Color Renderer::shade(const Ray& ray, const SurfaceHit& hit, int depth, double weight, Context& ctx) const {
    const Material& m = hit.material ? *hit.material : kDefaultMaterial;
    const Vec3 p = ray.at(hit.t);
    const bool entering = dot(ray.dir, hit.normal) < 0;
    const Vec3 ng = entering ? hit.normal : -hit.normal;  // geometric normal facing the viewer
    const Vec3 view = -ray.dir;
    Vec3 n = ng;
    if (m.bump > 0) {
        const Vec3 g = rippleGradient(p, m.bumpScale);
        const Vec3 perturbed = normalize(ng - (g - ng * dot(g, ng)) * m.bump);
        if (dot(perturbed, view) > 0.02) n = perturbed;
    }
    const double eps = surfaceEpsilon(p);

    Color diffuse = m.diffuse;
    Color emissive = m.emissive;
    if (m.texture) {
        double u, v;
        bool wrap;
        textureCoordinates(hit, m, u, v, wrap);
        const Color tex = m.texture->sample(u, v, wrap);
        if (m.textureIsEmissive) emissive = tex;
        else diffuse = tex;
    }

    Color color = emissive + scene_.ambient * m.ambient;
    for (const Light& light : scene_.lights) {
        const int samples = light.radius > 0 ? settings_.lightSamples : 1;
        Color sum;
        for (int s = 0; s < samples; ++s) {
            Vec3 lp = light.position;
            if (light.radius > 0) {
                const double su = ctx.rng.uniform();
                const double sv = ctx.rng.uniform();
                lp += sampleSphere(su, sv) * light.radius;
            }
            const Vec3 toLight = lp - p;
            const double dist = length(toLight);
            if (dist <= 0) continue;
            const Vec3 s_ = toLight / dist;
            const double ndl = dot(n, s_);
            if (ndl <= 0 || dot(ng, s_) <= 0) continue;
            Color visibility{1, 1, 1};
            if (settings_.shadows) {
                visibility = transmittance(p + ng * eps, s_, dist, ctx);
                if (maxComponent(visibility) <= 0) continue;
            }
            Color c = diffuse * ndl;  // Lambert
            const double ndh = dot(n, normalize(s_ + view));
            if (ndh > 0) c += m.specular * std::pow(ndh, m.specularExponent);  // Blinn-Phong highlight
            sum += c * light.color * visibility;
        }
        color += sum / samples;
    }

    if (m.checker) {
        const Vec3 q = p * m.checkerScale;
        const long cell = static_cast<long>(std::floor(q.x + 1e-6)) + static_cast<long>(std::floor(q.y + 1e-6)) +
                          static_cast<long>(std::floor(q.z + 1e-6));
        if (cell & 1) color *= m.checkerFactor;
    }

    if (depth > 0) {
        double kr = m.reflectivity;
        double kt = m.transparency;
        Vec3 refracted;
        if (kt > 0) {
            const double n1 = entering ? scene_.ior : m.ior;
            const double n2 = entering ? m.ior : scene_.ior;
            const double eta = n1 / n2;
            const double cosi = std::clamp(-dot(n, ray.dir), 0.0, 1.0);
            const double k = 1 - eta * eta * (1 - cosi * cosi);
            if (k < 0) {
                kr += kt;  // total internal reflection: everything is reflected
                kt = 0;
            } else {
                const double cost = std::sqrt(k);
                refracted = normalize(ray.dir * eta + n * (eta * cosi - cost));  // Snell's law
                if (m.fresnel) {
                    const double r0 = ((n1 - n2) / (n1 + n2)) * ((n1 - n2) / (n1 + n2));
                    const double c = n1 <= n2 ? cosi : cost;
                    const double f = r0 + (1 - r0) * std::pow(1 - c, 5);  // Schlick
                    kr += kt * f;
                    kt *= 1 - f;
                }
            }
        }
        // How much each branch can still change the pixel.
        const double wr = weight * kr * maxComponent(m.reflectTint);
        const double wt = weight * kt * maxComponent(m.tint);
        if (kr > 1e-3 && wr >= settings_.minWeight) {
            Vec3 dir = reflect(ray.dir, n);
            if (dot(dir, ng) <= 0) dir = reflect(ray.dir, ng);
            color += kr * m.reflectTint * trace(Ray(p + ng * eps, dir), depth - 1, wr, ctx);
        }
        if (kt > 1e-3 && wt >= settings_.minWeight) {
            Vec3 dir = refracted;
            if (dot(dir, ng) >= 0) dir = ray.dir;  // ripple pushed it out of the surface
            color += kt * m.tint * trace(Ray(p - ng * eps, dir), depth - 1, wt, ctx);
        }
    }
    return settings_.clampEachBounce ? vmin(color, Color{1, 1, 1}) : color;
}

}  // namespace rt
