// A parsed scene flattened into the buffers of the WebGPU renderer
// (web/trace.wgsl). The scene language is still parsed by the C++ code, so
// the GPU renders exactly what the CPU renderer would; this only changes the
// representation:
//
//  * every BVH (the scene's and one per mesh file) goes into one node array.
//    A node holds the boxes of its two children and the index of its parent,
//    so the shader can walk the tree without a stack: one bit per level says
//    whether the farther child still has to be visited;
//  * objects become fixed-size records with their world-to-local transform;
//  * triangles are stored ready to intersect (a corner and two edges);
//  * a CSG tree becomes a short stack program. Chains of the same operation
//    are flattened ((a - b) - c, a | b | c) so that most trees, including a
//    column with twenty flutes cut out of it, need no stack beyond the result
//    so far. The material that a BOOL forces on its surfaces, and the normal
//    flip of subtracted surfaces, are worked out per leaf here, so the shader
//    never needs the tree itself.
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
        Push = 0,            // push a leaf primitive
        Union = 1,           // pop b and a, push a | b
        Difference = 2,      // ... a - b
        Intersection = 3,    // ... a & b
        UnionLeaf = 5,       // top = top | leaf
        DifferenceLeaf = 6,  // top = top - leaf
        IntersectionLeaf = 7 // top = top & leaf
    };
    static constexpr int kMaxCsgStack = 4;  // results the shader can hold at once while it runs a program
    static constexpr int kMaxBvhDepth = 32; // levels the shader can keep track of (one bit each)
    static constexpr uint32_t kNone = 0xffffffffu;

    // An interior node of a BVH, 64 bytes: the boxes of its two children and
    // what they are. A child is the index of another node, or a leaf:
    // kLeaf | count << 28 | first (objects or triangles first .. first+count-1).
    static constexpr uint32_t kLeaf = 0x80000000u;
    struct Node {
        float lo0[3];
        uint32_t child0;
        float hi0[3];
        uint32_t child1;
        float lo1[3];
        uint32_t parent;  // of a root: itself
        float hi1[3];
        uint32_t pad;
    };

    // Object, 64 bytes. `rows` hold the world-to-local transform:
    // local = (rows[0..3] . (p, 1), rows[4..7] . (p, 1), rows[8..11] . (p, 1)).
    struct Object {
        uint32_t kind;      // Kind
        uint32_t material;  // index into materials
        uint32_t a;         // CsgObject: first instruction; MeshObject: root node
        uint32_t b;         // CsgObject: number of instructions; others: kFlipped | kLetsLightThrough
        float rows[12];
    };
    static constexpr uint32_t kFlipped = 1;           // a subtracted solid: its normals point inwards
    static constexpr uint32_t kLetsLightThrough = 2;  // its material is transparent

    // Material, 32 words (128 bytes); see materialLayout() in GpuScene.cpp.
    static constexpr int kMaterialWords = 32;

    std::vector<Node> nodes;          // the scene's BVH first (if any object is bounded), then the meshes'
    std::vector<Object> objects;      // bounded objects in BVH order, unbounded objects, then CSG leaves
    // 12 words per triangle: corner x y z, normal index of the corner; edge to
    // the second corner, its normal; edge to the third, its normal. (Floats as
    // their bits; the normals are indices into `normals`, kNone: no normal.)
    static constexpr int kTriangleWords = 12;
    std::vector<uint32_t> triangles;
    std::vector<float> normals;       // 4 per normal: x y z 0
    std::vector<uint32_t> materials;  // kMaterialWords per material (floats stored as their bits)
    std::vector<uint32_t> misc;       // lights, CSG instructions, texture headers and texels

    uint32_t boundedCount = 0;        // objects 0 .. boundedCount-1 are found through node 0
    uint32_t unboundedCount = 0;      // the next unboundedCount objects are tested one by one
    uint32_t lightCount = 0, lightsOffset = 0;  // 8 words per light: x y z radius r g b 0
    uint32_t csgOffset = 0;           // first CSG instruction in misc; Object::a counts from here
    uint32_t texturesOffset = 0;      // 4 words per texture: first texel, width, height, 0
    uint32_t textureCount = 0;        // texels are packed RGBA8 (red in the low byte)
    int csgStack = 0;                 // deepest stack any CSG program needs
    int bvhDepth = 0;                 // levels of the deepest BVH (at most kMaxBvhDepth)
    size_t meshCount = 0, triangleCount = 0, csgPrograms = 0;

    // Fails (and says why) only for scenes the shader cannot render.
    static bool build(const Scene& scene, GpuScene& out, std::string& error);
};

}  // namespace rt

static_assert(sizeof(rt::GpuScene::Node) == 64, "Node must match the WGSL struct");
static_assert(sizeof(rt::GpuScene::Object) == 64, "Object must match the WGSL struct");
