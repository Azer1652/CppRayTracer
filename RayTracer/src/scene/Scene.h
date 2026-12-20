#pragma once

#include <memory>
#include <string>
#include <vector>

#include "../geometry/Bvh.h"
#include "../geometry/Shape.h"
#include "Camera.h"
#include "Material.h"

namespace rt {

class Scene {
public:
    Camera camera;
    std::vector<Light> lights;
    Color ambient{0.8, 0.8, 0.8};  // global ambient light (hard-coded 0.8 in 2017)
    Color background{0, 0, 0};     // colour of rays that hit nothing (zenith when a horizon is set)
    Color horizon{0, 0, 0};
    bool hasHorizon = false;       // gradient sky from horizon to background
    double ior = 1.000293;         // index of refraction of the surrounding air

    void add(std::unique_ptr<Shape> shape);
    // Builds the acceleration structure; call after the last add().
    void build();

    bool intersect(const Ray& ray, double tmin, double tmax, SurfaceHit& hit) const;
    Color backgroundColor(const Vec3& dir) const;

    size_t objectCount() const { return objects_.size(); }
    size_t primitiveCount() const;

    // After build(): the objects with finite bounds (indexed by the BVH) and the others.
    const std::vector<const Shape*>& boundedObjects() const { return bounded_; }
    const std::vector<const Shape*>& unboundedObjects() const { return unbounded_; }
    const Bvh& bvh() const { return bvh_; }

private:
    std::vector<std::unique_ptr<Shape>> objects_;
    std::vector<const Shape*> bounded_;
    std::vector<const Shape*> unbounded_;
    Bvh bvh_;
};

}  // namespace rt
