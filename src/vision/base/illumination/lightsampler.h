//
// Created by Zero on 09/09/2022.
//

#pragma once

#include <utility>
#include "dsl/dsl.h"
#include "base/node.h"
#include "core/stl.h"
#include "light.h"
#include "math/warp.h"
#include "base/scattering/interaction.h"
#include "base/using.h"

namespace vision {

struct SampledLight {
    Uint light_index;
    Float PMF;
};

// An already selected light, evaluated at one receiver. Radiance is divided
// by the conditional PDF. The selector PMF belongs to the caller.
struct ConditionalLightSample {
    Float3 direction{make_float3(0.f)};
    Float distance{0.f};
    Float3 radiance{make_float3(0.f)};
    Float pdf{0.f};
    Float3 target{make_float3(0.f)};
    Bool infinite{false};
    Bool delta{false};
};

class Sampler;
class LightManager;

class LightSampler : public Node {
public:
    using Desc = LightSamplerDesc;

protected:
    LightManager *light_manager_{};
    bool env_separate_{false};
    float env_prob_{};

    // One table per renderer. The header is followed by the first flat
    // instance index of each topology, in LightManager::tidy_up order.
    static constexpr uint selection_count = 0u;
    static constexpr uint selection_pmf = 1u;
    static constexpr uint environment_index = 2u;
    static constexpr uint environment_pmf = 3u;
    static constexpr uint topology_bases = 4u;
    GpuBuffer<uint> selection_;
    [[nodiscard]] Uint device_env_index() const noexcept { return selection_.read(environment_index, false); }
    [[nodiscard]] Float device_env_prob() const noexcept { return as<float>(selection_.read(environment_pmf, false)); }

protected:
    [[nodiscard]] virtual SampledLight select_light_(const LightSampleContext &lsc, const Float &u) const noexcept = 0;
    [[nodiscard]] virtual Float PMF_(const LightSampleContext &lsc, const Uint &index) const noexcept = 0;

public:
    LightSampler() = default;
    explicit LightSampler(const LightSamplerDesc &desc);
    void set_light_manager(LightManager *lm) noexcept { light_manager_ = lm; }
    virtual void prepare(GpuBindlessArray &bindless_array, Device &device) noexcept;
    void prepare() noexcept override;
    virtual void update_world_radius(Stream &) noexcept {}
    void update_device_data() const noexcept;
    template<typename... Args>
    void set_mode(Args &&...args) noexcept { lights().set_mode(OC_FORWARD(args)...); }
    [[nodiscard]] float env_prob() const noexcept {
        return (!env_light()) ? 0 : (lights().empty() ? 1 : env_prob_);
    }
    [[nodiscard]] const Environment *env_light() const noexcept;
    [[nodiscard]] Environment *env_light() noexcept;
    [[nodiscard]] uint env_index() const noexcept;
    [[nodiscard]] const TrackedPolymorphic<TLight> &lights() const noexcept;
    [[nodiscard]] TrackedPolymorphic<TLight> &lights() noexcept;
    [[nodiscard]] uint light_num() const noexcept { return lights().size(); }
    [[nodiscard]] uint punctual_light_num() const noexcept { return light_num() - environment_light_num(); }
    [[nodiscard]] uint environment_light_num() const noexcept { return static_cast<int>(bool(env_light())); }
    [[nodiscard]] Uint correct_index(Uint index) const noexcept;
    void add_light(TLight light) noexcept;
    [[nodiscard]] Float PMF(const LightSampleContext &lsc, const Uint &index) const noexcept;
    [[nodiscard]] SampledLight select_light(const LightSampleContext &lsc, Float u) const noexcept;
    [[nodiscard]] LightEval evaluate_hit_wi(const LightSampleContext &p_ref, const Interaction &it,
                                            const SampledWavelengths &swl, LightEvalMode mode = LightEvalMode::All) const noexcept;
    [[nodiscard]] LightEval evaluate_miss_wi(const LightSampleContext &p_ref, const Float3 &wi,
                                             const SampledWavelengths &swl, LightEvalMode mode = LightEvalMode::All) const noexcept;
    // Area points carry an area density. Environment points carry a direction
    // in pos and its solid-angle density in PDF_pos. Neither includes light selection.
    [[nodiscard]] static ConditionalLightSample evaluate_hit_point(const Float3 &receiver, const LightEvalContext &point,
                                                                  const Float3 &emission, const Bool &two_sided) noexcept;
    [[nodiscard]] static ConditionalLightSample evaluate_miss_point(const LightEvalContext &point, const Float3 &emission,
                                                                   float ray_distance) noexcept;
    [[nodiscard]] pair<Uint, Uint> extract_light_id(const Uint &index) const noexcept;
    [[nodiscard]] Uint combine_to_light_index(const Uint &type_id, const Uint &inst_id) const noexcept;
    [[nodiscard]] Uint extract_light_index(const Interaction &it) const noexcept;
    [[nodiscard]] LightSample sample_wi(const SampledLight &sampled_light,
                                        const LightSampleContext &lsc,
                                        const Float2 &u, const SampledWavelengths &swl,
                                        Bool *infinite = nullptr) const noexcept;
    [[nodiscard]] LightSample sample_wi(const LightSampleContext &lsc, TSampler &sampler,
                                        const SampledWavelengths &swl, Bool *infinite = nullptr) const noexcept;
    [[nodiscard]] LightSample evaluate_point(const LightSampleContext &lsc, const LightSurfacePoint &lsp,
                                             const SampledWavelengths &swl, LightEvalMode mode = LightEvalMode::All,
                                             LightEvalContext *area_context = nullptr) const noexcept;
    [[nodiscard]] Float PDF_point(const LightSampleContext &lsc, const LightSurfacePoint &lsp,
                                  const Float &pdf_wi, const LightEvalContext *area_context = nullptr) const noexcept;
    [[nodiscard]] LightSurfacePoint sample_only(const LightSampleContext &lsc, TSampler &sampler) const noexcept;
    void dispatch_light(const Uint &id, const std::function<void(const Light *)> &func) const noexcept;
    void dispatch_light(const Uint &type_id, const Uint &inst_id, const std::function<void(const Light *)> &func) const noexcept;
    void dispatch_environment(const std::function<void(const Environment *)> &func) const noexcept;
    template<typename Func>
    void for_each(Func &&func) noexcept {
        if constexpr (std::invocable<Func, TLight>) {
            for (TLight light : lights()) {
                func(light);
            }
        } else {
            uint i = 0u;
            for (TLight light : lights()) {
                func(light, i++);
            }
        }
    }

    template<typename Func>
    void for_each(Func &&func) const noexcept {
        if constexpr (std::invocable<Func, SP<const Light>>) {
            for (const TLight &light : lights()) {
                func(light);
            }
        } else {
            uint i = 0u;
            for (const TLight &light : lights()) {
                func(light, i++);
            }
        }
    }
};

using TLightSampler = TObject<LightSampler>;

}// namespace vision
