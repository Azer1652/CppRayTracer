// A parsed scene flattened into the buffers of the WebGPU renderer
// (web/trace.wgsl). The scene language is still parsed by the C++ code, so
// the GPU renders exactly what the CPU renderer would; this only changes the
// representation:
//
//  * every BVH (the scene's and one per mesh file) goes into one node array;
//  * objects become fixed-size records with their world-to-local transform;
//  * a CSG tree becomes a short stack program over span lists. Chains of the
//    same operation are flattened ((a - b) - c, a | b | c) so that most trees,
//    including a column with twenty flutes cut out of it, need a stack of
//    just one or two span lists. The material that a BOOL forces on its
//    surfaces, and the normal flip of subtracted surfaces, are worked out per
//    leaf here, so the shader never needs the tree itself.
//
// The structs below and their counterparts in web/trace.wgsl must stay in step.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "../scene/Scene.h"

namespace rt {

struct GpuScene {
    enum Kind : uint32_t { Sphere = 0, Box = 1, Cylinder = 2, Cone = 3, Plane = 4, CsgObject = 5, MeshObject = 6 };

    // CSG instructions: opcode in the top 3 bits, a leaf object in the rest.
    enum Opcode : uint32_t {
        Push = 0,            // push the span of a leaf primitive
        Union = 1,           // pop b and a, push a | b
        Difference = 2,      // ... a - b
        Intersection = 3,    // ... a & b
        UnionLeaf = 5,       // top = top | leaf
        DifferenceLeaf = 6,  // top = top - leaf
        IntersectionLeaf = 7 // top = top & leaf
    };
    static constexpr int kMaxCsgStack = 4;  // span lists the shader can hold at once
    static constexpr int kMaxTraversalStack = 72;  // entries of the shader's BVH stack (STACK in trace.wgsl)
    static constexpr uint32_t kNone = 0xffffffffu;

    // BVH node, 32 bytes. Interior node (count == 0): `a` is the right child,
    // the left child is the next node. Leaf: objects or triangles a .. a+count-1.
    struct Node {
        float lo[3];
        uint32_t a;
        float hi[3];
        uint32_t count;
    };

    // Object, 64 bytes. `rows` hold the world-to-local transform:
    // local = (rows[0..3] . (p, 1), rows[4..7] . (p, 1), rows[8..11] . (p, 1)).
    struct Object {
        uint32_t kind;      // Kind
        uint32_t material;  // index into materials
        uint32_t a;         // CsgObject: first instruction; MeshObject: root node
        uint32_t b;         // CsgObject: number of instructions; leaf of a CSG tree: 1 if its normals are flipped
        float rows[12];
    };

    // Material, 32 words (128 bytes); see materialLayout() in GpuScene.cpp.
    static constexpr int kMaterialWords = 32;

    std::vector<Node> nodes;          // the scene's BVH first (if any object is bounded), then the meshes'
    std::vector<Object> objects;      // bounded objects in BVH order, unbounded objects, then CSG leaves
    std::vector<uint32_t> triangles;  // 6 per triangle: v0 v1 v2 n0 n1 n2 (indices into vertices; kNone: no normal)
    std::vector<float> vertices;      // 4 per vertex: x y z 0 (mesh positions and normals)
    std::vector<uint32_t> materials;  // kMaterialWords per material (floats stored as their bits)
    std::vector<uint32_t> misc;       // lights, CSG instructions, texture headers and texels

    uint32_t boundedCount = 0;        // objects 0 .. boundedCount-1 are found through node 0
    uint32_t unboundedCount = 0;      // the next unboundedCount objects are tested one by one
    uint32_t lightCount = 0, lightsOffset = 0;  // 8 words per light: x y z radius r g b 0
    uint32_t csgOffset = 0;           // first CSG instruction in misc; Object::a counts from here
    uint32_t texturesOffset = 0;      // 4 words per texture: first texel, width, height, 0
    uint32_t textureCount = 0;        // texels are packed RGBA8 (red in the low byte)
    int csgStack = 0;                 // deepest stack any CSG program needs
    int traversalStack = 0;           // BVH stack entries a ray may need (at most kMaxTraversalStack)
    size_t meshCount = 0, triangleCount = 0, csgPrograms = 0;

    // Fails (and says why) only for scenes the shader cannot render.
    static bool build(const Scene& scene, GpuScene& out, std::string& error);
};

}  // namespace rt

static_assert(sizeof(rt::GpuScene::Node) == 32, "Node must match the WGSL struct");
static_assert(sizeof(rt::GpuScene::Object) == 64, "Object must match the WGSL struct");
