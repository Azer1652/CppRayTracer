// Constructive solid geometry (the BOOL< ... > block of the scene language).
// Works on span lists, so any nesting depth is handled exactly.
#pragma once

#include "Shape.h"

namespace rt {

class Csg final : public Shape {
public:
    enum class Op { Union, Difference, Intersection };

    // `material` (optional) overrides the materials of all surfaces of the result.
    Csg(Op op, std::unique_ptr<Shape> a, std::unique_ptr<Shape> b, std::shared_ptr<const Material> material = nullptr);

    AABB bounds() const override { return bounds_; }
    void spans(const Ray& ray, std::vector<Span>& out) const override;
    size_t primitiveCount() const override { return a_->primitiveCount() + b_->primitiveCount(); }

    Op op() const { return op_; }
    const Shape& a() const { return *a_; }
    const Shape& b() const { return *b_; }
    const Material* material() const { return material_.get(); }  // nullptr: no override

    // Combines two sorted, disjoint span lists. Public so it can be unit tested.
    static void combine(Op op, const std::vector<Span>& a, const std::vector<Span>& b, const Material* overrideMat,
                        std::vector<Span>& out);

private:
    Op op_;
    std::unique_ptr<Shape> a_, b_;
    std::shared_ptr<const Material> material_;
    AABB bounds_;
};

}  // namespace rt
