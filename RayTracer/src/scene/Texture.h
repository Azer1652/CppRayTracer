#pragma once

#include <memory>
#include <string>
#include <vector>

#include "../math/Vec3.h"

namespace rt {

// An RGB image used as a surface texture. Loads BMP, PNG, JPG, TGA (stb_image).
class Texture {
public:
    static std::shared_ptr<Texture> load(const std::string& path, std::string& error);
    Texture(int width, int height, std::vector<Color> texels);

    // Bilinear lookup. u runs left to right, v bottom to top (as in the
    // original BMP loader). u wraps when `wrapU` is set, v is clamped.
    Color sample(double u, double v, bool wrapU) const;

    int width() const { return width_; }
    int height() const { return height_; }
    const std::vector<Color>& texels() const { return texels_; }  // row by row, top row first

private:
    Color texel(int x, int y) const { return texels_[static_cast<size_t>(y) * width_ + x]; }

    int width_ = 0, height_ = 0;
    std::vector<Color> texels_;  // row 0 is the top of the image
};

}  // namespace rt
