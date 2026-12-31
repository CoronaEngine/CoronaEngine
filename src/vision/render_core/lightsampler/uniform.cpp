//
// Created by Zero on 09/09/2022.
//

#include "base/illumination/lightsampler.h"
#include "base/mgr/pipeline.h"
#include "base/sampler.h"

namespace vision {
class UniformLightSampler : public LightSampler {
protected:
    [[nodiscard]] Float PMF_(const LightSampleContext &lsc, const Uint &index) const noexcept override {
        return as<float>(selection_.read(selection_pmf, false));
    }

public:
    UniformLightSampler() = default;
    explicit UniformLightSampler(const LightSamplerDesc &desc) : LightSampler(desc) {}
    VS_MAKE_PLUGIN_NAME_FUNC
    [[nodiscard]] SampledLight select_light_(const LightSampleContext &lsc, const Float &u) const noexcept override {
        SampledLight ret;
        const Float count = cast<float>(selection_.read(selection_count, false));
        ret.light_index = min(u * count, count - 1.f);
        ret.light_index = correct_index(ret.light_index);
        ret.PMF = PMF_(lsc, ret.light_index);
        return ret;
    }
};
}// namespace vision

VS_MAKE_CLASS_CREATOR(vision::UniformLightSampler)
