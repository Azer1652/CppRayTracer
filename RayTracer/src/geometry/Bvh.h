// Bounding volume hierarchy built with the binned surface-area heuristic.
// Used twice: over the objects of a scene and over the triangles of a mesh.
// This is what makes scenes with thousands of objects practical; the 2017
// version tested every ray against every object.
#pragma once

#include <cstdint>
#include <vector>

#include "AABB.h"

namespace rt {

class Bvh {
public:
    void build(const std::vector<AABB>& itemBounds);
    bool empty() const { return nodes_.empty(); }
    size_t nodeCount() const { return nodes_.size(); }
    const AABB& rootBounds() const { return nodes_.front().box; }

    // Finds the closest hit. `test(item, tmin, tmax)` must return true when it
    // found a hit closer than tmax and lower tmax to that distance.
    template <class TestFn>
    bool closest(const Ray& ray, double tmin, double& tmax, TestFn&& test) const;

private:
    struct Node {
        AABB box;
        uint32_t first = 0;  // leaf: first index into order_; interior: index of right child
        uint32_t count = 0;  // > 0 for leaves
    };

    void buildRecursive(uint32_t nodeIndex, uint32_t begin, uint32_t end, const std::vector<AABB>& boxes,
                        const std::vector<Vec3>& centroids, int depth);

    std::vector<Node> nodes_;
    std::vector<uint32_t> order_;
};

template <class TestFn>
bool Bvh::closest(const Ray& ray, double tmin, double& tmax, TestFn&& test) const {
    if (nodes_.empty()) return false;
    bool found = false;
    uint32_t stack[64];
    int sp = 0;
    stack[sp++] = 0;
    while (sp > 0) {
        const Node& node = nodes_[stack[--sp]];
        if (!node.box.hit(ray, tmin, tmax)) continue;
        if (node.count > 0) {
            for (uint32_t i = 0; i < node.count; ++i)
                if (test(order_[node.first + i], tmin, tmax)) found = true;
            continue;
        }
        // Visit the nearer child first so tmax shrinks early.
        const uint32_t left = static_cast<uint32_t>(&node - nodes_.data()) + 1;
        const uint32_t right = node.first;
        double tl = kInf, tr = kInf;
        const bool hl = nodes_[left].box.hit(ray, tmin, tmax, &tl);
        const bool hr = nodes_[right].box.hit(ray, tmin, tmax, &tr);
        if (hl && hr) {
            if (tl <= tr) { stack[sp++] = right; stack[sp++] = left; }
            else { stack[sp++] = left; stack[sp++] = right; }
        } else if (hl) {
            stack[sp++] = left;
        } else if (hr) {
            stack[sp++] = right;
        }
    }
    return found;
}

}  // namespace rt
