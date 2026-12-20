#pragma once

#include "../geometry/Ray.h"

namespace rt {

// Pinhole camera of the thesis (POSITION, LOOKAT, UP, 90 degree vertical
// field of view by default) with an optional thin lens for depth of field.
class Camera {
public:
    Vec3 position{0, 0, 0};
    Vec3 lookAt{0, 0, 1};
    Vec3 up{0, 1, 0};
    double fovDegrees = 90;     // vertical field of view
    double aperture = 0;        // lens radius; 0 = everything sharp
    double focusDistance = 0;   // 0 = distance to LOOKAT

    // Must be called once the image size is known.
    void prepare(int width, int height);

    // (px, py) are continuous pixel coordinates, (0,0) = top-left corner.
    // (lensU, lensV) in [0,1)^2 pick a point on the lens.
    Ray generate(double px, double py, double lensU, double lensV) const;

    // The basis and lens set up by prepare(): the image plane spans
    // [-halfWidth, halfWidth] x [-halfHeight, halfHeight] along right() and
    // upward() at distance 1 in front of the camera, which looks along -back().
    const Vec3& right() const { return u_; }
    const Vec3& upward() const { return v_; }
    const Vec3& back() const { return n_; }
    double halfWidth() const { return halfW_; }
    double halfHeight() const { return halfH_; }
    double focus() const { return focus_; }

private:
    Vec3 u_, v_, n_;
    double halfW_ = 1, halfH_ = 1, focus_ = 1;
    int width_ = 1, height_ = 1;
};

struct Light {
    Vec3 position;
    Color color{1, 1, 1};
    double radius = 0;  // > 0 makes a spherical area light with soft shadows
};

}  // namespace rt
