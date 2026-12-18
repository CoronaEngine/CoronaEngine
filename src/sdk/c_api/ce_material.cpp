#include "ce_internal.h"

using namespace Corona::Sdk;

namespace {

bool valid_texture(const ce_material_texture& value) noexcept {
    return value.path != nullptr && value.encoding != nullptr && value.wrap != nullptr &&
           value.filter != nullptr;
}

bool valid_slot(const ce_material_slot& value) noexcept {
    return !value.has_texture || valid_texture(value.texture);
}

MaterialTexture to_cpp_texture(const ce_material_texture& value) {
    MaterialTexture texture{};
    texture.path = value.path;
    texture.encoding = value.encoding;
    if (value.has_resource_id != 0) {
        texture.resource_id = value.resource_id;
    } else {
        texture.resource_id.reset();
    }
    for (int index = 0; index < 9; ++index) {
        texture.uv[index] = value.uv[index];
    }
    texture.wrap = value.wrap;
    texture.filter = value.filter;
    return texture;
}

MaterialSlot to_cpp_slot(const ce_material_slot& value) {
    MaterialSlot slot{};
    if (value.has_constant != 0) {
        slot.constant = ktm::fvec3{value.constant.x, value.constant.y, value.constant.z};
    }
    if (value.has_texture != 0) {
        slot.texture = to_cpp_texture(value.texture);
    }
    slot.texture_sqrt = value.texture_sqrt != 0;
    return slot;
}

ce_vec3 to_ce_vec3(const ktm::fvec3& value) {
    return ce_vec3{value.x, value.y, value.z};
}

ce_color4 to_ce_color4(const Color4& value) {
    return ce_color4{value.r, value.g, value.b, value.a};
}

}  // namespace

namespace Corona::Sdk::CApi {

bool valid_material_override(const ce_material_override& value) noexcept {
    return value.name != nullptr;
}

MaterialOverride to_cpp_material_override(const ce_material_override& value) {
    MaterialOverride material{};
    material.name = value.name;
    if (value.has_index != 0) material.index = value.index;
    if (value.has_base_color != 0) {
        material.base_color =
            Color4{value.base_color.r, value.base_color.g, value.base_color.b,
                   value.base_color.a};
    }
    if (value.has_emissive != 0) {
        material.emissive = ktm::fvec3{value.emissive.x, value.emissive.y, value.emissive.z};
    }
    if (value.has_specular_color != 0) {
        material.specular_color =
            ktm::fvec3{value.specular_color.x, value.specular_color.y,
                       value.specular_color.z};
    }
    if (value.has_metallic != 0) material.metallic = value.metallic;
    if (value.has_roughness != 0) material.roughness = value.roughness;
    if (value.has_ior != 0) material.ior = value.ior;
    if (value.has_specular_factor != 0) material.specular_factor = value.specular_factor;
    if (value.has_normal_scale != 0) material.normal_scale = value.normal_scale;
    if (value.has_occlusion_strength != 0) {
        material.occlusion_strength = value.occlusion_strength;
    }
    if (value.has_clearcoat != 0) material.clearcoat = value.clearcoat;
    if (value.has_clearcoat_roughness != 0) {
        material.clearcoat_roughness = value.clearcoat_roughness;
    }
    if (value.has_transmission != 0) material.transmission = value.transmission;
    if (value.has_anisotropic != 0) material.anisotropic = value.anisotropic;
    if (value.has_unlit != 0) material.unlit = value.unlit != 0;
    if (value.has_double_sided != 0) material.double_sided = value.double_sided != 0;
    return material;
}

bool valid_principled_desc(const ce_principled_desc& value) noexcept {
    if (value.material == nullptr) return false;
    if (!valid_slot(value.base_color) || !valid_slot(value.roughness) ||
        !valid_slot(value.metallic) || !valid_slot(value.transmission) ||
        !valid_slot(value.coat) || !valid_slot(value.coat_roughness)) {
        return false;
    }
    if (value.has_normal != 0 && !valid_texture(value.normal)) return false;
    if (value.has_emission != 0 && !valid_slot(value.emission)) return false;
    return true;
}

PrincipledDesc to_cpp_principled_desc(const ce_principled_desc& value) {
    PrincipledDesc desc{};
    desc.material = value.material;
    if (value.has_index != 0) desc.index = value.index;
    desc.base_color = to_cpp_slot(value.base_color);
    desc.roughness = to_cpp_slot(value.roughness);
    desc.metallic = to_cpp_slot(value.metallic);
    desc.transmission = to_cpp_slot(value.transmission);
    desc.coat = to_cpp_slot(value.coat);
    desc.coat_roughness = to_cpp_slot(value.coat_roughness);
    if (value.has_normal != 0) desc.normal = to_cpp_texture(value.normal);
    if (value.has_emission != 0) desc.emission = to_cpp_slot(value.emission);
    desc.two_sided = value.two_sided != 0;
    return desc;
}

ce_material_state to_ce_material_state(const MaterialState& value) noexcept {
    ce_material_state result{};
    result.base_color = to_ce_color4(value.base_color);
    result.emissive = to_ce_vec3(value.emissive);
    result.specular_color = to_ce_vec3(value.specular_color);
    result.metallic = value.metallic;
    result.roughness = value.roughness;
    result.ior = value.ior;
    result.specular_factor = value.specular_factor;
    result.normal_scale = value.normal_scale;
    result.occlusion_strength = value.occlusion_strength;
    result.clearcoat = value.clearcoat;
    result.clearcoat_roughness = value.clearcoat_roughness;
    result.transmission = value.transmission;
    result.anisotropic = value.anisotropic;
    result.unlit = value.unlit ? 1 : 0;
    result.double_sided = value.double_sided ? 1 : 0;
    return result;
}

void to_ce_material_override(const MaterialOverride& value,
                             ce_material_override* out) noexcept {
    if (out == nullptr) return;
    *out = ce_material_override{};
    out->name = nullptr;
    if (value.index) {
        out->has_index = 1;
        out->index = *value.index;
    }
    if (value.base_color) {
        out->has_base_color = 1;
        out->base_color = to_ce_color4(*value.base_color);
    }
    if (value.emissive) {
        out->has_emissive = 1;
        out->emissive = to_ce_vec3(*value.emissive);
    }
    if (value.specular_color) {
        out->has_specular_color = 1;
        out->specular_color = to_ce_vec3(*value.specular_color);
    }
    if (value.metallic) {
        out->has_metallic = 1;
        out->metallic = *value.metallic;
    }
    if (value.roughness) {
        out->has_roughness = 1;
        out->roughness = *value.roughness;
    }
    if (value.ior) {
        out->has_ior = 1;
        out->ior = *value.ior;
    }
    if (value.specular_factor) {
        out->has_specular_factor = 1;
        out->specular_factor = *value.specular_factor;
    }
    if (value.normal_scale) {
        out->has_normal_scale = 1;
        out->normal_scale = *value.normal_scale;
    }
    if (value.occlusion_strength) {
        out->has_occlusion_strength = 1;
        out->occlusion_strength = *value.occlusion_strength;
    }
    if (value.clearcoat) {
        out->has_clearcoat = 1;
        out->clearcoat = *value.clearcoat;
    }
    if (value.clearcoat_roughness) {
        out->has_clearcoat_roughness = 1;
        out->clearcoat_roughness = *value.clearcoat_roughness;
    }
    if (value.transmission) {
        out->has_transmission = 1;
        out->transmission = *value.transmission;
    }
    if (value.anisotropic) {
        out->has_anisotropic = 1;
        out->anisotropic = *value.anisotropic;
    }
    if (value.unlit) {
        out->has_unlit = 1;
        out->unlit = *value.unlit ? 1 : 0;
    }
    if (value.double_sided) {
        out->has_double_sided = 1;
        out->double_sided = *value.double_sided ? 1 : 0;
    }
}

}  // namespace Corona::Sdk::CApi
