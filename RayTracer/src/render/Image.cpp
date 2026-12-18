#include "Image.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "../../third_party/stb/stb_image_write.h"

namespace rt {

std::vector<unsigned char> Image::toRgb8(double gamma) const {
    std::vector<unsigned char> out(pixels_.size() * 3);
    const double inv = gamma > 0 ? 1.0 / gamma : 1.0;
    for (size_t i = 0; i < pixels_.size(); ++i) {
        for (int c = 0; c < 3; ++c) {
            double v = pixels_[i][c];
            if (!(v > 0)) v = 0;  // also maps NaN to black
            v = std::min(v, 1.0);
            if (inv != 1.0) v = std::pow(v, inv);
            out[3 * i + c] = static_cast<unsigned char>(v * 255.0 + 0.5);
        }
    }
    return out;
}

bool Image::save(const std::string& path, double gamma, std::string& error) const {
    std::string ext;
    const size_t dot = path.find_last_of('.');
    if (dot != std::string::npos) ext = path.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    const std::vector<unsigned char> rgb = toRgb8(gamma);
    int ok = 0;
    if (ext == "png") {
        ok = stbi_write_png(path.c_str(), width_, height_, 3, rgb.data(), width_ * 3);
    } else if (ext == "bmp") {
        ok = stbi_write_bmp(path.c_str(), width_, height_, 3, rgb.data());
    } else if (ext == "tga") {
        ok = stbi_write_tga(path.c_str(), width_, height_, 3, rgb.data());
    } else if (ext == "jpg" || ext == "jpeg") {
        ok = stbi_write_jpg(path.c_str(), width_, height_, 3, rgb.data(), 95);
    } else if (ext == "ppm") {
        if (FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fprintf(f, "P6\n%d %d\n255\n", width_, height_);
            ok = std::fwrite(rgb.data(), 1, rgb.size(), f) == rgb.size();
            ok = (std::fclose(f) == 0) && ok;
        }
    } else {
        error = "unsupported image format '." + ext + "' (use png, ppm, bmp, tga or jpg)";
        return false;
    }
    if (!ok) error = "could not write '" + path + "'";
    return ok != 0;
}

}  // namespace rt
