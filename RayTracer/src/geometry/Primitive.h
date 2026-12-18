// The analytic primitives of the original thesis, all defined in a canonical
// object space and placed with a Transform:
//   SPHERE    unit sphere at the origin
//   BAR       box from -1 to 1 on every axis
//   CYLINDER  radius 1 around the z axis, 0 <= z <= 1, with both caps
//   CONE      apex at the origin, radius 1 at z = 1, closed by a base cap
//   PLANE     the half-space y <= 0 (an infinite floor that also works in CSG)
#pragma once

#include "Shape.h"

namespace rt {

class Primitive final : public Shape {
public:
    enum class Kind { Sphere, Box, Cylinder, Cone, Plane };

    Primitive(Kind kind, const Transform& transform, std::shared_ptr<const Material> material);

    AABB bounds() const override { return bounds_; }
    void spans(const Ray& ray, std::vector<Span>& out) const override;
    bool intersect(const Ray& ray, double tmin, double tmax, SurfaceHit& hit) const override;

    Kind kind() const { return kind_; }
    const Transform& transform() const { return xf_; }
    const Material* material() const { return material_.get(); }
    void setMaterial(std::shared_ptr<const Material> m) { material_ = std::move(m); }

    // Local-space inside-interval of a local-space line; exposed for tests.
    bool localSpan(const Vec3& o, const Vec3& d, double& t0, Vec3& n0, double& t1, Vec3& n1) const;

private:
    SurfaceHit makeHit(const Vec3& lo, const Vec3& ld, double t, const Vec3& localNormal) const;

    Kind kind_;
    Transform xf_;
    std::shared_ptr<const Material> material_;
    AABB bounds_;
};

}  // namespace rt
