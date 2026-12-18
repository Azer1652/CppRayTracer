#include "Camera.h"

#include "../math/Random.h"

namespace rt {

void Camera::prepare(int width, int height) {
    width_ = width;
    height_ = height;
    n_ = normalize(position - lookAt);
    u_ = normalize(cross(up, n_));
    if (length(u_) == 0) {  // UP parallel to the viewing direction: pick any perpendicular
        Vec3 t, b;
        orthonormalBasis(n_, t, b);
        u_ = t;
    }
    v_ = cross(n_, u_);
    halfH_ = std::tan(fovDegrees * kPi / 360.0);
    halfW_ = halfH_ * static_cast<double>(width) / static_cast<double>(height);
    focus_ = focusDistance > 0 ? focusDistance : length(lookAt - position);
    if (!(focus_ > 0)) focus_ = 1;
}

Ray Camera::generate(double px, double py, double lensU, double lensV) const {
    const double x = -halfW_ + px * (2 * halfW_ / width_);
    const double y = halfH_ - py * (2 * halfH_ / height_);
    const Vec3 dir = normalize(-n_ + u_ * x + v_ * y);
    if (aperture <= 0) return Ray(position, dir);
    // Thin lens: all rays through the same pixel meet on the focal plane.
    const Vec3 focal = position + dir * (focus_ / dot(dir, -n_));
    double dx, dy;
    sampleDisk(lensU, lensV, dx, dy);
    const Vec3 origin = position + (u_ * dx + v_ * dy) * aperture;
    return Ray(origin, normalize(focal - origin));
}

}  // namespace rt
