// Surface description. The parameters are the ones of the original thesis
// (ambient/diffuse/specular/emissive Phong terms, reflectivity, transparency)
// plus a few that make glass and water believable.
#pragma once

#include <memory>

#include "../math/Vec3.h"
#include "Texture.h"

namespace rt {

enum class TextureMapping {
    Planar,       // original behaviour: u from local z, v from local y
    Box,          // planar along the dominant axis of the local normal
    Spherical,    // longitude/latitude around the local y axis
    Cylindrical,  // around the local z axis (axis of CYLINDER and CONE)
};

struct Material {
    Color ambient{0, 0, 0};
    Color diffuse{0, 0, 0};
    Color specular{0, 0, 0};
    Color emissive{0, 0, 0};
    double specularExponent = 20;

    double reflectivity = 0;   // fraction of mirror reflection
    double transparency = 0;   // fraction of refracted light
    double ior = 1.0;          // index of refraction
    bool fresnel = false;      // angle-dependent reflection (Schlick) for transparent materials
    Color tint{1, 1, 1};       // colour filter for transmitted light and shadows
    Color reflectTint{1, 1, 1};  // colour of mirror reflections (gold, copper, ...)

    std::shared_ptr<const Texture> texture;
    bool textureIsEmissive = false;  // texture replaces the emissive instead of the diffuse colour
    TextureMapping mapping = TextureMapping::Planar;
    double textureScale = 1;  // repeats per unit of the mapping

    bool checker = false;  // 3D checkerboard (the thesis' "checkered" texture)
    double checkerScale = 4;
    double checkerFactor = 0.4;  // brightness of the dark squares

    double bump = 0;       // strength of procedural ripples (water, hammered metal)
    double bumpScale = 1;  // ripple frequency

    // Presets with the exact values of the 2017 WALL, MIRROR and GLASS classes
    // (GLASS now also uses Fresnel reflection).
    static Material wall();
    static Material mirror();
    static Material glass();
};

}  // namespace rt
