#pragma once

#include <string>
#include <vector>

#include "../math/Vec3.h"

namespace rt {

class Image {
public:
    Image() = default;
    Image(int width, int height) : width_(width), height_(height), pixels_(static_cast<size_t>(width) * height) {}

    int width() const { return width_; }
    int height() const { return height_; }
    Color& at(int x, int y) { return pixels_[static_cast<size_t>(y) * width_ + x]; }
    const Color& at(int x, int y) const { return pixels_[static_cast<size_t>(y) * width_ + x]; }

    // 8-bit RGB, row 0 at the top, with optional display gamma.
    std::vector<unsigned char> toRgb8(double gamma = 1.0) const;

    // Writes PNG, PPM, BMP, TGA or JPG depending on the file extension.
    bool save(const std::string& path, double gamma, std::string& error) const;

private:
    int width_ = 0, height_ = 0;
    std::vector<Color> pixels_;
};

}  // namespace rt
