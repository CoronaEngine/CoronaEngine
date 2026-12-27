#include <core/shared_data_hub.h>

#include <bit>
#include <cstdlib>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>

#include "base/mgr/registries.h"
#include "base/mgr/alpha_sampler.h"
#include "base/scattering/material.h"
#include "base/shape.h"
#include "gpu_runtime/runtime.h"
#include "math/half.h"
#include "vision/vision_material_adapter.h"

namespace vision {
#include "base/mgr/alpha_coverage.inl"
}

namespace {

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

std::uint64_t material_hash(const Corona::OpticsDevice& optics) {
    Corona::MeshDevice mesh;
    mesh.materialColor = {0.25f, 0.5f, 0.75f, 1.0f};

    auto material = Corona::Systems::Vision::create_vision_material(optics, mesh);
    require(static_cast<bool>(material), "create_vision_material returned null");
    return material->hash();
}

// Exercise material parsing, graph lookup and coverage packing without a GPU.
// Only replace image allocation; use the real Principled and Multiply nodes.
class CpuMaskImage final : public vision::ShaderNode, public vision::ShaderNodeSlotSet,
                           public vision::AlphaImageSource {
    vision::ShaderNodeDesc desc_;
    ocarina::Image image_;
    vision::ShaderNodeSlot coordinates_{"vector"};

public:
    explicit CpuMaskImage(const vision::ShaderNodeDesc& desc) : ShaderNode(desc), desc_(desc) {
        register_slot(coordinates_);
        if (desc.contains("vector")) {
            const auto slot = static_cast<const vision::AttrDesc&>(desc).slot("vector", ocarina::make_float3(0.f));
            coordinates_.set(vision::ShaderNodeSlot::create_slot(slot));
        }
        const auto fn = desc.file_name();
        const auto format = fn == "half" ? ocarina::PixelStorage::HALF4 :
                            fn == "byte" ? ocarina::PixelStorage::BYTE4 : ocarina::PixelStorage::FLOAT4;
        image_ = ocarina::Image::create_empty(format, ocarina::make_uint2(3, 2));
        const uint8_t alpha[]{0, 127, 128, 255, 255, 0};
        for (int i = 0; i < 6; ++i) {
            const auto channel = 4 * i + 3;
            if (format == ocarina::PixelStorage::BYTE4) image_.pixel_ptr<uint8_t>()[channel] = alpha[i];
            else if (format == ocarina::PixelStorage::HALF4)
                image_.pixel_ptr<uint16_t>()[channel] = ocarina::float_to_half(alpha[i] / 255.f);
            else image_.pixel_ptr<float>()[channel] = alpha[i] / 255.f;
        }
    }
    vision::string_view impl_type() const noexcept override { return "image"; }
    vision::string_view category() const noexcept override { return "shadernode"; }
    const vision::ShaderNodeDesc& alpha_descriptor() const noexcept override { return desc_; }
    const ocarina::Image& alpha_image() const noexcept override { return image_; }
};

void test_alpha_coverage() {
    using Json = vision::DataWrap;
    vision::BuiltinNodeRegistry::register_constructor("vision-shadernode-image", "cpu_mask",
        []() -> vision::INodeConstructor* {
            static vision::NodeConstructor<CpuMaskImage> factory;
            return &factory;
        });
    vision::vector<ocarina::Vertex> vertices(3);
    vertices[0].uv = {0.f, 0.f};
    vertices[1].uv = {1.f, 0.f};
    vertices[2].uv = {0.f, 1.f};
    auto mesh = std::make_shared<vision::Mesh>(std::move(vertices), vision::vector<ocarina::Triangle>{{2, 1, 0}});
    const auto instance = [&](const char* mode, const char* format, bool multiply, const char* wrap,
                              bool nearest, bool enabled, float cutoff = .5f, bool custom_uv = false) {
        Json image = {{"channels", "xyz"}, {"node", {{"type", "image"}, {"construct_name", "cpu_mask"},
            {"param", {{"fn", format}, {"wrap", wrap}, {"filter", nearest ? "nearest" : "bilinear"},
                       {"uv_transform", {2, 0, 1, 0, 3, -1, 0, 0, 1}}}}}}};
        if (custom_uv) image["node"]["param"]["vector"] = {.2f, .5f, 0.f};
        Json color = image;
        if (multiply) color = {{"channels", "xyz"}, {"node", {{"type", "math"},
            {"param", {{"lhs", image}, {"rhs", {.25f, .5f, .75f}}}}}}};
        Json param = {{"alpha_mode", mode}, {"alpha_cutoff", cutoff}, {"color", color}};
        if (!enabled) param["has_base_texture"] = false;
        vision::MaterialDesc desc;
        desc.init(vision::ParameterSet{Json{{"type", "principled_bsdf"}, {"param", param}}});
        auto material = vision::Material::create_root(desc);
        auto shape = std::make_shared<vision::ShapeInstance>(mesh);
        shape->set_material(material);
        return shape;
    };
    const auto opaque = instance("OPAQUE", "byte", false, "repeat", false, true);
    const auto blend = instance("BLEND", "float", false, "repeat", false, true);
    const auto disabled = instance("MASK", "half", false, "repeat", false, false);
    const auto pass = instance("MASK", "byte", false, "repeat", false, true, 0.f);
    const auto custom_uv = instance("MASK", "float", true, "repeat", false, true, .5f, true);
    require(vision::collect_alpha_coverage({opaque, blend, disabled, pass, custom_uv}).empty(),
            "irrelevant materials enabled coverage");
    const auto a = instance("MASK", "byte", false, "clamp", true, true);
    const auto b = instance("MASK", "half", true, "mirror", false, true);
    const auto c = instance("MASK", "float", false, "black", true, true);
    const auto words = vision::collect_alpha_coverage({opaque, a, b, c, a});
    require(words.size() >= 5 && !words[0] && words[1] && words[2] && words[3] && words[4],
            "wrong alpha mask instance order");
    const uint32_t flags[]{0, 3, 4, 7, 3};
    for (int i = 1; i <= 4; ++i) {
        auto header = words[i];
        auto indices = words.at(header), uv = words.at(header + 2), mask = words.at(header + 3);
        require(words.at(header + 1) == 1 && words.at(indices) == 2 && words.at(indices + 1) == 1 &&
                    words.at(indices + 2) == 0, "incorrect alpha topology");
        require(indices == words[words[1]] && uv == words[words[1] + 2] &&
                    std::bit_cast<float>(words.at(uv + 2)) == 3.f && std::bit_cast<float>(words.at(uv + 5)) == 2.f,
                "UV transform or mesh sharing mismatch");
        require(words.at(header + 4) == 3 && words.at(header + 5) == 2 &&
                    words.at(mask) == 0xff807f00u && words.at(mask + 1) == 0xffu,
                "alpha pixels lost or reordered");
        require(std::bit_cast<float>(words.at(header + 6)) == 128.f / 255.f && words.at(header + 7) == flags[i],
                "coverage threshold or sampler differs from GI");
    }
    require(words[words[1] + 3] == words[words[4] + 3], "shared image packed twice");

    auto resource = std::make_shared<Corona::MeshMaterialDevice>();
    Corona::MeshDevice item{};
    item.material = resource;
    resource->source.transmission = 1.f;
    resource->source.alpha_cutoff = .25f;
    resource->source.base_color[3] = .5f;
    const auto imported = [&] { return Corona::Systems::Vision::create_vision_material(Corona::OpticsDevice{}, item); };
    require(!imported()->parameters().alpha_masked, "transmissive material misclassified as MASK");
    resource->source.alpha_mode = Corona::Resource::AlphaMode::Mask;
    const auto masked = imported();
    require(masked->parameters().alpha_masked && masked->parameters().alpha_cutoff == .5f,
            "imported glTF mask or its uniform alpha factor was lost");
}

}  // namespace

int main() {
    test_alpha_coverage();
    // A resolved material must retain the same optical inputs with or without
    // an imported material. Inspect shader slots, not only a changed hash.
    for (int path : {0, 1, 2}) {
        Corona::OpticsDevice optics;
        Corona::MeshDevice mesh{};
        mesh.materialIndex = 3;
        if (path == 1) {
            auto source = std::make_shared<Corona::MeshMaterialDevice>();
            source->source.transmission = 0.25f;
            source->source.anisotropic = 0.35f;
            mesh.material = source;
        } else if (path == 2) {
            auto source = std::make_shared<Corona::Materials::Principled>();
            source->expressions = std::make_shared<const nlohmann::json>(nlohmann::json{
                {"transmission", 0.25f}, {"anisotropic", 0.35f}, {"roughness", 0.3f}});
            optics.principled = source;
        }
        auto overrides = std::make_shared<Corona::Materials::Overrides>();
        Corona::Materials::Override row;
        row.ior = 1.7f;
        row.specular_factor = 0.5f;
        row.specular_color = std::array<float, 3>{0.2f, 0.4f, 0.8f};
        row.transmission = 0.8f;
        row.anisotropic = 0.4f;
        row.double_sided = true;
        overrides->push_back(row);
        optics.material_overrides = overrides;
        auto material = Corona::Systems::Vision::create_vision_material(optics, mesh);
        const auto ior = material->input_slot("ior")->average();
        require(ior.size() == 1 && std::abs(ior[0] - 1.7f) < 1e-6f,
                "material override IOR did not reach Vision");
        const auto specular = material->input_slot("spec_tint")->average();
        require(specular.size() == 3 && std::abs(specular[0] - 0.1f) < 1e-6f &&
                    std::abs(specular[1] - 0.2f) < 1e-6f && std::abs(specular[2] - 0.4f) < 1e-6f,
                "specular color and factor did not reach Vision");
        const auto scalar = [](const auto& material, const char* slot) {
            return material->input_slot(slot)->average()[0];
        };
        require(std::abs(scalar(material, "transmission_weight") - 0.8f) < 1e-6f &&
                    std::abs(scalar(material, "anisotropic") - 0.4f) < 1e-6f,
                "transmission or anisotropy did not reach Vision");
        (*overrides)[0].double_sided = false;
        auto one_sided = Corona::Systems::Vision::create_vision_material(optics, mesh);
        require(material->hash() != one_sided->hash(), "double_sided was dropped");

        // Specific zero/false edits must win even when placed before the wildcard.
        Corona::Materials::Override specific;
        specific.index = 3;
        specific.transmission = 0.f;
        specific.anisotropic = 0.f;
        specific.double_sided = false;
        (*overrides)[0].double_sided = true;
        overrides->insert(overrides->begin(), specific);
        auto zero = Corona::Systems::Vision::create_vision_material(optics, mesh);
        require(scalar(zero, "transmission_weight") == 0.f && scalar(zero, "anisotropic") == 0.f,
                "specific zero override did not beat wildcard");
        (*overrides)[1].double_sided = false;
        require(zero->hash() == Corona::Systems::Vision::create_vision_material(optics, mesh)->hash(),
                "specific false override did not beat wildcard");
        (*overrides)[0].index = 7;
        auto unmatched = Corona::Systems::Vision::create_vision_material(optics, mesh);
        require(std::abs(scalar(unmatched, "transmission_weight") - 0.8f) < 1e-6f,
                "unmatched material index affected mesh");
        overrides->clear();
        auto restored = Corona::Systems::Vision::create_vision_material(optics, mesh);
        require(std::abs(scalar(restored, "transmission_weight") - (path ? 0.25f : 0.f)) < 1e-6f &&
                    std::abs(scalar(restored, "anisotropic") - (path ? 0.35f : 0.f)) < 1e-6f,
                "clearing edits did not restore source material inputs");
        // The glass-of-water scene models air inside ice with a relative IOR below one.
        row.ior = 0.763f;
        row.transmission = 2.f;
        row.anisotropic = 2.f;
        overrides->push_back(row);
        auto clamped = Corona::Systems::Vision::create_vision_material(optics, mesh);
        require(std::abs(scalar(clamped, "ior") - 0.763f) < 1e-6f,
                "air-in-ice relative IOR was clamped");
        require(scalar(clamped, "transmission_weight") == 1.f && scalar(clamped, "anisotropic") == 1.f,
                "out-of-range material weights must not reach the BSDF");
        (*overrides)[0].transmission = -1.f;
        (*overrides)[0].anisotropic = -2.f;
        clamped = Corona::Systems::Vision::create_vision_material(optics, mesh);
        require(scalar(clamped, "transmission_weight") == 0.f && scalar(clamped, "anisotropic") == -1.f,
                "negative material weights must be bounded before shading");
        for (float guarded : {0.f, -1.f, 1.f, std::numeric_limits<float>::infinity(),
                              std::numeric_limits<float>::quiet_NaN()}) {
            overrides->front().ior = guarded;
            auto safe = Corona::Systems::Vision::create_vision_material(optics, mesh);
            require(std::abs(scalar(safe, "ior") - 1.0001f) < 1e-6f,
                    "invalid or unit IOR bypassed the transmission guard");
        }
    }

    Corona::OpticsDevice base;
    base.metallic = 0.2f;
    base.roughness = 0.4f;

    Corona::OpticsDevice extended = base;
    extended.subsurface = 0.35f;
    extended.anisotropic = 0.45f;
    extended.sheen = 0.55f;
    extended.sheenTint = 0.65f;
    extended.clearcoat = 0.75f;
    extended.clearcoatGloss = 0.25f;

    require(material_hash(base) != material_hash(extended),
            "extended Corona optics fields did not affect Vision material hash");

    Corona::OpticsDevice clamped = extended;
    clamped.subsurface = 5.0f;
    clamped.anisotropic = 5.0f;
    clamped.sheen = 5.0f;
    clamped.sheenTint = 5.0f;
    clamped.clearcoat = 5.0f;
    clamped.clearcoatGloss = -5.0f;

    require(material_hash(clamped) != 0,
            "clamped extended Corona optics fields produced an invalid material hash");

    auto import_material = [](const nlohmann::json& fields) {
        auto principled = std::make_shared<Corona::Materials::Principled>();
        principled->expressions = std::make_shared<const nlohmann::json>(fields);
        Corona::OpticsDevice optics;
        optics.principled = principled;
        return Corona::Systems::Vision::create_vision_material(optics, Corona::MeshDevice{});
    };
    auto material = import_material({{"alpha_mode", "MASK"}, {"alpha_cutoff", 0.25f},
                                     {"has_base_texture", false}});
    const auto& params = material->parameters();
    require(params.alpha_masked && params.alpha_cutoff == 0.25f, "alpha mask was lost during import");
    require(params.base_texture_specified && params.has_base_texture == false, "explicit base texture override was lost");

    vision::TRegistry<vision::Material> registry;
    auto register_fields = [&](const nlohmann::json& fields) {
        return registry.register_(import_material(fields));
    };
    auto opaque = register_fields(nlohmann::json::object());
    const auto& defaults = opaque->parameters();
    require(!defaults.alpha_masked && defaults.alpha_cutoff == 0.5f && !defaults.has_base_texture &&
            defaults.workflow.empty() && !defaults.glossiness_factor, "unexpected default material parameters");
    require(register_fields({{"alpha_mode", "OPAQUE"}, {"workflow", ""}}) == opaque,
            "explicit default mode and workflow should reuse the default material");
    for (const char* mode : {"OPAQUE", "BLEND"}) {
        auto unmasked = import_material({{"alpha_mode", mode}, {"alpha_cutoff", 0.75f}, {"has_base_texture", true}});
        const auto& alpha = unmasked->parameters();
        require(!alpha.alpha_masked && alpha.alpha_cutoff == defaults.alpha_cutoff &&
                    !alpha.base_texture_specified && !alpha.has_base_texture,
                "unmasked materials should ignore alpha mask overrides during import");
        require(registry.register_(unmasked) == opaque, "unused mask overrides must not change deduplication");
    }
    auto mask = register_fields({{"alpha_mode", "MASK"}});
    require(mask != opaque, "registry merged a masked material with an opaque one");
    require(register_fields({{"alpha_mode", "MASK"}, {"alpha_cutoff", 0.5f}}) == mask,
            "explicit default cutoff should reuse the same masked material");
    require(register_fields({{"alpha_mode", "MASK"}, {"alpha_cutoff", 0.75f}}) != mask,
            "registry merged materials with different alpha cutoffs");
    auto no_texture = register_fields({{"alpha_mode", "MASK"}, {"has_base_texture", false}});
    auto with_texture = register_fields({{"alpha_mode", "MASK"}, {"has_base_texture", true}});
    require(mask != no_texture && mask != with_texture && no_texture != with_texture,
            "registry lost the distinction between absent, false and true base texture overrides");

    auto metallic = register_fields({{"workflow", "metallic_roughness"}});
    auto specular = register_fields({{"workflow", "specular_glossiness"}});
    require(metallic != opaque && specular != opaque && metallic != specular,
            "registry merged distinct material workflows");
    auto zero_gloss = register_fields({{"workflow", "specular_glossiness"}, {"glossiness_factor", 0.0f}});
    auto full_gloss = register_fields({{"workflow", "specular_glossiness"}, {"glossiness_factor", 1.0f}});
    require(specular != zero_gloss && specular != full_gloss && zero_gloss != full_gloss,
            "registry lost the distinction between absent, zero and unit glossiness overrides");

    const auto create_vision_mask = [](const vision::DataWrap& texture, const vision::DataWrap& gloss) {
        vision::MaterialDesc desc;
        desc.init(vision::ParameterSet{vision::DataWrap{
            {"type", "principled_bsdf"}, {"param", {{"alpha_mode", "MASK"}, {"has_base_texture", texture},
                                                     {"workflow", "specular_glossiness"}, {"glossiness_factor", gloss}}}}});
        return vision::Material::create_root(desc);
    };
    const auto null_overrides = create_vision_mask(nullptr, nullptr);
    const auto& null_params = null_overrides->parameters();
    require(null_params.base_texture_specified && null_params.glossiness_factor_specified &&
            !null_params.has_base_texture && !null_params.glossiness_factor,
            "null Vision overrides should use the texture and glossiness inferred from the material graph");
    require(null_overrides->hash() == create_vision_mask(false, 0.f)->hash(),
            "null Vision overrides should retain the hash of explicit false and zero");

    auto imported = import_material({{"alpha_mode", "MASK"}, {"alpha_cutoff", 0.25f}, {"has_base_texture", false},
                                     {"workflow", "specular_glossiness"}, {"glossiness_factor", 0.7f}});
    const auto imported_hash = imported->hash();
    imported->reset_hash();
    require(imported->hash() == imported_hash, "recomputing a Principled material hash changed its value");
    const auto& imported_params = imported->parameters();
    require(imported_params.alpha_masked && imported_params.alpha_cutoff == 0.25f &&
            imported_params.has_base_texture == false && imported_params.workflow == "specular_glossiness" &&
            imported_params.glossiness_factor == 0.7f, "importing a Principled material lost its parameters");

    return 0;
}
