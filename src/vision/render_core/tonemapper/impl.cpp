//
// Created by Zero on 2025/4/28.
//

#include "base/sensor/tonemapper.h"
#include "hotfix/hotfix.h"

namespace vision {

class LinearToneMapper : public ToneMapper {
public:
    LinearToneMapper() = default;
    explicit LinearToneMapper(const ToneMapperDesc &desc)
        : ToneMapper(desc) {}
    VS_MAKE_PLUGIN_NAME_FUNC_(linear)
    [[nodiscard]] Float4 apply(const ocarina::Float4 &input) const noexcept override {
        return input;
    }
};

class ACESToneMapper : public ToneMapper {
public:
    ACESToneMapper() = default;
    explicit ACESToneMapper(const ToneMapperDesc &desc)
        : ToneMapper(desc) {}
    VS_MAKE_PLUGIN_NAME_FUNC_(aces)
    [[nodiscard]] Float4 apply(const ocarina::Float4 &x) const noexcept override {
        float a = 2.51f;
        float b = 0.03f;
        float c = 2.43f;
        float d = 0.59f;
        float e = 0.14f;
        return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
    }
};

class ReinhardToneMapper : public ToneMapper {
public:
    ReinhardToneMapper() = default;
    explicit ReinhardToneMapper(const ToneMapperDesc &desc)
        : ToneMapper(desc) {}
    VS_MAKE_PLUGIN_NAME_FUNC_(reinhard)
    [[nodiscard]] Float4 apply(const ocarina::Float4 &input) const noexcept override {
        return input / (input + 1.f);
    }
};

VS_MAKE_BUILTIN_CONSTRUCTOR_FUNC(LinearToneMapper, linear_tone_mapper_constructor)
VS_MAKE_BUILTIN_CONSTRUCTOR_FUNC(ACESToneMapper, aces_tone_mapper_constructor)
VS_MAKE_BUILTIN_CONSTRUCTOR_FUNC(ReinhardToneMapper, reinhard_tone_mapper_constructor)

}// namespace vision

VS_REGISTER_HOTFIX(vision, LinearToneMapper)
VS_REGISTER_HOTFIX(vision, ACESToneMapper)
VS_REGISTER_HOTFIX(vision, ReinhardToneMapper)
