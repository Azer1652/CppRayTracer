#pragma once

#include "../math/Vec3.h"

namespace rt {

struct Ray {
    Vec3 origin;
    Vec3 dir;     // world rays are unit length; local (object space) rays are not
    Vec3 invDir;  // finite reciprocal of dir, used by bounding-box tests

    Ray() = default;
    Ray(const Vec3& o, const Vec3& d) : origin(o), dir(d) {
        auto inv = [](double c) { return std::fabs(c) > 1e-300 ? 1.0 / c : (c < 0 ? -1e300 : 1e300); };
        invDir = {inv(d.x), inv(d.y), inv(d.z)};
    }
    Vec3 at(double t) const { return origin + dir * t; }
};

}  // namespace rt
