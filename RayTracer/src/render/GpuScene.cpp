#include "GpuScene.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

#include "../geometry/Csg.h"
#include "../geometry/Mesh.h"
#include "../geometry/Primitive.h"

namespace rt {

namespace {

uint32_t bits(double value) {
    const float f = static_cast<float>(value);
    uint32_t u;
    std::memcpy(&u, &f, sizeof u);
    return u;
}

// Rounds outwards, so a box converted to float still contains everything the
// double-precision box contains, with a little margin for the shader's own
// rounding.
float floatDown(double v, double pad) {
    float f = static_cast<float>(v - pad);
    if (static_cast<double>(f) > v - pad) f = std::nextafter(f, -HUGE_VALF);
    return f;
}
float floatUp(double v, double pad) {
    float f = static_cast<float>(v + pad);
    if (static_cast<double>(f) < v + pad) f = std::nextafter(f, HUGE_VALF);
    return f;
}

class Builder {
public:
    Builder(GpuScene& out, std::string& error) : out_(out), error_(error) {}

    bool run(const Scene& scene) {
        const std::vector<const Shape*>& bounded = scene.boundedObjects();
        const std::vector<const Shape*>& unbounded = scene.unboundedObjects();
        out_.boundedCount = static_cast<uint32_t>(bounded.size());
        out_.unboundedCount = static_cast<uint32_t>(unbounded.size());

        // The scene's BVH comes first: node 0 is its root. Its leaves refer
        // to objects through order(), so the objects are stored in that order.
        if (!bounded.empty()) {
            for (const Bvh::Node& n : scene.bvh().nodes()) out_.nodes.push_back(node(n.box, n.first, n.count));
        }
        std::vector<const Shape*> top;
        for (uint32_t index : scene.bvh().order()) top.push_back(bounded[index]);
        top.insert(top.end(), unbounded.begin(), unbounded.end());
        // CSG leaves are appended after the top-level objects while those are converted.
        out_.objects.resize(top.size());
        for (size_t i = 0; i < top.size(); ++i) {
            GpuScene::Object o{};
            if (!object(*top[i], o)) return false;
            out_.objects[i] = o;
        }
        if (!checkTraversalStack()) return false;

        // misc: lights, CSG programs, texture headers, texels.
        out_.lightsOffset = 0;
        out_.lightCount = static_cast<uint32_t>(scene.lights.size());
        for (const Light& l : scene.lights) {
            for (double v : {l.position.x, l.position.y, l.position.z, l.radius, l.color.x, l.color.y, l.color.z, 0.0})
                out_.misc.push_back(bits(v));
        }
        out_.csgOffset = static_cast<uint32_t>(out_.misc.size());
        out_.misc.insert(out_.misc.end(), csg_.begin(), csg_.end());
        out_.texturesOffset = static_cast<uint32_t>(out_.misc.size());
        out_.textureCount = static_cast<uint32_t>(textures_.size());
        out_.misc.resize(out_.misc.size() + 4 * textures_.size(), 0);
        for (size_t i = 0; i < textures_.size(); ++i) {
            const Texture& t = *textures_[i];
            const size_t header = out_.texturesOffset + 4 * i;
            out_.misc[header] = static_cast<uint32_t>(out_.misc.size());
            out_.misc[header + 1] = static_cast<uint32_t>(t.width());
            out_.misc[header + 2] = static_cast<uint32_t>(t.height());
            for (const Color& c : t.texels()) {
                auto byte = [](double v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0)); };
                out_.misc.push_back(byte(c.x) | byte(c.y) << 8 | byte(c.z) << 16 | 0xffu << 24);
            }
        }
        if (out_.misc.size() >= (1u << 31)) return fail("the scene's textures are too large for the GPU");
        return true;
    }

private:
    bool fail(const std::string& message) {
        error_ = message;
        return false;
    }

    GpuScene::Node node(const AABB& box, uint32_t a, uint32_t count) {
        GpuScene::Node n{};
        const double pad = 1e-6 * (1.0 + std::max(maxAbsComponent(box.lo), maxAbsComponent(box.hi)));
        for (int i = 0; i < 3; ++i) {
            n.lo[i] = floatDown(box.lo[i], pad);
            n.hi[i] = floatUp(box.hi[i], pad);
        }
        n.a = a;
        n.count = count;
        return n;
    }

    static void setTransform(GpuScene::Object& o, const Transform& xf) {
        const Vec3 c0 = xf.vectorToLocal({1, 0, 0}), c1 = xf.vectorToLocal({0, 1, 0}), c2 = xf.vectorToLocal({0, 0, 1});
        const Vec3 t = xf.pointToLocal({0, 0, 0});
        for (int i = 0; i < 3; ++i) {
            o.rows[4 * i] = static_cast<float>(c0[i]);
            o.rows[4 * i + 1] = static_cast<float>(c1[i]);
            o.rows[4 * i + 2] = static_cast<float>(c2[i]);
            o.rows[4 * i + 3] = static_cast<float>(t[i]);
        }
    }

    uint32_t material(const Material* m) {
        if (!m) m = &defaultMaterial_;
        auto it = materials_.find(m);
        if (it != materials_.end()) return it->second;
        const uint32_t index = static_cast<uint32_t>(out_.materials.size() / GpuScene::kMaterialWords);
        materials_[m] = index;
        uint32_t flags = (m->fresnel ? 1u : 0u) | (m->checker ? 8u : 0u) | static_cast<uint32_t>(m->mapping) << 4;
        uint32_t tex = 0;
        if (m->texture) {
            flags |= 2u | (m->textureIsEmissive ? 4u : 0u);
            tex = texture(m->texture.get());
        }
        const uint32_t words[GpuScene::kMaterialWords] = {
            bits(m->ambient.x), bits(m->ambient.y), bits(m->ambient.z), bits(m->specularExponent),
            bits(m->diffuse.x), bits(m->diffuse.y), bits(m->diffuse.z), bits(m->reflectivity),
            bits(m->specular.x), bits(m->specular.y), bits(m->specular.z), bits(m->transparency),
            bits(m->emissive.x), bits(m->emissive.y), bits(m->emissive.z), bits(m->ior),
            bits(m->tint.x), bits(m->tint.y), bits(m->tint.z), flags,
            bits(m->reflectTint.x), bits(m->reflectTint.y), bits(m->reflectTint.z), bits(m->textureScale),
            tex, bits(m->checkerScale), bits(m->checkerFactor), bits(m->bump),
            bits(m->bumpScale), 0, 0, 0,
        };
        out_.materials.insert(out_.materials.end(), std::begin(words), std::end(words));
        return index;
    }

    uint32_t texture(const Texture* t) {
        auto it = textureIndex_.find(t);
        if (it != textureIndex_.end()) return it->second;
        const uint32_t index = static_cast<uint32_t>(textures_.size());
        textureIndex_[t] = index;
        textures_.push_back(t);
        return index;
    }

    // Root node of a mesh file's BVH; the triangles are stored in BVH order.
    uint32_t meshRoot(const MeshData& m) {
        auto it = meshRoots_.find(&m);
        if (it != meshRoots_.end()) return it->second;
        uint32_t root = GpuScene::kNone;
        if (!m.bvh.empty()) {
            root = static_cast<uint32_t>(out_.nodes.size());
            const uint32_t triBase = static_cast<uint32_t>(out_.triangles.size() / 6);
            const uint32_t vertexBase = static_cast<uint32_t>(out_.vertices.size() / 4);
            const uint32_t normalBase = vertexBase + static_cast<uint32_t>(m.positions.size());
            for (const Vec3& p : m.positions) out_.vertices.insert(out_.vertices.end(), {float(p.x), float(p.y), float(p.z), 0.f});
            for (const Vec3& n : m.normals) out_.vertices.insert(out_.vertices.end(), {float(n.x), float(n.y), float(n.z), 0.f});
            for (uint32_t index : m.bvh.order()) {
                const MeshData::Triangle& t = m.triangles[index];
                for (int i = 0; i < 3; ++i) out_.triangles.push_back(vertexBase + t.v[i]);
                for (int i = 0; i < 3; ++i)
                    out_.triangles.push_back(t.n[i] >= 0 ? normalBase + static_cast<uint32_t>(t.n[i]) : GpuScene::kNone);
            }
            for (const Bvh::Node& n : m.bvh.nodes())
                out_.nodes.push_back(node(n.box, n.count > 0 ? triBase + n.first : root + n.first, n.count));
            ++out_.meshCount;
            out_.triangleCount += m.triangles.size();
        }
        meshRoots_[&m] = root;
        return root;
    }

    bool object(const Shape& shape, GpuScene::Object& o) {
        if (const auto* p = dynamic_cast<const Primitive*>(&shape)) {
            o.kind = static_cast<uint32_t>(p->kind());
            o.material = material(p->material());
            setTransform(o, p->transform());
            return true;
        }
        if (const auto* m = dynamic_cast<const Mesh*>(&shape)) {
            o.kind = GpuScene::MeshObject;
            o.material = material(m->material());
            o.a = meshRoot(m->data());
            setTransform(o, m->transform());
            return true;
        }
        if (dynamic_cast<const Csg*>(&shape)) {
            CsgNode tree;
            if (!flatten(shape, nullptr, false, tree)) return false;
            const int depth = prepare(tree);
            if (depth > GpuScene::kMaxCsgStack)
                return fail("a BOOL is nested too deeply for the GPU (it needs " + std::to_string(depth) +
                            " span lists at once; the GPU holds " + std::to_string(GpuScene::kMaxCsgStack) + ")");
            out_.csgStack = std::max(out_.csgStack, depth);
            o.kind = GpuScene::CsgObject;
            o.a = static_cast<uint32_t>(csg_.size());
            emit(tree);
            o.b = static_cast<uint32_t>(csg_.size()) - o.a;
            ++out_.csgPrograms;
            return true;
        }
        return fail("an object of an unknown kind cannot be rendered on the GPU");
    }

    // ---------------------------------------------------------------- CSG
    struct CsgNode {
        int op = -1;  // -1: leaf, else Csg::Op
        uint32_t leaf = 0;
        std::vector<CsgNode> kids;
        int depth = 1;
    };

    // Turns the binary tree into n-ary nodes: a | (b | c) -> |(a, b, c), and
    // (a - b) - (c | d) -> -(a, b, c, d), i.e. a minus all the others.
    // `override` is the material of the outermost BOOL that sets one (it wins,
    // as in Csg::combine); `flip` is set for surfaces of subtracted solids.
    bool flatten(const Shape& shape, const Material* override, bool flip, CsgNode& n) {
        if (const auto* p = dynamic_cast<const Primitive*>(&shape)) {
            GpuScene::Object o{};
            o.kind = static_cast<uint32_t>(p->kind());
            o.material = material(override ? override : p->material());
            o.b = flip ? 1u : 0u;
            setTransform(o, p->transform());
            if (out_.objects.size() >= (1u << 28)) return fail("too many objects for the GPU");
            n.op = -1;
            n.leaf = static_cast<uint32_t>(out_.objects.size());
            out_.objects.push_back(o);
            return true;
        }
        const auto* c = dynamic_cast<const Csg*>(&shape);
        if (!c) return fail("only primitives can be combined in a BOOL on the GPU");
        const Material* mat = override ? override : c->material();
        CsgNode a, b;
        if (!flatten(c->a(), mat, flip, a)) return false;
        if (!flatten(c->b(), mat, c->op() == Csg::Op::Difference ? !flip : flip, b)) return false;
        n.op = static_cast<int>(c->op());
        auto append = [&](CsgNode& child, int mergeOp) {
            if (child.op == mergeOp) {
                for (CsgNode& k : child.kids) n.kids.push_back(std::move(k));
            } else {
                n.kids.push_back(std::move(child));
            }
        };
        if (c->op() == Csg::Op::Difference) {
            append(a, static_cast<int>(Csg::Op::Difference));
            append(b, static_cast<int>(Csg::Op::Union));
        } else {
            append(a, n.op);
            append(b, n.op);
        }
        return true;
    }

    // Orders the children so the deepest goes first (Sethi-Ullman; at equal
    // depth a combination before a leaf, since leaves are combined without a
    // stack entry) and returns how many span lists the program needs at once.
    // The first operand of a difference stays first.
    int prepare(CsgNode& n) {
        if (n.op < 0) return n.depth = 1;
        for (CsgNode& k : n.kids) prepare(k);
        const auto from = n.op == static_cast<int>(Csg::Op::Difference) ? n.kids.begin() + 1 : n.kids.begin();
        std::stable_sort(from, n.kids.end(), [](const CsgNode& x, const CsgNode& y) {
            return x.depth > y.depth || (x.depth == y.depth && x.op >= 0 && y.op < 0);
        });
        int depth = n.kids.front().depth;
        for (size_t i = 1; i < n.kids.size(); ++i)
            if (n.kids[i].op >= 0) depth = std::max(depth, 1 + n.kids[i].depth);
        return n.depth = depth;
    }

    void emit(const CsgNode& n) {
        auto instruction = [&](uint32_t op, uint32_t leaf) { csg_.push_back(op << 29 | leaf); };
        if (n.op < 0) return instruction(GpuScene::Push, n.leaf);
        emit(n.kids.front());
        const uint32_t op = n.op == static_cast<int>(Csg::Op::Union)          ? GpuScene::Union
                            : n.op == static_cast<int>(Csg::Op::Difference) ? GpuScene::Difference
                                                                             : GpuScene::Intersection;
        for (size_t i = 1; i < n.kids.size(); ++i) {
            if (n.kids[i].op < 0) {
                instruction(op + 4, n.kids[i].leaf);
            } else {
                emit(n.kids[i]);
                instruction(op, 0);
            }
        }
    }

    GpuScene& out_;
    std::string& error_;
    Material defaultMaterial_ = Material::wall();
    std::map<const Material*, uint32_t> materials_;
    // Interior nodes on the longest path from `root` down to a leaf.
    int depth(uint32_t root) const {
        int deepest = 0;
        std::vector<std::pair<uint32_t, int>> todo{{root, 0}};
        while (!todo.empty()) {
            const auto [index, d] = todo.back();
            todo.pop_back();
            const GpuScene::Node& n = out_.nodes[index];
            if (n.count > 0) {
                deepest = std::max(deepest, d);
            } else {
                todo.push_back({index + 1, d + 1});
                todo.push_back({n.a, d + 1});
            }
        }
        return deepest;
    }

    // The shader walks the scene's BVH and the meshes' with one stack. It goes
    // on with the nearer child and keeps the farther one, so a path down the
    // scene's BVH leaves at most one entry per level; a leaf adds up to 4 mesh
    // instances still to visit, entering a mesh one more entry, and the mesh's
    // BVH one per level again.
    bool checkTraversalStack() {
        int sceneDepth = out_.boundedCount > 0 ? depth(0) : 0;
        int meshDepth = 0;
        for (const auto& [mesh, root] : meshRoots_) {
            if (root != GpuScene::kNone) meshDepth = std::max(meshDepth, depth(root));
        }
        out_.traversalStack = sceneDepth + 4 + (out_.meshCount > 0 ? 1 + meshDepth : 0);
        if (out_.traversalStack > GpuScene::kMaxTraversalStack)
            return fail("the scene's bounding volume hierarchy is too deep for the GPU (a ray may need " +
                        std::to_string(out_.traversalStack) + " stack entries; the GPU holds " +
                        std::to_string(GpuScene::kMaxTraversalStack) + ")");
        return true;
    }

    std::map<const Texture*, uint32_t> textureIndex_;
    std::vector<const Texture*> textures_;
    std::map<const MeshData*, uint32_t> meshRoots_;
    std::vector<uint32_t> csg_;
};

}  // namespace

bool GpuScene::build(const Scene& scene, GpuScene& out, std::string& error) {
    out = GpuScene{};
    Builder builder(out, error);
    return builder.run(scene);
}

}  // namespace rt
