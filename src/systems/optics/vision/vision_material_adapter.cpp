#include "vision_material_adapter.h"
#include <horizon/core/logging.h>

#include <core/shared_data_hub.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>

#include "base/import/node_desc.h"
#include "base/mgr/scene.h"
#include "dsl/compiler/shader_files.h"
#include "systems/common/diagnostic_env.h"
#include "base/scattering/material_program.h"
#include "base/illumination/light.h"
#include "base/shape.h"
#include "vision_texture_adapter.h"

namespace Corona::Systems::Vision {

namespace {

float clamp01(float value) {
    return std::clamp(value, 0.0f, 1.0f);
}

float relative_ior(float value) {
    // Air inside ice has eta < 1. Keep the existing guard at unity, where
    // straight-through transmission has a zero microfacet half-vector.
    constexpr float guarded_unity = 1.0001f;
    if (!std::isfinite(value) || value <= 0.f) return guarded_unity;
    return value < 1.f ? value : std::max(guarded_unity, value);
}

::vision::DataWrap grayscale(float value) {
    const float v = clamp01(value);
    return ::vision::DataWrap::array({v, v, v});
}

template<typename F>
void visit_material_overrides(const OpticsDevice& optics, const MeshDevice& mesh, F&& apply) {
    if (!optics.material_overrides) return;
    const std::string name = mesh.material ? mesh.material->source.name : std::string{};
    for (bool specific : {false, true}) {
        for (const auto& row : *optics.material_overrides) {
            if ((row.index.has_value() || row.material != "*") == specific &&
                row.matches(mesh.materialIndex, name)) apply(row);
        }
    }
}

void set_surface_inputs(::vision::MaterialDesc& desc, const Resource::MaterialParameters& value) {
    desc.set_value("roughness", value.roughness);
    desc.set_value("metallic", value.metallic);
    desc.set_value("transmission_weight", clamp01(value.transmission));
    desc.set_value("anisotropic", std::clamp(value.anisotropic, -1.f, 1.f));
    desc.set_value("ior", relative_ior(value.ior));
    desc.set_value("spec_tint", ::vision::DataWrap::array({
        value.specular_factor * value.specular_color[0],
        value.specular_factor * value.specular_color[1],
        value.specular_factor * value.specular_color[2]}));
    desc.set_value("two_sided", value.double_sided);
    desc.set_value("coat_weight", value.clearcoat);
    desc.set_value("coat_roughness", value.clearcoat_roughness);
}

}  // namespace

std::shared_ptr<::vision::Material> create_vision_material(
    const OpticsDevice& optics,
    const MeshDevice& mesh_dev) {

    // Build a MaterialDesc for principled_bsdf.
    // Pass an explicit type plus an empty param object (not a default-constructed null ParameterSet):
    // MaterialDesc::init -> GraphDesc::init -> NodeDesc::set_parameter asserts
    // is_object() and uses nlohmann value()/at(), which abort()/SIGABRT on a
    // null payload under JSON_NOEXCEPTION.
    auto material_json = ::vision::DataWrap::object();
    material_json["type"] = "principled_bsdf";
    material_json["param"] = ::vision::DataWrap::object();
    ::vision::MaterialDesc desc("principled_bsdf");
    desc.init(::vision::ParameterSet{material_json});
    const auto* setting = std::getenv("CORONA_STANDARD_MATERIALS");
    desc.set_value("runtime_graph", !setting || std::string_view(setting) != "0");
    // Imported surfaces do not request Vision's default subsurface component.
    desc.set_value("subsurface_weight",0.f);

    const auto apply_material_overrides = [&](Resource::MaterialParameters& value) {
        visit_material_overrides(optics, mesh_dev, [&](const auto& row) { row.apply(value); });
    };

    {
        static int logged = 0;
        if (logged < 6) {
            ++logged;
            CFW_LOG_WARNING("[Appearance] build: principled={} expressions={} mesh_material={}",
                            optics.principled != nullptr,
                            optics.principled && optics.principled->expressions != nullptr,
                            mesh_dev.material != nullptr);
        }
    }

    if (optics.principled && optics.principled->expressions) {
        auto p=*optics.principled->expressions;
        std::optional<float> specular_factor;
        visit_material_overrides(optics, mesh_dev, [&](const auto& row) {
            if (row.base_color) p["base_color"] = AppearanceJson::array(
                {(*row.base_color)[0], (*row.base_color)[1], (*row.base_color)[2]});
            if (row.metallic) p["metallic"] = *row.metallic;
            if (row.roughness) p["roughness"] = *row.roughness;
            if (row.transmission) p["transmission"] = clamp01(*row.transmission);
            if (row.anisotropic) p["anisotropic"] = std::clamp(*row.anisotropic, -1.f, 1.f);
            if (row.ior) p["ior"] = relative_ior(*row.ior);
            if (row.specular_color) p["specular"] = *row.specular_color;
            if (row.specular_factor) specular_factor = row.specular_factor;
            if (row.double_sided) p["two_sided"] = *row.double_sided;
            if (row.clearcoat) p["coat"] = *row.clearcoat;
            if (row.clearcoat_roughness) p["coat_roughness"] = *row.clearcoat_roughness;
        });
        if (specular_factor) {
            auto specular = p.value("specular", AppearanceJson::array({1.f, 1.f, 1.f}));
            if (specular.is_number()) specular = specular.get<float>() * *specular_factor;
            else if (specular.is_array()) for (auto& channel : specular) channel = channel.get<float>() * *specular_factor;
            else specular = {{"kind", "multiply"}, {"a", specular}, {"b", *specular_factor}};
            p["specular"] = std::move(specular);
        }
        for (const char* key : {"alpha_mode", "alpha_cutoff", "has_base_texture", "workflow", "glossiness_factor"}) {
            if (p.contains(key)) desc.set_value(key, vision_json(p.at(key)));
        }
        // Reflection sidedness is independent of the area light's sidedness.
        desc.set_value("two_sided", p.value("two_sided", false));
        const std::pair<const char*,const char*> slots[]={{"base_color","color"},{"metallic","metallic"},
            {"roughness","roughness"},{"ior","ior"},{"specular","spec_tint"},
            {"transmission","transmission_weight"},{"anisotropic","anisotropic"},
            {"coat","coat_weight"},{"coat_roughness","coat_roughness"}};
        for (auto [source,target]:slots) if (p.contains(source))
            desc.set_value(target,vision_json(appearance_slot(p[source],
                std::string_view(source)=="base_color" || std::string_view(source)=="specular" ? 3:1)));
        if (p.contains("normal")) {
            // Material's optional normal input references a named graph node;
            // unlike regular Principled slots it cannot take an inline node.
            ::vision::ShaderNodeDesc normal;
            normal.init(::vision::ParameterSet{vision_json({{"type","converter"},
                {"construct_name","normal_map"},
                {"param",{{"color",appearance_slot(p["normal"])},{"strength",1.f}}}})});
            desc.node_map.emplace("corona_normal",std::move(normal));
            desc.set_value("normal",::vision::DataWrap{{"channels","xyz"},{"node","corona_normal"}});
        }
        return ::vision::Material::create_root(desc);
    }

    if (mesh_dev.material) {
        const auto& source=mesh_dev.material->source;
        auto value=static_cast<Resource::MaterialParameters>(source);
        apply_material_overrides(value);
        AppearanceJson color={value.base_color[0],value.base_color[1],value.base_color[2]};
        const bool mask = source.alpha_mode == Resource::AlphaMode::Mask;
        const float factor = clamp01(value.base_color[3]);
        const float cutoff = clamp01(source.alpha_cutoff);
        if (mask) {
            // Both GI and the acceleration backends read the original image
            // alpha. Account for glTF's uniform factor once, at import.
            desc.set_value("alpha_mode", "MASK");
            desc.set_value("alpha_cutoff", cutoff == 0.f ? 0.f : factor <= cutoff ? 1.f : cutoff / factor);
        }
        if (mask && factor < cutoff) {
            // No texel can pass, even on a material without an albedo map.
            // Share one transparent texel so GI sees the same rejection.
            const AppearanceJson node = {{"type", "image"}, {"param", {
                {"fn", ":corona:empty-alpha-mask"}, {"color_space", "linear"}}}};
            ::vision::ShaderNodeDesc image_desc;
            image_desc.init(::vision::ParameterSet{vision_json(node)});
            auto* pipeline = ::vision::Global::instance().pipeline();
            if (!pipeline) throw std::runtime_error("Image material requires an active Vision pipeline");
            if (!pipeline->image_pool().is_contain(image_desc.hash())) {
                register_appearance_image(node, ocarina::Image::pure_color(
                    ocarina::make_float4(1.f, 1.f, 1.f, 0.f), ocarina::LINEAR, ocarina::make_uint2(1)));
            }
            color = {{"channels", "xyz"}, {"node", node}};
        } else if (source.albedo_texture!=Resource::InvalidTextureId) {
            const AppearanceJson image={{"kind","image"},{"resource_id",source.albedo_texture}};
            color=appearance_slot({{"kind","multiply"},{"a",image},{"b",color}});
        }
        desc.set_value("color",vision_json(color));
        set_surface_inputs(desc, value);
        return ::vision::Material::create_root(desc);
    }

    Resource::MaterialParameters value{};
    value.base_color = {mesh_dev.materialColor[0], mesh_dev.materialColor[1],
                        mesh_dev.materialColor[2], mesh_dev.materialColor[3]};
    value.roughness = optics.roughness;
    value.metallic = optics.metallic;
    value.anisotropic = std::clamp(optics.anisotropic, -1.0f, 1.0f);
    value.clearcoat = clamp01(optics.clearcoat);
    value.clearcoat_roughness = std::clamp(1.0f - optics.clearcoatGloss, 0.0001f, 1.0f);
    apply_material_overrides(value);

    value.clearcoat = clamp01(value.clearcoat);
    value.clearcoat_roughness = std::clamp(value.clearcoat_roughness, 0.0001f, 1.f);

    desc.set_value("color",
                   ::vision::DataWrap::array({value.base_color[0], value.base_color[1],
                                              value.base_color[2]}));

    // Corona OpticsDevice exposes a Disney-style principled parameter set.
    // Map only fields that have a clear Vision principled_bsdf slot; unsupported
    // fields intentionally fall back to Vision defaults instead of pretending to
    // be visually equivalent.
    set_surface_inputs(desc, value);
    desc.set_value("subsurface_weight", clamp01(optics.subsurface));
    desc.set_value("sheen_weight", clamp01(optics.sheen));
    desc.set_value("sheen_tint", grayscale(optics.sheenTint));

    return ::vision::Material::create_root(desc);
}

StandardMaterialSlots prepare_standard_materials(::vision::Scene& scene) {
    auto& materials = scene.materials();
    if (materials.empty() || materials.mode() != ocarina::ETopology ||
        scene.process_mediums() || materials.topology_num() > 6) return {};
    const bool programmed = std::all_of(materials.begin(), materials.end(), [](const auto& material) {
        return ::vision::material_program(material.get()) != nullptr;
    });
    // Programmed scenes always share a dispatch table, including when building
    // the cache locally. Only the legacy specializations require a baked set.
    const auto* setting = std::getenv("CORONA_STANDARD_MATERIALS");
    std::error_code ec;
    if (setting ? !Corona::Systems::Diagnostics::parse_env_flag(setting)
                : !programmed && !std::filesystem::is_regular_file(ocarina::ShaderFiles::instance().runtime_directory() /
                                                    "precompiled" / "standard-v1.json", ec)) return {};

    // Use real Principled graphs so their layout, switches and topology hashes
    // follow the same code as the importer. IDs are the sorted topology ranks.
    auto make = [programmed](bool two_sided, float metallic, float transmission,
                             bool textured = false, float coat = 0.f, float sheen = 0.f) {
        ::vision::MaterialDesc desc("principled_bsdf");
        desc.init(::vision::ParameterSet{vision_json({{"type","principled_bsdf"},{"param",AppearanceJson::object()}})});
        desc.set_value("runtime_graph", programmed);
        desc.set_value("two_sided", two_sided);
        desc.set_value("sheen_weight", sheen);
        desc.set_value("subsurface_weight", 0.f);
        desc.set_value("metallic", metallic);
        desc.set_value("transmission_weight", transmission);
        desc.set_value("coat_weight", coat);
        if (textured) {
            const AppearanceJson node = {{"type","image"}, {"param", {
                {"fn",":corona:standard-white"}, {"color_space","linear"}}}};
            ::vision::ShaderNodeDesc image;
            image.init(::vision::ParameterSet{vision_json(node)});
            auto& pool = ::vision::Global::instance().pipeline()->image_pool();
            if (!pool.is_contain(image.hash())) {
                register_appearance_image(node, ocarina::Image::pure_color(
                    ocarina::make_float4(1.f), ocarina::LINEAR, ocarina::make_uint2(1)));
            }
            desc.set_value("color", vision_json({{"channels","xyz"},{"node",node}}));
        }
        return ::vision::Material::create_root(desc);
    };
    StandardMaterialSlots slots{
        make(true, 0.f, 0.f), make(true, 1.f, 0.f), make(false, 0.f, 1.f),
        make(true, 0.f, .5f), make(true, 0.f, 0.f, false, 1.f),
        // Nonzero sheen requests the complete graph path without a dummy image.
        programmed ? make(true, 0.f, 0.f, false, 0.f, 1.f) : make(true, 0.f, 0.f, true)};
    const auto count = materials.topology_num();
    const auto instances = materials.all_instance_num();
    // Never replace an authored material or pad an unsupported specialization.
    for (const auto& material : materials) {
        const auto key = material->topology_hash();
        if (std::none_of(slots.begin(), slots.end(), [key](const auto& slot) {
                return slot->topology_hash() == key;
            })) {
            CFW_LOG_INFO("Vision standard materials: specialized fallback for topology {}", key);
            return {};
        }
    }
    if (programmed) {
        std::array<unsigned, 6> usage{};
        materials.for_each_instance([&](const auto& material) {
            for (size_t i = 0; i < slots.size(); ++i) {
                if (material->topology_hash() == slots[i]->topology_hash()) ++usage[i];
            }
        });
        CFW_LOG_INFO("Vision lobe instances: opaque={}, metal={}, glass={}, translucent={}, layered={}, graph={}",
                     usage[0], usage[1], usage[2], usage[3], usage[4], usage[5]);
    }
    std::erase_if(slots, [&](const auto& slot) {
        return std::any_of(materials.begin(), materials.end(), [&](const auto& material) {
            return slot->topology_hash() == material->topology_hash();
        });
    });
    for (const auto& slot : slots) scene.material_registry().push_back(slot);
    if (programmed) {
        CFW_LOG_INFO("Vision material programs: {} fixed topologies, {} live, {} reserved, {} instances",
                     materials.topology_num(), count, slots.size(), instances);
    } else {
        CFW_LOG_INFO("Vision standard materials: {} live topologies, {} reserved, {} total",
                     count, slots.size(), materials.topology_num());
    }
    return slots;
}

void attach_vision_emission(::vision::Scene& scene, ::vision::ShapeInstance& instance,
    const OpticsDevice& optics, const MeshDevice& mesh, unsigned instance_index) {
    AppearanceJson color=AppearanceJson::array({0.,0.,0.});
    auto emission_texture=Resource::InvalidTextureId;
    bool two_sided=false;
    if (optics.principled && optics.principled->expressions) {
        color=optics.principled->expressions->value("emission",color);
        two_sided=optics.principled->emission_two_sided;
    } else if (mesh.material) {
        color=mesh.material->source.emissive;
        emission_texture=mesh.material->source.emissive_texture;
    }
    // An actor can supply emission even when its OBJ has no material library.
    visit_material_overrides(optics, mesh, [&](const auto& row) {
        if (row.emissive) color = *row.emissive;
    });
    if (color.is_number() && color.get<float>()<=0.f) return;
    if (color.is_array() && std::none_of(color.begin(),color.end(),[](const auto& v){return v.template get<float>()>0.f;})) return;
    if (emission_texture!=Resource::InvalidTextureId) {
        const AppearanceJson image={{"kind","image"},{"resource_id",emission_texture}};
        color={{"kind","multiply"},{"a",image},{"b",color}};
    }
    ::vision::LightDesc desc;
    desc.init(::vision::ParameterSet{::vision::DataWrap{{"type","area"},{"param",::vision::DataWrap::object()}}});
    desc.set_value("inst_id",instance_index);
    desc.set_value("color",vision_json(appearance_slot(color)));
    desc.set_value("scale",1.f);
    desc.set_value("two_sided",two_sided);
    auto light=::vision::dynamic_object_cast<::vision::IAreaLight>(scene.load_light(desc));
    instance.set_emission(light);
}

}  // namespace Corona::Systems::Vision


