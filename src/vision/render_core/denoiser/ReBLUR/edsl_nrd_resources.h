#pragma once
#include "edsl_nrd_params.h"

namespace vision::reblur::edsl {
enum class Format { R8Unorm, RG8Unorm, R16Float, R16Uint, R32Float, R32Uint, RGBA16Float, RGB10A2Unorm };
template<Format F> inline constexpr uint pixel_bytes =
    F == Format::R8Unorm ? 1u :
    (F == Format::RG8Unorm || F == Format::R16Float || F == Format::R16Uint) ? 2u :
    F == Format::RGBA16Float ? 8u : 4u;

// Native image formats use the same GPU format conversion and texture units
// as the HLSL oracle. No software half or UNORM rounding is inserted.
template<typename T, Format F> class Image {
    Texture2DVar texture_;
    Uint2 size_;
    static constexpr bool integer = F == Format::R16Uint || F == Format::R32Uint;
    [[nodiscard]] static Var<T> narrow(const Float4 &value) {
        if constexpr (std::is_same_v<T, float>) return value.x;
        else if constexpr (std::is_same_v<T, float2>) return value.xy();
        else return value;
    }
    [[nodiscard]] Int2 clamped(const Int2 &pixel) const {
        return clamp(pixel, make_int2(0), make_int2(size_) - 1);
    }
public:
    explicit Image(const Var<ImageDesc> &descriptor)
        : texture_(descriptor.texture.expression()), size_(descriptor.size) {}
    [[nodiscard]] Uint2 size() const { return size_; }
    [[nodiscard]] Bool contains(const Int2 &pixel) const {
        return all(pixel >= 0) && all(pixel < make_int2(size_));
    }
    [[nodiscard]] Var<T> read_in_bounds(const Int2 &pixel) const {
        return texture_.read<T>(pixel);
    }
    [[nodiscard]] Var<T> read(const Int2 &pixel) const {
        // Never issue an out-of-range load, even if the result is discarded.
        return select(contains(pixel), read_in_bounds(clamped(pixel)), Var<T>{T{}});
    }
    [[nodiscard]] Var<T> nearest(const Int2 &pixel) const {
        return read_in_bounds(clamped(pixel));
    }
    void write_in_bounds(const Int2 &pixel, const Var<T> &value) const {
        texture_.write(pixel, value);
    }
    void write(const Int2 &pixel, const Var<T> &value) const {
        $if(contains(pixel)) { write_in_bounds(pixel, value); }
    }
    [[nodiscard]] Var<T> sample(const Float2 &uv, bool linear = true) const {
        if constexpr (integer) {
            return nearest(make_int2(floor(uv * make_float2(size_))));
        } else {
            return narrow(texture_.sample(uv, linear ? ocarina::TextureSampler::LinearClamp
                                                     : ocarina::TextureSampler::PointClamp));
        }
    }

    // TemporalAccumulation uses the default linear sampler. Keep its footprint
    // inside the image so mirrored addressing cannot change the history taps.
    [[nodiscard]] Var<T> sample_accumulation_history(const Float2 &uv) const requires(!integer) {
        Float2 edge = .5f / make_float2(size_);
        Float2 coords = clamp(uv, edge, 1.f - edge);
        return narrow(texture_.sample(4u, coords).as_vec4());
    }

    [[nodiscard]] Uint4 gather_uint(const Float2 &uv) const requires(integer) {
        return texture_.gather<0, uint4>(uv);
    }

    template<uint Component = 0>
    [[nodiscard]] Float4 gather(const Float2 &uv) const {
        static_assert(Component == 0u || Component == 2u);
        if constexpr (integer) return make_float4(gather_uint(uv));
        else return texture_.gather<Component>(uv);
    }
};
}
