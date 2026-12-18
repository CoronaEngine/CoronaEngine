//
// Created by Zero on 28/10/2022.
//

#include "base/illumination/lightsampler.h"
#include "base/alias_table.h"
#include "base/mgr/pipeline.h"
#include "base/sampler.h"

namespace vision {
class PowerLightSampler : public LightSampler {
private:
    SP<AliasTable> alias_table_{};

protected:
    [[nodiscard]] Float PMF_(const LightSampleContext &lsc, const Uint &index) const noexcept override {
        return alias_table_->PMF(index);
    }

public:
    PowerLightSampler() =default;
    explicit PowerLightSampler(const LightSamplerDesc &desc)
        : LightSampler(desc) {}
    VS_MAKE_PLUGIN_NAME_FUNC
    VS_HOTFIX_MAKE_RESTORE(LightSampler, alias_table_)
    [[nodiscard]] SampledLight select_light_(const LightSampleContext &lsc, const Float &u) const noexcept override {
        SampledLight ret;
        ret.light_index = alias_table_->sample_discrete(u, nullptr, nullptr);
        ret.PMF = PMF_(lsc, ret.light_index);
        return ret;
    }

    void prepare_alias_table() noexcept {
        if (!alias_table_) {
            alias_table_ = renderer().create_alias_table();
        }
        vector<float> weights;
        if (env_separate_) {
            lights().for_each_instance([&](TLight light) {
                float weight = 0;
                if (!light->match(LightType::Infinite)) {
                    weight = luminance(light->power());
                }
                weights.push_back(weight);
            });
        } else {
            lights().for_each_instance([&](TLight light) {
                weights.push_back(luminance(light->power()));
            });
        }
        alias_table_->allocate(weights.size());
        alias_table_->build(std::move(weights));
        alias_table_->upload_immediately();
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

VS_MAKE_CLASS_CREATOR_HOTFIX(vision, PowerLightSampler)
