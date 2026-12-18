#pragma once

#include "../math/Transform.h"
#include "Ray.h"

namespace rt {

struct AABB {
    Vec3 lo{kInf, kInf, kInf};
    Vec3 hi{-kInf, -kInf, -kInf};

    static AABB infinite() { return {Vec3{-kInf, -kInf, -kInf}, Vec3{kInf, kInf, kInf}}; }

    bool empty() const { return lo.x > hi.x || lo.y > hi.y || lo.z > hi.z; }
    bool finite() const {
        return std::isfinite(lo.x) && std::isfinite(lo.y) && std::isfinite(lo.z) && std::isfinite(hi.x) &&
               std::isfinite(hi.y) && std::isfinite(hi.z);
    }
    void expand(const Vec3& p) { lo = vmin(lo, p); hi = vmax(hi, p); }
    void expand(const AABB& b) { lo = vmin(lo, b.lo); hi = vmax(hi, b.hi); }
    Vec3 centroid() const { return (lo + hi) * 0.5; }
    double surfaceArea() const {
        if (empty()) return 0;
        const Vec3 d = hi - lo;
        return 2 * (d.x * d.y + d.y * d.z + d.z * d.x);
    }
    static AABB intersection(const AABB& a, const AABB& b) { return {vmax(a.lo, b.lo), vmin(a.hi, b.hi)}; }

    // Bounds of this (local) box after transforming it to world space.
    AABB transformed(const Transform& xf) const {
        if (empty()) return {};
        if (!finite()) return infinite();
        AABB out;
        for (int i = 0; i < 8; ++i) {
            const Vec3 c{(i & 1) ? hi.x : lo.x, (i & 2) ? hi.y : lo.y, (i & 4) ? hi.z : lo.z};
            out.expand(xf.pointToWorld(c));
        }
        return out;
    }

    // Slab test. Returns the parametric overlap [t0, t1] clipped to [tmin, tmax].
    bool hit(const Ray& r, double tmin, double tmax, double* tEntry = nullptr) const {
        for (int a = 0; a < 3; ++a) {
            double t0 = (lo[a] - r.origin[a]) * r.invDir[a];
            double t1 = (hi[a] - r.origin[a]) * r.invDir[a];
            if (t0 > t1) std::swap(t0, t1);
            tmin = t0 > tmin ? t0 : tmin;
            tmax = t1 < tmax ? t1 : tmax;
            if (tmax < tmin) return false;
        }
        if (tEntry) *tEntry = tmin;
        return true;
    }
};

}  // namespace rt
