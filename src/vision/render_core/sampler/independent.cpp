//
// Created by Zero on 09/09/2022.
//

#include "base/sampler.h"
#include "gpu_runtime/runtime.h"
#include "base/mgr/pipeline.h"
#include "math/util.h"

namespace vision {
using namespace ocarina;

class IndependentSampler : public Sampler {
private:
    optional<Uint> state_{};
    uint seed_{};

public:
    IndependentSampler() = default;
    explicit IndependentSampler(const SamplerDesc &desc) : Sampler(desc), seed_(desc["seed"].as_uint(0u)) {}
    VS_HOTFIX_MAKE_RESTORE(Sampler, state_, seed_)
    void load_data() noexcept override {
        state_.emplace(Uint{0u});
    }
    void set_seed(const Uint2 &pixel, const Uint &sample_index, const Uint &dim) noexcept override {
        Uint index = sample_index;
        if (seed_ != 0u) index += seed_;
        const char *native = std::getenv("VISION_RESTIR_GI_NATIVE_ALIGNED_LAMBERT");
        const char *multibounce = std::getenv("VISION_RESTIR_GI_MULTIBOUNCE_BENCH");
        const char *offset = std::getenv("VISION_BENCH_SAMPLE_OFFSET");
        if (native && native[0] == '1' && multibounce && multibounce[0] == '1' && offset)
            index += uint(std::strtoul(offset, nullptr, 10));
        Uint state = tea<D>(tea<D>(pixel.x, pixel.y), tea<D>(index, dim));
        try_load_data();
        state_ = state;
    }
    void temporary(const ocarina::function<void(Sampler *)> &func) noexcept override {
        try_load_data();
        Uint temp_state = *state_;
        func(this);
        *state_ = temp_state;
    }
    [[nodiscard]] bool is_valid() const noexcept override {
        return state_ && state_->is_valid();
    }
    VS_MAKE_PLUGIN_NAME_FUNC
    [[nodiscard]] Float next_1d() noexcept override {
        Float ret = lcg<D>(*state_);
        return ret;
    }
};

}// namespace vision

VS_MAKE_CLASS_CREATOR_HOTFIX(vision, IndependentSampler)
