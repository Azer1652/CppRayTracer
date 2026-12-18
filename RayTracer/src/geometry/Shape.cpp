#include "Shape.h"

namespace rt {

bool Shape::intersect(const Ray& ray, double tmin, double tmax, SurfaceHit& hit) const {
    const AABB b = bounds();
    if (b.finite() && !b.hit(ray, tmin, tmax)) return false;
    std::vector<Span> list;
    spans(ray, list);
    for (const Span& s : list) {
        if (s.in.t > tmin && s.in.t < tmax) { hit = s.in; return true; }
        if (s.out.t > tmin && s.out.t < tmax) { hit = s.out; return true; }
        if (s.in.t >= tmax) break;
    }
    return false;
}

}  // namespace rt
