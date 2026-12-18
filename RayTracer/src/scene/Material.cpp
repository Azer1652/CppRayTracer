#include "Material.h"

namespace rt {

Material Material::wall() {
    Material m;
    m.ambient = {0.1, 0.1, 0.1};
    m.diffuse = {0.5, 0.5, 0.5};
    m.specular = {0.1, 0.1, 0.1};
    m.specularExponent = 5;
    return m;
}

Material Material::mirror() {
    Material m;
    m.reflectivity = 0.99;
    m.specularExponent = 10;
    return m;
}

Material Material::glass() {
    Material m;
    m.transparency = 0.9;
    m.reflectivity = 0.05;
    m.ior = 1.46;
    m.specularExponent = 1;
    m.fresnel = true;
    return m;
}

}  // namespace rt
