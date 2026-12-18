#include "Primitive.h"

namespace rt {

namespace {

constexpr double kTiny = 1e-300;

// Interval of t with lo <= o + d*t <= hi along one axis, plus the outward
// normals of the faces where the interval starts and ends.
// Returns false if the line misses the slab entirely.
bool slab(double o, double d, double lo, double hi, int axis, double& t0, Vec3& n0, double& t1, Vec3& n1) {
    if (std::fabs(d) < kTiny) {
        if (o < lo || o > hi) return false;
        t0 = -kInf;
        t1 = kInf;
        return true;
    }
    double ta = (lo - o) / d;
    double tb = (hi - o) / d;
    Vec3 na, nb;
    na[axis] = -1;
    nb[axis] = 1;
    if (ta > tb) {
        std::swap(ta, tb);
        std::swap(na, nb);
    }
    t0 = ta; n0 = na;
    t1 = tb; n1 = nb;
    return true;
}

// Intersects running interval [t0, t1] with [s0, s1], keeping the normals of
// whichever boundary is tighter.
bool clip(double& t0, Vec3& n0, double& t1, Vec3& n1, double s0, const Vec3& m0, double s1, const Vec3& m1) {
    if (s0 > t0) { t0 = s0; n0 = m0; }
    if (s1 < t1) { t1 = s1; n1 = m1; }
    return t0 <= t1;
}

}  // namespace

Primitive::Primitive(Kind kind, const Transform& transform, std::shared_ptr<const Material> material)
    : kind_(kind), xf_(transform), material_(std::move(material)) {
    AABB local;
    switch (kind_) {
        case Kind::Sphere:
        case Kind::Box: local = {Vec3{-1, -1, -1}, Vec3{1, 1, 1}}; break;
        case Kind::Cylinder:
        case Kind::Cone: local = {Vec3{-1, -1, 0}, Vec3{1, 1, 1}}; break;
        case Kind::Plane: local = AABB::infinite(); break;
    }
    bounds_ = local.transformed(xf_);
}

bool Primitive::localSpan(const Vec3& o, const Vec3& d, double& t0, Vec3& n0, double& t1, Vec3& n1) const {
    switch (kind_) {
        case Kind::Sphere: {
            const double a = dot(d, d);
            const double b = dot(o, d);
            const double c = dot(o, o) - 1.0;
            const double disc = b * b - a * c;
            if (disc < 0 || a < kTiny) return false;
            const double root = std::sqrt(disc);
            // Numerically stable quadratic roots.
            const double q = b >= 0 ? -(b + root) : -(b - root);
            double ra = q / a, rb = (q != 0) ? c / q : ra;
            if (ra > rb) std::swap(ra, rb);
            t0 = ra; t1 = rb;
            n0 = o + d * t0;
            n1 = o + d * t1;
            return true;
        }
        case Kind::Box: {
            t0 = -kInf; t1 = kInf;
            for (int axis = 0; axis < 3; ++axis) {
                double s0, s1;
                Vec3 m0, m1;
                if (!slab(o[axis], d[axis], -1, 1, axis, s0, m0, s1, m1)) return false;
                if (!clip(t0, n0, t1, n1, s0, m0, s1, m1)) return false;
            }
            return std::isfinite(t0) && std::isfinite(t1);
        }
        case Kind::Cylinder: {
            t0 = -kInf; t1 = kInf;
            const double a = d.x * d.x + d.y * d.y;
            const double b = 2 * (o.x * d.x + o.y * d.y);
            const double c = o.x * o.x + o.y * o.y - 1;
            if (a < 1e-14 * dot(d, d)) {
                if (c > 0) return false;  // parallel to the axis and outside the radius
            } else {
                const double disc = b * b - 4 * a * c;
                if (disc < 0) return false;
                const double root = std::sqrt(disc);
                const double s0 = (-b - root) / (2 * a), s1 = (-b + root) / (2 * a);
                const Vec3 p0 = o + d * s0, p1 = o + d * s1;
                t0 = s0; n0 = {p0.x, p0.y, 0};
                t1 = s1; n1 = {p1.x, p1.y, 0};
            }
            double s0, s1;
            Vec3 m0, m1;
            if (!slab(o.z, d.z, 0, 1, 2, s0, m0, s1, m1)) return false;
            return clip(t0, n0, t1, n1, s0, m0, s1, m1);
        }
        case Kind::Cone: {
            // Double cone x^2 + y^2 <= z^2, clipped to the slab 0 <= z <= 1
            // (which keeps only the upper nappe and adds the base cap).
            const double a = d.x * d.x + d.y * d.y - d.z * d.z;
            const double b = 2 * (o.x * d.x + o.y * d.y - o.z * d.z);
            const double c = o.x * o.x + o.y * o.y - o.z * o.z;
            auto sideNormal = [&](double t) {
                const Vec3 p = o + d * t;
                return Vec3{p.x, p.y, -p.z};
            };
            double pieces[2][2];
            int count = 0;
            if (std::fabs(a) < 1e-14 * dot(d, d)) {
                if (std::fabs(b) < kTiny) {
                    if (c > 0) return false;
                    pieces[count][0] = -kInf; pieces[count][1] = kInf; ++count;
                } else {
                    const double r = -c / b;
                    if (b > 0) { pieces[count][0] = -kInf; pieces[count][1] = r; }
                    else { pieces[count][0] = r; pieces[count][1] = kInf; }
                    ++count;
                }
            } else {
                const double disc = b * b - 4 * a * c;
                if (disc < 0) {
                    if (a > 0) return false;
                    pieces[count][0] = -kInf; pieces[count][1] = kInf; ++count;
                } else {
                    const double root = std::sqrt(disc);
                    double r1 = (-b - root) / (2 * a), r2 = (-b + root) / (2 * a);
                    if (r1 > r2) std::swap(r1, r2);
                    if (a > 0) {
                        pieces[count][0] = r1; pieces[count][1] = r2; ++count;
                    } else {
                        pieces[count][0] = -kInf; pieces[count][1] = r1; ++count;
                        pieces[count][0] = r2; pieces[count][1] = kInf; ++count;
                    }
                }
            }
            double z0, z1;
            Vec3 m0, m1;
            if (!slab(o.z, d.z, 0, 1, 2, z0, m0, z1, m1)) return false;
            bool found = false;
            double bestLen = -1;
            for (int i = 0; i < count; ++i) {
                double u0 = pieces[i][0], u1 = pieces[i][1];
                Vec3 k0 = std::isfinite(u0) ? sideNormal(u0) : Vec3{};
                Vec3 k1 = std::isfinite(u1) ? sideNormal(u1) : Vec3{};
                if (!clip(u0, k0, u1, k1, z0, m0, z1, m1)) continue;
                // The slab admits only z >= 0, i.e. the upper nappe.
                if (o.z + d.z * (0.5 * (u0 + u1)) < -1e-12) continue;
                if (u1 - u0 > bestLen) {
                    bestLen = u1 - u0;
                    t0 = u0; n0 = k0; t1 = u1; n1 = k1;
                    found = true;
                }
            }
            return found && std::isfinite(t0) && std::isfinite(t1);
        }
        case Kind::Plane: {
            if (std::fabs(d.y) < kTiny) {
                if (o.y > 0) return false;
                t0 = -kInf; t1 = kInf;
                n0 = n1 = Vec3{0, 1, 0};
                return true;
            }
            const double t = -o.y / d.y;
            if (d.y > 0) { t0 = -kInf; t1 = t; }
            else { t0 = t; t1 = kInf; }
            n0 = n1 = Vec3{0, 1, 0};
            return true;
        }
    }
    return false;
}

SurfaceHit Primitive::makeHit(const Vec3& lo, const Vec3& ld, double t, const Vec3& localNormal) const {
    SurfaceHit h;
    h.t = t;
    if (std::isfinite(t)) {
        h.local = lo + ld * t;
        h.localNormal = normalize(localNormal);
        h.normal = xf_.normalToWorld(localNormal);
    }
    h.material = material_.get();
    return h;
}

void Primitive::spans(const Ray& ray, std::vector<Span>& out) const {
    const Vec3 lo = xf_.pointToLocal(ray.origin);
    const Vec3 ld = xf_.vectorToLocal(ray.dir);
    double t0, t1;
    Vec3 n0, n1;
    if (!localSpan(lo, ld, t0, n0, t1, n1)) return;
    out.push_back({makeHit(lo, ld, t0, n0), makeHit(lo, ld, t1, n1)});
}

bool Primitive::intersect(const Ray& ray, double tmin, double tmax, SurfaceHit& hit) const {
    const Vec3 lo = xf_.pointToLocal(ray.origin);
    const Vec3 ld = xf_.vectorToLocal(ray.dir);
    double t0, t1;
    Vec3 n0, n1;
    if (!localSpan(lo, ld, t0, n0, t1, n1)) return false;
    if (t0 > tmin && t0 < tmax) {
        hit = makeHit(lo, ld, t0, n0);
        return true;
    }
    if (t1 > tmin && t1 < tmax) {
        hit = makeHit(lo, ld, t1, n1);
        return true;
    }
    return false;
}

}  // namespace rt
