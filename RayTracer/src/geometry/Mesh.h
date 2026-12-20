// Triangle meshes loaded from Wavefront OBJ or Stanford PLY files
// (MESH{ file=...; } in a scene). The triangles and their BVH live in a
// MeshData that is loaded once and shared by every MESH that uses the same
// file, so a scene can place a large model several times for the cost of one.
// Meshes are surfaces, not solids, so they cannot be used inside BOOL< ... >.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "Bvh.h"
#include "Shape.h"

namespace rt {

struct MeshData {
    struct Triangle {
        uint32_t v[3];
        int32_t n[3];  // -1 when the vertex has no normal
    };

    std::vector<Vec3> positions;
    std::vector<Vec3> normals;
    std::vector<Triangle> triangles;
    Bvh bvh;
    AABB bounds;  // in the mesh's own coordinates

    // Computes the missing vertex normals (with `smooth`: area-weighted
    // averages of the face normals) and builds the BVH. Call once after
    // filling positions, normals and triangles.
    void finish(bool smooth);

    // Loads an OBJ (v, vn and f lines; polygons are fan-triangulated) or a
    // PLY file (ascii or binary; x/y/z, optional nx/ny/nz, face lists),
    // chosen by the file extension. Returns nullptr and sets `error` on failure.
    static std::shared_ptr<const MeshData> load(const std::string& path, bool smooth, std::string& error);
};

class Mesh final : public Shape {
public:
    Mesh(std::shared_ptr<const MeshData> data, const Transform& transform, std::shared_ptr<const Material> material);

    // Convenience: MeshData::load followed by the constructor.
    static std::unique_ptr<Mesh> load(const std::string& path, const Transform& transform,
                                      std::shared_ptr<const Material> material, bool smooth, std::string& error);

    AABB bounds() const override { return bounds_; }
    bool isSolid() const override { return false; }
    void spans(const Ray&, std::vector<Span>&) const override {}
    bool intersect(const Ray& ray, double tmin, double tmax, SurfaceHit& hit) const override;
    size_t primitiveCount() const override { return data_->triangles.size(); }

    const MeshData& data() const { return *data_; }
    const Transform& transform() const { return xf_; }
    const Material* material() const { return material_.get(); }

private:
    std::shared_ptr<const MeshData> data_;
    Transform xf_;
    std::shared_ptr<const Material> material_;
    AABB bounds_;
};

}  // namespace rt
