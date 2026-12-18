#include "Transform.h"

namespace rt {

Mat3 Mat3::scale(const Vec3& s) {
    Mat3 r;
    r.m[0][0] = s.x;
    r.m[1][1] = s.y;
    r.m[2][2] = s.z;
    return r;
}

Mat3 Mat3::rotationXYZ(const Vec3& degrees) {
    const double ax = degrees.x * kPi / 180.0;
    const double ay = degrees.y * kPi / 180.0;
    const double az = degrees.z * kPi / 180.0;
    Mat3 rx, ry, rz;
    rx.m[1][1] = std::cos(ax); rx.m[1][2] = -std::sin(ax);
    rx.m[2][1] = std::sin(ax); rx.m[2][2] = std::cos(ax);
    ry.m[0][0] = std::cos(ay); ry.m[0][2] = std::sin(ay);
    ry.m[2][0] = -std::sin(ay); ry.m[2][2] = std::cos(ay);
    rz.m[0][0] = std::cos(az); rz.m[0][1] = -std::sin(az);
    rz.m[1][0] = std::sin(az); rz.m[1][1] = std::cos(az);
    return rz * ry * rx;  // x first, then y, then z
}

Mat3 Mat3::operator*(const Mat3& o) const {
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r.m[i][j] = m[i][0] * o.m[0][j] + m[i][1] * o.m[1][j] + m[i][2] * o.m[2][j];
    return r;
}

Mat3 Mat3::transposed() const {
    Mat3 r;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r.m[i][j] = m[j][i];
    return r;
}

double Mat3::determinant() const {
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
           m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
           m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

Mat3 Mat3::inverse() const {
    const double inv = 1.0 / determinant();
    Mat3 r;
    r.m[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) * inv;
    r.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * inv;
    r.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * inv;
    r.m[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) * inv;
    r.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * inv;
    r.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * inv;
    r.m[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) * inv;
    r.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * inv;
    r.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * inv;
    return r;
}

Transform::Transform(const Mat3& linear, const Vec3& translation) : linear_(linear), translation_(translation) {
    update();
}

Transform Transform::fromSRT(const Vec3& scale, const Vec3& rotationDeg, const Vec3& translation) {
    return Transform(Mat3::rotationXYZ(rotationDeg) * Mat3::scale(scale), translation);
}

Transform Transform::operator*(const Transform& other) const {
    return Transform(linear_ * other.linear_, linear_ * other.translation_ + translation_);
}

void Transform::update() {
    const double det = linear_.determinant();
    invertible_ = std::fabs(det) > 1e-300 && std::isfinite(det);
    if (invertible_) {
        inverse_ = linear_.inverse();
        normalMatrix_ = inverse_.transposed();
    } else {
        inverse_ = Mat3::identity();
        normalMatrix_ = Mat3::identity();
    }
}

}  // namespace rt
