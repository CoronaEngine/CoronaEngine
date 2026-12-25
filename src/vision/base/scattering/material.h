//
// Created by Zero on 09/09/2022.
//

#pragma once

#include <utility>
#include "base/node.h"
#include "core/stl.h"
#include "base/scattering/lobe.h"
#include "base/shader_graph/shader_graph.h"
#include "base/using.h"

namespace vision {

class ParamSchema;
class PreparedMaterialEvaluator;

class MaterialLut {
private:
    struct LutKey {
        string name;
        const GpuBindlessArray *bindless_array{};

        [[nodiscard]] friend bool operator<(const LutKey &lhs,
                                            const LutKey &rhs) noexcept {
            if (lhs.name != rhs.name) {
                return lhs.name < rhs.name;
            }
            return lhs.bindless_array < rhs.bindless_array;
        }
    };

    std::map<LutKey, RegistrableTexture3D> lut_map_;
    OC_MAKE_INSTANCE_CONSTRUCTOR(MaterialLut, s_material_lut)

public:
    OC_MAKE_INSTANCE_FUNC_DECL(MaterialLut)
    void load_lut(const string &name, uint2 res, PixelStorage storage, const void *data) noexcept {
        load_lut(name, make_uint3(res, 1u), storage, data);
    }
    void load_lut(const string &name, uint2 res, PixelStorage storage, const void *data,
                  GpuBindlessArray &bindless_array, Device &device) noexcept {
        load_lut(name, make_uint3(res, 1u), storage, data, bindless_array, device);
    }
    void load_lut(const string &name, uint3 res, PixelStorage storage, const void *data) noexcept;
    void load_lut(const string &name, uint3 res, PixelStorage storage, const void *data,
                  GpuBindlessArray &bindless_array, Device &device) noexcept;
    void unload_lut(const string &name) noexcept;
    // Called while retiring a scene GPU resource, before its bindless array dies.
    static void release_scene_luts(const GpuBindlessArray &bindless_array) noexcept;
    template<typename... Args>
    [[nodiscard]] float_array sample(const string &name, Args &&...args) const noexcept {
        return get_lut(name).sample(OC_FORWARD(args)...);
    }
    [[nodiscard]] const RegistrableTexture3D &get_lut(const string &name) const noexcept;
    [[nodiscard]] const GpuBindlessArray &bindless_array(const string &name) const noexcept;
    [[nodiscard]] const EncodedData<uint> &get_index(const string &name) const noexcept;
};

class MaterialEvaluator : public PolyEvaluator<Lobe> {
public:
    using Super = PolyEvaluator<Lobe>;

protected:
    PartialDerivative<Float3> shading_frame_;
    Float3 ng_;
    const SampledWavelengths *swl_{};

protected:
    [[nodiscard]] ScatterEval evaluate_local(const Float3 &wo, const Float3 &wi,
                                             MaterialEvalMode mode,
                                             const Uint &flag,
                                             TransportMode tm) const noexcept;
    [[nodiscard]] BSDFSample sample_local(const Float3 &wo, const Uint &flag,
                                          TSampler &sampler,
                                          TransportMode tm) const noexcept;
    [[nodiscard]] BSDFSample sample_delta_local(const Float3 &wo,
                                                TSampler &sampler) const noexcept;

public:
    explicit MaterialEvaluator(const Interaction &it, const SampledWavelengths &swl)
        : shading_frame_(it.shading), ng_(it.ng), swl_(&swl) {}
    OC_MAKE_MEMBER_GETTER_SETTER(shading_frame, &)
    void regularize() noexcept;
    void mollify() noexcept;
    void update_frame(ShadingFrame shading_frame) noexcept;
    [[nodiscard]] SampledSpectrum albedo(const Float3 &world_wo) const noexcept;
    // Diffuse/specular signal split helpers (for denoiser channel separation).
    // specular_fraction: luminance fraction of the BRDF response (at wi) carried by
    // glossy/specular lobes, in [0,1]; used to proportionally route direct lighting.
    // albedo_split: diffuse vs specular hemispherical reflectance, used as demod guides.
    [[nodiscard]] Float specular_fraction(const Float3 &world_wo, const Float3 &world_wi) const noexcept;
    [[nodiscard]] Float3 specular_fraction_rgb(const Float3 &world_wo, const Float3 &world_wi) const noexcept;
    // Guide-only sampling: select from the requested class without changing the estimator's sampling path.
    [[nodiscard]] BSDFSample sample_lobe(const Float3 &world_wo, TSampler &sampler, bool specular) const noexcept;
    void albedo_split(const Float3 &world_wo, SampledSpectrum &diffuse, SampledSpectrum &specular) const noexcept;
    void denoiser_factors(const Float3 &world_wo, SampledSpectrum &diffuse, SampledSpectrum &specular) const noexcept;
    void reuse_material(SampledSpectrum &diffuse, SampledSpectrum &specular,
                        Float2 &roughness) const noexcept;
    [[nodiscard]] Bool supports_stable_reflection(const Float3 &world_wo) const noexcept;
    [[nodiscard]] StableLobes eval_stable_lobes(const Float3 &world_wo) const noexcept;
    [[nodiscard]] Bool splittable() const noexcept;
    [[nodiscard]] optional<Bool> is_dispersive() const noexcept;
    [[nodiscard]] ScatterEval evaluate(const Float3 &world_wo, const Float3 &world_wi,
                                       MaterialEvalMode mode = All,
                                       const Uint &flag = BxDFFlag::All,
                                       TransportMode tm = Radiance) const noexcept;
    // A scoped view bound to this outgoing direction and current material
    // state. Prepare after frame/roughness changes and consume inside the
    // callback; the view must not outlive this evaluator or its DSL scope.
    void with_prepared_evaluation(const Float3 &world_wo,
                                   const std::function<void(const PreparedMaterialEvaluator &)> &consume,
                                   MaterialEvalMode mode = All,
                                   const Uint &flag = BxDFFlag::All,
                                   TransportMode tm = Radiance) const noexcept;
    [[nodiscard]] BSDFSample sample_delta(const Float3 &world_wo, TSampler &sampler) const noexcept;
    [[nodiscard]] BSDFSample sample(const Float3 &world_wo, TSampler &sampler,
                                    const Uint &flag = BxDFFlag::All,
                                    TransportMode tm = Radiance) const noexcept;
    [[nodiscard]] Uint flag() const noexcept;
    [[nodiscard]] Float diffuse_factor() const noexcept;
};

class ShapeGroup;

struct PrecomputedLobeTable {
    string name;
    const Type *type{nullptr};
    vector<float> data;
    double elapsed_time{};
    uint3 res{};
    [[nodiscard]] string to_string() const noexcept;
};

#define VS_MAKE_MATERIAL_EVALUATOR(Lobe)                                                  \
    void _build_evaluator(Material::Evaluator &evaluator, const Interaction &it,          \
                          const SampledWavelengths &swl) const noexcept override {        \
        auto lobe = ocarina::dynamic_unique_pointer_cast<Lobe>(create_lobe_set(it, swl)); \
        evaluator.set_shading_frame(it.shading);                                          \
        evaluator.link(std::move(lobe));                                                  \
    }

class Material : public Node, public Encodable, public ShaderGraph {
public:
    using Evaluator = MaterialEvaluator;
    virtual void _build_evaluator(Evaluator &evaluator, const Interaction &it,
                                  const SampledWavelengths &swl) const noexcept = 0;
    [[nodiscard]] virtual UP<Lobe> create_lobe_set(const Interaction &it,
                                                   const SampledWavelengths &swl) const noexcept = 0;

public:
    using Desc = MaterialDesc;
    static constexpr auto precompute_sample_num = 2 << 20;

    struct Parameters {
        bool alpha_masked{false};
        float alpha_cutoff{.5f};
        optional<bool> has_base_texture;
        string workflow;
        optional<float> glossiness_factor;
        // An explicit null uses GI's inferred value but counts as authored for material deduplication.
        bool base_texture_specified{false};
        bool glossiness_factor_specified{false};
        // Older exports encode scaled textures as inline Multiply nodes.
        bool color_inline_multiply{false};
        bool spec_tint_inline_multiply{false};
        bool roughness_weight_inline_multiply{false};

        [[nodiscard]] uint64_t hash() const noexcept {
            return hash64(alpha_masked, alpha_cutoff, base_texture_specified, has_base_texture.value_or(false),
                          workflow, glossiness_factor_specified, glossiness_factor.value_or(0.f));
        }
    };

protected:
    uint index_{InvalidUI32};
    Parameters parameters_;
    VS_MAKE_SLOT(normal);
    /// use for integral albedo
    static uint exp_of_two_;

protected:
    static constexpr uint stride = sizeof(ShaderNodeSlot);

    static TSampler &get_sampler() noexcept;

    template<typename TLobe, size_t N = 1>
    [[nodiscard]] PrecomputedLobeTable precompute_lobe(uint3 res) const noexcept {
        Device &device = Global::instance().device();
        Stream stream = device.create_stream();
        TSampler &sampler = get_sampler();

        using data_type = basic_t<float, N>;

        GpuBuffer<data_type> buffer = device.create_buffer<data_type>(res.x * res.y * res.z);

        // Vision dispatches a 2D extent. Supply Z explicitly and store slices in row-major order.
        const uint layer_size = res.x * res.y;
        Kernel kernel = [&](Uint sample_num, Uint layer) {
            sampler->load_data();
            sampler->set_seed(dispatch_idx().xy(), 0, 0);
            SampledWavelengths swl = spectrum()->sample_wavelength(sampler);
            Uint3 coord = dispatch_idx();
            coord.z = layer;
            Float3 ratio = make_float3(coord) / make_float3(res.x - 1u, res.y - 1u, std::max(1u, res.z - 1u));
            Uint index = layer * layer_size + dispatch_id();
            UP<TLobe> lobe = TLobe::create_for_precompute(swl);
            SampledSpectrum result = lobe->precompute_with_radio(ratio, sampler, sample_num);
            if constexpr (N == 1) {
                buffer.write(index, result[0]);
            } else {
                buffer.write(index, result.values().as_vec<N>());
            }
        };

        PrecomputedLobeTable ret;
        ret.name = TLobe::name;
        ret.type = Type::of<data_type>();
        ret.data.resize(buffer.size() * ret.type->dimension());
        ret.res = res;
        Clock clk;
        clk.start();
        OC_INFO_FORMAT("start precompute albedo of {}", ret.name);
        auto shader = device.compile(kernel);
        for (uint layer = 0; layer < res.z; ++layer) {
            stream << shader(precompute_sample_num, layer).dispatch(make_uint2(res.x, res.y)) << ocarina::commit();
        }
        stream << buffer.download(ret.data.data())
               << ocarina::gpu::retrieve_prints()
               << synchronize() << ocarina::commit();
        clk.end();
        ret.elapsed_time = clk.elapse_s();
        OC_INFO_FORMAT("precompute albedo of {} took {:.3f} s", ret.name, ret.elapsed_time);

        return ret;
    }

public:
    Material() = default;
    OC_MAKE_MEMBER_GETTER(parameters, &)
    explicit Material(const MaterialDesc &desc);
    [[nodiscard]] static SP<Material> create_root(const Desc &desc) noexcept;
    OC_MAKE_MEMBER_GETTER_SETTER(index, )
    [[nodiscard]] virtual bool is_dispersive() const noexcept { return false; }
    void initialize_(const vision::NodeDesc &node_desc) noexcept override;
    void initialize_root(const Desc &desc) noexcept;
    void initialize_attached(const SP<ShaderGraph> &graph, const Desc &desc) noexcept;
    virtual void initialize_slots(const Desc &desc) noexcept;
    ///#region encodable
    [[nodiscard]] uint compacted_size() const noexcept override;
    [[nodiscard]] bool has_device_value() const noexcept override;
    void after_decode() const noexcept override;
    void invalidate() const noexcept override;
    void encode(RegistrableManaged<buffer_ty> &data) const noexcept override;
    void decode(const DataAccessor *da) const noexcept override;
    void decode(const DynamicArray<ocarina::buffer_ty> &array) const noexcept override;
    [[nodiscard]] uint alignment() const noexcept override;
    [[nodiscard]] uint cal_offset(ocarina::uint prev_size) const noexcept override;
    ///#endregion

    ///#region Change tracking
    void reset_status() noexcept override;
    bool has_changed() noexcept override;
    ///#endregion

protected:
    void validate_params(const Desc &desc, const ParamSchema &schema) const noexcept;
    [[nodiscard]] uint64_t compute_topology_hash() const noexcept override;
    [[nodiscard]] uint64_t compute_hash() const noexcept override;
    virtual ShadingFrame compute_shading_frame(const Interaction &it,
                                               const SampledWavelengths &swl) const noexcept;
    [[nodiscard]] SampledSpectrum integral_albedo(const Float3 &wo, const Lobe *lobe_set) const noexcept;

public:
    // GI endpoint payload needs the authored normal before view-side clamping.
    [[nodiscard]] Float3 gi_unoriented_shading_normal(const Interaction &it,
                                                      const SampledWavelengths &swl) const noexcept;
    [[nodiscard]] Float3 shading_normal(const Interaction &it,
                                       const SampledWavelengths &swl) const noexcept {
        return compute_shading_frame(it, swl).normal();
    }
    [[nodiscard]] static Uint combine_flag(const Float3 &wo, const Float3 &wi,
                                           Uint flag) noexcept;
    [[nodiscard]] Evaluator create_evaluator(const Interaction &it,
                                             const SampledWavelengths &swl) const noexcept;
    void build_evaluator(Evaluator &evaluator, const Interaction &it,
                         const SampledWavelengths &swl) const noexcept;
    [[nodiscard]] virtual vector<PrecomputedLobeTable> precompute() const noexcept;
    [[nodiscard]] virtual bool enable_delta() const noexcept { return true; }
};
}// namespace vision
