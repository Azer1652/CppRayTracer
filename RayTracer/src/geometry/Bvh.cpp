#include "Bvh.h"

#include <algorithm>
#include <numeric>

namespace rt {

namespace {
constexpr int kBins = 16;
constexpr uint32_t kMaxLeaf = 4;
}  // namespace

void Bvh::build(const std::vector<AABB>& itemBounds) {
    nodes_.clear();
    order_.resize(itemBounds.size());
    std::iota(order_.begin(), order_.end(), 0u);
    if (itemBounds.empty()) return;
    std::vector<Vec3> centroids(itemBounds.size());
    for (size_t i = 0; i < itemBounds.size(); ++i) centroids[i] = itemBounds[i].centroid();
    nodes_.reserve(2 * itemBounds.size());
    nodes_.emplace_back();
    buildRecursive(0, 0, static_cast<uint32_t>(itemBounds.size()), itemBounds, centroids, 0);
}

void Bvh::buildRecursive(uint32_t nodeIndex, uint32_t begin, uint32_t end, const std::vector<AABB>& boxes,
                         const std::vector<Vec3>& centroids, int depth) {
    AABB box, centroidBox;
    for (uint32_t i = begin; i < end; ++i) {
        box.expand(boxes[order_[i]]);
        centroidBox.expand(centroids[order_[i]]);
    }
    nodes_[nodeIndex].box = box;
    const uint32_t count = end - begin;

    auto makeLeaf = [&] {
        nodes_[nodeIndex].first = begin;
        nodes_[nodeIndex].count = count;
    };
    if (count <= 1 || depth >= kMaxDepth) return makeLeaf();

    // Choose the split with the binned surface-area heuristic.
    const Vec3 extent = centroidBox.hi - centroidBox.lo;
    int bestAxis = -1, bestSplit = -1;
    double bestCost = kInf;
    for (int axis = 0; axis < 3; ++axis) {
        if (extent[axis] <= 0) continue;
        AABB binBox[kBins];
        uint32_t binCount[kBins] = {};
        const double scale = kBins / extent[axis];
        for (uint32_t i = begin; i < end; ++i) {
            int b = static_cast<int>((centroids[order_[i]][axis] - centroidBox.lo[axis]) * scale);
            b = std::min(std::max(b, 0), kBins - 1);
            binBox[b].expand(boxes[order_[i]]);
            ++binCount[b];
        }
        double rightArea[kBins];
        uint32_t rightCount[kBins];
        AABB acc;
        uint32_t n = 0;
        for (int b = kBins - 1; b > 0; --b) {
            acc.expand(binBox[b]);
            n += binCount[b];
            rightArea[b] = acc.surfaceArea();
            rightCount[b] = n;
        }
        acc = AABB{};
        n = 0;
        for (int b = 0; b < kBins - 1; ++b) {
            acc.expand(binBox[b]);
            n += binCount[b];
            if (n == 0 || rightCount[b + 1] == 0) continue;
            const double cost = acc.surfaceArea() * n + rightArea[b + 1] * rightCount[b + 1];
            if (cost < bestCost) {
                bestCost = cost;
                bestAxis = axis;
                bestSplit = b;
            }
        }
    }

    const double parentArea = box.surfaceArea();
    const double leafCost = static_cast<double>(count);
    const double splitCost = parentArea > 0 && std::isfinite(parentArea) ? 0.5 + bestCost / parentArea : kInf;

    uint32_t mid;
    if (bestAxis >= 0 && (splitCost < leafCost || count > kMaxLeaf)) {
        const double scale = kBins / extent[bestAxis];
        const double lo = centroidBox.lo[bestAxis];
        auto midIt = std::partition(order_.begin() + begin, order_.begin() + end, [&](uint32_t item) {
            int b = static_cast<int>((centroids[item][bestAxis] - lo) * scale);
            b = std::min(std::max(b, 0), kBins - 1);
            return b <= bestSplit;
        });
        mid = static_cast<uint32_t>(midIt - order_.begin());
    } else if (count > kMaxLeaf) {
        // Degenerate centroids (all in one spot): split by index.
        mid = begin + count / 2;
    } else {
        return makeLeaf();
    }
    if (mid == begin || mid == end) mid = begin + count / 2;
    // Near the depth limit, halve instead: then the items always fit below it.
    const uint64_t room = static_cast<uint64_t>(kMaxLeaf) << (kMaxDepth - 1 - depth);
    if (mid - begin > room || end - mid > room) {
        mid = begin + count / 2;
        const int axis = std::max(bestAxis, 0);
        std::nth_element(order_.begin() + begin, order_.begin() + mid, order_.begin() + end, [&](uint32_t x, uint32_t y) {
            return centroids[x][axis] < centroids[y][axis] || (centroids[x][axis] == centroids[y][axis] && x < y);
        });
    }

    const uint32_t left = static_cast<uint32_t>(nodes_.size());
    nodes_.emplace_back();
    buildRecursive(left, begin, mid, boxes, centroids, depth + 1);
    const uint32_t right = static_cast<uint32_t>(nodes_.size());
    nodes_.emplace_back();
    buildRecursive(right, mid, end, boxes, centroids, depth + 1);
    nodes_[nodeIndex].first = right;
    nodes_[nodeIndex].count = 0;
}

}  // namespace rt
