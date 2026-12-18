#include "Scene.h"

namespace rt {

void Scene::add(std::unique_ptr<Shape> shape) { objects_.push_back(std::move(shape)); }

void Scene::build() {
    bounded_.clear();
    unbounded_.clear();
    std::vector<AABB> boxes;
    for (const auto& obj : objects_) {
        const AABB b = obj->bounds();
        if (b.empty()) continue;
        if (b.finite()) {
            bounded_.push_back(obj.get());
            boxes.push_back(b);
        } else {
            unbounded_.push_back(obj.get());
        }
    }
    bvh_.build(boxes);
}

bool Scene::intersect(const Ray& ray, double tmin, double tmax, SurfaceHit& hit) const {
    bool found = bvh_.closest(ray, tmin, tmax, [&](uint32_t index, double lo, double& hi) {
        SurfaceHit h;
        if (!bounded_[index]->intersect(ray, lo, hi, h)) return false;
        hi = h.t;
        hit = h;
        return true;
    });
    for (const Shape* s : unbounded_) {
        SurfaceHit h;
        if (s->intersect(ray, tmin, tmax, h)) {
            tmax = h.t;
            hit = h;
            found = true;
        }
    }
    return found;
}

Color Scene::backgroundColor(const Vec3& dir) const {
    if (!hasHorizon) return background;
    const double t = std::clamp(dir.y, 0.0, 1.0);
    return lerp(horizon, background, std::sqrt(t));
}

size_t Scene::primitiveCount() const {
    size_t n = 0;
    for (const auto& obj : objects_) n += obj->primitiveCount();
    return n;
}

}  // namespace rt
