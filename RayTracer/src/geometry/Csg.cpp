#include "Csg.h"

#include <algorithm>

namespace rt {

Csg::Csg(Op op, std::unique_ptr<Shape> a, std::unique_ptr<Shape> b, std::shared_ptr<const Material> material)
    : op_(op), a_(std::move(a)), b_(std::move(b)), material_(std::move(material)) {
    const AABB ba = a_->bounds(), bb = b_->bounds();
    switch (op_) {
        case Op::Union: bounds_ = ba; bounds_.expand(bb); break;
        case Op::Difference: bounds_ = ba; break;
        case Op::Intersection: bounds_ = AABB::intersection(ba, bb); break;
    }
}

void Csg::spans(const Ray& ray, std::vector<Span>& out) const {
    if (bounds_.empty()) return;
    if (bounds_.finite() && !bounds_.hit(ray, -kInf, kInf)) return;

    std::vector<Span> sa, sb;
    a_->spans(ray, sa);
    if (sa.empty() && op_ != Op::Union) return;
    b_->spans(ray, sb);
    combine(op_, sa, sb, material_.get(), out);
}

void Csg::combine(Op op, const std::vector<Span>& a, const std::vector<Span>& b, const Material* overrideMat,
                  std::vector<Span>& out) {
    struct Event {
        double t;
        bool enter;
        bool fromB;
        const SurfaceHit* hit;
    };
    std::vector<Event> events;
    events.reserve(2 * (a.size() + b.size()));
    for (const Span& s : a) {
        events.push_back({s.in.t, true, false, &s.in});
        events.push_back({s.out.t, false, false, &s.out});
    }
    for (const Span& s : b) {
        events.push_back({s.in.t, true, true, &s.in});
        events.push_back({s.out.t, false, true, &s.out});
    }
    // At equal t, process entries before exits: touching solids then merge
    // instead of leaving zero-width gaps or slivers.
    std::stable_sort(events.begin(), events.end(), [](const Event& x, const Event& y) {
        if (x.t != y.t) return x.t < y.t;
        return x.enter && !y.enter;
    });

    auto inside = [op](bool inA, bool inB) {
        switch (op) {
            case Op::Union: return inA || inB;
            case Op::Difference: return inA && !inB;
            case Op::Intersection: return inA && inB;
        }
        return false;
    };

    const size_t first = out.size();
    bool inA = false, inB = false, state = false;
    Span current;
    for (const Event& e : events) {
        (e.fromB ? inB : inA) = e.enter;
        const bool now = inside(inA, inB);
        if (now == state) continue;
        SurfaceHit h = *e.hit;
        // Surfaces of the subtracted solid face the other way in the result.
        if (op == Op::Difference && e.fromB) {
            h.normal = -h.normal;
            h.localNormal = -h.localNormal;
        }
        if (overrideMat) h.material = overrideMat;
        if (now) {
            current.in = h;
        } else {
            current.out = h;
            constexpr double kSliver = 1e-9;
            if (current.out.t - current.in.t > kSliver) {
                // Merge with the previous span if only a sliver separates them.
                if (out.size() > first && current.in.t - out.back().out.t <= kSliver) out.back().out = current.out;
                else out.push_back(current);
            }
        }
        state = now;
    }
}

}  // namespace rt
