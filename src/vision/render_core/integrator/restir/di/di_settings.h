#pragma once

#include "../common.h"

namespace vision {

class DISettings final : public ReSTIR {
private:
    uint M_light_;
    uint M_bsdf_;
    bool pairwise_;
    uint max_recursion_;
    bool stable_planes_enabled_;

public:
    DISettings(IntegratorPtr integrator, const ParameterSet &desc)
        : ReSTIR(integrator, desc),
          M_light_(desc["M_light"].as_uint(1u)),
          M_bsdf_(desc["M_bsdf"].as_uint(1u)),
          pairwise_(desc["pairwise"].as_bool(true)),
          max_recursion_(desc["max_recursion"].as_uint(5u)),
          stable_planes_enabled_(desc["stable_planes"].as_bool(true)) {
        // Preserve the native DI reuse cap for scenes without an explicit limit.
        temporal_.limit = desc["temporal"]["history_limit"].as_uint(20u);
    }

    OC_MAKE_MEMBER_GETTER(M_light, )
    OC_MAKE_MEMBER_GETTER(M_bsdf, )
    OC_MAKE_MEMBER_GETTER(pairwise, )
    OC_MAKE_MEMBER_GETTER(max_recursion, )
    [[nodiscard]] bool temporal_enabled() const noexcept { return temporal_.open; }
    [[nodiscard]] uint history_limit() const noexcept { return temporal_.limit; }
    [[nodiscard]] bool spatial_enabled() const noexcept { return spatial_.open; }
    [[nodiscard]] uint spatial_samples() const noexcept { return std::max(1u, spatial_.sample_num); }
    [[nodiscard]] float spatial_radius() const noexcept { return spatial_.sampling_radius; }
    OC_MAKE_MEMBER_GETTER(stable_planes_enabled, )
    void set_stable_planes_enabled(bool enabled) noexcept { stable_planes_enabled_ = enabled; }
    [[nodiscard]] float factor() const noexcept { return open_ ? factor_ : 0.f; }

    [[nodiscard]] DataWrap settings() const {
        auto result = ReSTIR::settings();
        result.update(DataWrap{{"M_light", M_light_}, {"M_bsdf", M_bsdf_},
                               {"max_recursion", max_recursion_}, {"pairwise", pairwise_}});
        return result;
    }

    void set_settings(const DataWrap &settings) {
        ReSTIR::set_settings(settings);
        M_light_ = settings["M_light"].get<uint>();
        M_bsdf_ = settings["M_bsdf"].get<uint>();
        max_recursion_ = settings["max_recursion"].get<uint>();
        pairwise_ = settings["pairwise"].get<bool>();
    }

};

}// namespace vision
