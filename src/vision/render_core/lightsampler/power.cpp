//
// Created by Zero on 28/10/2022.
//

#include "base/illumination/lightsampler.h"
#include "base/alias_table.h"
#include "base/mgr/pipeline.h"
#include "base/sampler.h"
#include <numeric>

namespace vision {
class PowerLightSampler : public LightSampler {
private:
    SP<AliasTable> alias_table_{};

protected:
    [[nodiscard]] Float PMF_(const LightSampleContext &lsc, const Uint &index) const noexcept override {
        return alias_table_->func_at(index);
    }

public:
    PowerLightSampler() =default;
    explicit PowerLightSampler(const LightSamplerDesc &desc)
        : LightSampler(desc) {}
    VS_MAKE_PLUGIN_NAME_FUNC
    [[nodiscard]] SampledLight select_light_(const LightSampleContext &lsc, const Float &u) const noexcept override {
        SampledLight ret;
        ret.light_index = alias_table_->sample_discrete(u, nullptr, nullptr);
        ret.PMF = PMF_(lsc, ret.light_index);
        return ret;
    }

    void build_distribution() noexcept {
        vector<float> weights;
        lights().for_each_instance([&](TLight light) {
            const bool separate = env_separate_ && light->match(LightType::Infinite);
            weights.push_back(separate ? 0.f : luminance(light->power()));
        });
        // Store the PMF itself. AliasTable::PMF would bake the host integral
        // into this sampler's kernel even when its buffers stay in place.
        const double sum = std::reduce(weights.begin(), weights.end(), 0.0);
        if (sum > 0.) {
            for (auto &weight : weights) weight = static_cast<float>(weight / sum);
        }
        alias_table_->build(std::move(weights));
    }

    void prepare_alias_table() noexcept {
        if (!alias_table_) alias_table_ = renderer().create_alias_table();
        alias_table_->allocate(lights().size());
        build_distribution();
        alias_table_->upload_immediately();
    }

    void update_world_radius(Stream &stream) noexcept override {
        if (!alias_table_ || env_separate_) return;
        build_distribution();
        alias_table_->upload(stream);
    }

    void prepare(GpuBindlessArray &bindless_array, Device &device) noexcept override {
        LightSampler::prepare(bindless_array, device);
        prepare_alias_table();
    }

    void prepare() noexcept override {
        LightSampler::prepare();
        prepare_alias_table();
    }
};
}// namespace vision

VS_MAKE_CLASS_CREATOR(vision::PowerLightSampler)
