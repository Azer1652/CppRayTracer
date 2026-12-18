// Command-line front end: parse a scene, render it, write an image.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>

#include "../render/Renderer.h"
#include "../scene/Scene.h"
#include "../sdl/Parser.h"
#include "Preview.h"

namespace {

void usage(std::FILE* out) {
    std::fprintf(out,
                 "C++ Ray Tracer by Janssens Arthur\n"
                 "\n"
                 "Usage: raytracer <scene.sdl> [options]\n"
                 "  -o, --output FILE      image to write (.png .ppm .bmp .tga .jpg); default <scene>.png\n"
                 "  -s, --size WxH         image size in pixels (default 800x800)\n"
                 "  -n, --samples N        samples per pixel: anti-aliasing, soft shadows, depth of field (default 1)\n"
                 "  -d, --depth N          maximum reflection/refraction depth (default 4)\n"
                 "  -t, --threads N        worker threads (default: all cores)\n"
                 "      --light-samples N  shadow rays per area light per sample (default 1)\n"
                 "      --no-shadows       disable shadow rays\n"
                 "      --gamma G          display gamma for the output file (default 1.0, as in 2017)\n"
                 "      --no-clamp         do not clamp every bounce to [0,1]\n"
                 "      --min-weight W     skip reflections/refractions that change the pixel by less than W\n"
                 "                         (default 0.002; 0 traces every bounce up to --depth)\n"
                 "      --seed N           random seed (default 1)\n"
                 "      --preview          show a window while rendering%s\n"
                 "  -q, --quiet            no progress output\n"
                 "  -h, --help             this text\n",
                 rt::previewAvailable() ? "" : " (not built into this binary)");
}

bool parseInt(const char* s, int& out) {
    char* end = nullptr;
    const long v = std::strtol(s, &end, 10);
    if (!end || *end != '\0' || v < 0 || v > 1000000) return false;
    out = static_cast<int>(v);
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    std::string scenePath, outputPath;
    rt::RenderSettings settings;
    double gamma = 1.0;
    bool quiet = false, preview = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&](const char* what) -> const char* {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "error: %s needs a value\n", what);
                std::exit(2);
            }
            return argv[++i];
        };
        auto intValue = [&](const char* what, int& out) {
            const char* v = value(what);
            if (!parseInt(v, out)) {
                std::fprintf(stderr, "error: %s expects a non-negative integer, got '%s'\n", what, v);
                std::exit(2);
            }
        };
        if (a == "-h" || a == "--help") { usage(stdout); return 0; }
        else if (a == "-o" || a == "--output") outputPath = value("--output");
        else if (a == "-s" || a == "--size") {
            const std::string v = value("--size");
            const size_t x = v.find_first_of("xX");
            if (x == std::string::npos || !parseInt(v.substr(0, x).c_str(), settings.width) ||
                !parseInt(v.substr(x + 1).c_str(), settings.height) || settings.width == 0 || settings.height == 0) {
                std::fprintf(stderr, "error: --size expects WxH, e.g. 1920x1080\n");
                return 2;
            }
        }
        else if (a == "-n" || a == "--samples") intValue("--samples", settings.samplesPerPixel);
        else if (a == "-d" || a == "--depth") intValue("--depth", settings.maxDepth);
        else if (a == "-t" || a == "--threads") intValue("--threads", settings.threads);
        else if (a == "--light-samples") intValue("--light-samples", settings.lightSamples);
        else if (a == "--no-shadows") settings.shadows = false;
        else if (a == "--no-clamp") settings.clampEachBounce = false;
        else if (a == "--gamma") gamma = std::atof(value("--gamma"));
        else if (a == "--min-weight") settings.minWeight = std::atof(value("--min-weight"));
        else if (a == "--seed") { int s = 0; intValue("--seed", s); settings.seed = static_cast<uint64_t>(s); }
        else if (a == "--preview") preview = true;
        else if (a == "-q" || a == "--quiet") quiet = true;
        else if (!a.empty() && a[0] == '-') {
            std::fprintf(stderr, "error: unknown option '%s' (see --help)\n", a.c_str());
            return 2;
        } else if (scenePath.empty()) scenePath = a;
        else {
            std::fprintf(stderr, "error: more than one scene file given\n");
            return 2;
        }
    }
    if (scenePath.empty()) {
        usage(stderr);
        return 2;
    }
    if (outputPath.empty()) outputPath = std::filesystem::path(scenePath).stem().string() + ".png";

    rt::Scene scene;
    try {
        const rt::ParseOutput parsed = rt::parseSceneFile(scenePath, scene);
        for (const std::string& w : parsed.warnings) std::fprintf(stderr, "%s\n", w.c_str());
    } catch (const rt::ParseError& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    if (!quiet) {
        std::fprintf(stderr, "%s: %zu objects (%zu primitives), %zu lights, %dx%d, %d spp, depth %d\n",
                     scenePath.c_str(), scene.objectCount(), scene.primitiveCount(), scene.lights.size(),
                     settings.width, settings.height, settings.samplesPerPixel, settings.maxDepth);
    }

    rt::Renderer renderer(scene, settings);
    rt::Image image;
    if (preview) {
        if (!rt::previewAvailable()) {
            std::fprintf(stderr, "error: this binary was built without the preview window (needs GLUT)\n");
            return 2;
        }
        image = rt::renderWithPreview(renderer, settings.width, settings.height);
    } else {
        const int tilesX = (settings.width + 15) / 16, tilesY = (settings.height + 15) / 16;
        const int totalTiles = tilesX * tilesY;
        std::atomic<int> done{0};
        std::mutex printMutex;
        int lastPercent = -1;
        image = renderer.render([&](const rt::Tile&, const rt::Image&) {
            const int n = ++done;
            if (quiet) return;
            const int percent = static_cast<int>(100.0 * n / totalTiles);
            std::lock_guard<std::mutex> lock(printMutex);
            if (percent != lastPercent) {
                lastPercent = percent;
                std::fprintf(stderr, "\rrendering %3d%%", percent);
                std::fflush(stderr);
            }
        });
    }
    const rt::RenderStats& st = renderer.stats();
    if (!quiet) {
        std::fprintf(stderr, "\rrendered in %.2f s on %d threads, %.1f M rays (%.2f M rays/s)\n", st.seconds, st.threads,
                     st.rays / 1e6, st.seconds > 0 ? st.rays / 1e6 / st.seconds : 0.0);
    }

    std::string error;
    if (!image.save(outputPath, gamma, error)) {
        std::fprintf(stderr, "error: %s\n", error.c_str());
        return 1;
    }
    if (!quiet) std::fprintf(stderr, "wrote %s\n", outputPath.c_str());
    return 0;
}
