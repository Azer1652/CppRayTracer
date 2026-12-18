// Affine transforms. An object is placed in the world as
//   world = R * (S * local) + T
// i.e. scale along the object's own axes, then rotate, then translate.
// (The 2017 version rotated *before* scaling, which turned rotated boxes
// into skewed parallelepipeds.) Normals are transformed with the
// inverse-transpose so they stay perpendicular under non-uniform scaling.
#pragma once

#include "Vec3.h"

namespace rt {

struct Mat3 {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

    static Mat3 identity() { return Mat3{}; }
    static Mat3 scale(const Vec3& s);
    // Rotation in degrees about the x, y and z axes, applied in that order
    // (same convention as the original ROTATION(a, b, c) block).
    static Mat3 rotationXYZ(const Vec3& degrees);

    Vec3 operator*(const Vec3& v) const {
        return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
                m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
                m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
    }
    Mat3 operator*(const Mat3& o) const;
    Mat3 transposed() const;
    double determinant() const;
    Mat3 inverse() const;  // caller must ensure the matrix is invertible
};

class Transform {
public:
    Transform() = default;
    Transform(const Mat3& linear, const Vec3& translation);

    // Scale (DIMENSIONS), rotation in degrees (ROTATION), translation (POSITION).
    static Transform fromSRT(const Vec3& scale, const Vec3& rotationDeg, const Vec3& translation);

    // this * other: apply `other` first, then this.
    Transform operator*(const Transform& other) const;

    Vec3 pointToWorld(const Vec3& p) const { return linear_ * p + translation_; }
    Vec3 vectorToWorld(const Vec3& v) const { return linear_ * v; }
    Vec3 normalToWorld(const Vec3& n) const { return normalize(normalMatrix_ * n); }
    Vec3 pointToLocal(const Vec3& p) const { return inverse_ * (p - translation_); }
    Vec3 vectorToLocal(const Vec3& v) const { return inverse_ * v; }

    bool isInvertible() const { return invertible_; }
    const Mat3& linear() const { return linear_; }
    const Vec3& translation() const { return translation_; }

private:
    void update();

    Mat3 linear_;
    Mat3 inverse_;
    Mat3 normalMatrix_;  // (linear^-1)^T
    Vec3 translation_;
    bool invertible_ = true;
};

}  // namespace rt
