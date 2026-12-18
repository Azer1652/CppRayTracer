// Common interface for everything that can be placed in a scene.
//
// Solids (primitives and CSG combinations) describe themselves as a list of
// *spans*: the parts of the infinite line  origin + t * dir  that lie inside
// the solid. Combining two span lists is all constructive solid geometry
// needs (union, difference, intersection), and it handles rays that start
// inside an object without any special cases. This replaces the hit-pattern
// matching of the 2017 BoolObj.
#pragma once

#include <memory>
#include <vector>

#include "AABB.h"
#include "Ray.h"

namespace rt {

struct Material;

struct SurfaceHit {
    double t = kInf;
    Vec3 normal;       // world space, unit length, pointing out of the solid
    Vec3 local;        // hit point in the leaf primitive's own coordinates (texture mapping)
    Vec3 localNormal;  // outward normal in the leaf primitive's own coordinates
    const Material* material = nullptr;
};

struct Span {
    SurfaceHit in;   // where the line enters the solid (t may be -inf)
    SurfaceHit out;  // where it leaves (t may be +inf)
};

class Shape {
public:
    virtual ~Shape() = default;

    // World-space bounds; may be infinite (e.g. PLANE).
    virtual AABB bounds() const = 0;

    // True for closed solids that can take part in CSG.
    virtual bool isSolid() const { return true; }

    // Appends the inside-intervals of the whole line, sorted and disjoint.
    virtual void spans(const Ray& ray, std::vector<Span>& out) const = 0;

    // Closest surface crossing with tmin < t < tmax.
    virtual bool intersect(const Ray& ray, double tmin, double tmax, SurfaceHit& hit) const;

    // Number of leaf primitives / triangles, for statistics.
    virtual size_t primitiveCount() const { return 1; }
};

}  // namespace rt
