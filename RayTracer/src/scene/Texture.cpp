#include "Texture.h"

#include <cmath>

#include "../../third_party/stb/stb_image.h"

namespace rt {

std::shared_ptr<Texture> Texture::load(const std::string& path, std::string& error) {
    int w = 0, h = 0, channels = 0;
    unsigned char* data = stbi_load(path.c_str(), &w, &h, &channels, 3);
    if (!data) {
        error = "cannot load texture '" + path + "': " + (stbi_failure_reason() ? stbi_failure_reason() : "unknown");
        return nullptr;
    }
    std::vector<Color> texels(static_cast<size_t>(w) * h);
    for (size_t i = 0; i < texels.size(); ++i)
        texels[i] = Color{data[3 * i] / 255.0, data[3 * i + 1] / 255.0, data[3 * i + 2] / 255.0};
    stbi_image_free(data);
    return std::make_shared<Texture>(w, h, std::move(texels));
}

Texture::Texture(int width, int height, std::vector<Color> texels)
    : width_(width), height_(height), texels_(std::move(texels)) {}

Color Texture::sample(double u, double v, bool wrapU) const {
    if (width_ <= 0 || height_ <= 0) return Color{1, 0, 1};
    if (wrapU) u -= std::floor(u);
    // Texel centres sit at (i + 0.5) / size.
    const double fx = u * width_ - 0.5;
    const double fy = (1.0 - v) * height_ - 0.5;  // image rows run top to bottom
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const double ax = fx - x0, ay = fy - y0;
    auto cx = [&](int x) {
        if (wrapU) return ((x % width_) + width_) % width_;
        return std::min(std::max(x, 0), width_ - 1);
    };
    auto cy = [&](int y) { return std::min(std::max(y, 0), height_ - 1); };
    const Color c00 = texel(cx(x0), cy(y0)), c10 = texel(cx(x0 + 1), cy(y0));
    const Color c01 = texel(cx(x0), cy(y0 + 1)), c11 = texel(cx(x0 + 1), cy(y0 + 1));
    return lerp(lerp(c00, c10, ax), lerp(c01, c11, ax), ay);
}

}  // namespace rt
