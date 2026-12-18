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
    [[nodiscard]] Int2 gather_origin(const Float2 &uv) const {
        return make_int2(floor(uv * make_float2(size_) - .5f));
    }
public:
    explicit Image(const Var<ImageDesc> &descriptor)
        : texture_(descriptor.texture.expression()), size_(descriptor.size) {}
    [[nodiscard]] Uint2 size() const { return size_; }
    [[nodiscard]] Bool contains(const Int2 &pixel) const {
        return all(pixel >= 0) && all(pixel < make_int2(size_));
    }
    [[nodiscard]] Var<T> read_in_bounds(const Int2 &pixel) const {
        return texture_.read_native<T>(pixel);
    }
    [[nodiscard]] Var<T> read(const Int2 &pixel) const {
        // Never issue an out-of-range load, even if the result is discarded.
        return select(contains(pixel), read_in_bounds(clamped(pixel)), Var<T>{T{}});
    }
    [[nodiscard]] Var<T> nearest(const Int2 &pixel) const {
        return read_in_bounds(clamped(pixel));
    }
    void write_in_bounds(const Int2 &pixel, const Var<T> &value) const {
        texture_.write_native(pixel, value);
    }
    void write(const Int2 &pixel, const Var<T> &value) const {
        $if(contains(pixel)) { write_in_bounds(pixel, value); }
    }
    [[nodiscard]] Var<T> sample(const Float2 &uv, bool linear = true) const {
        if constexpr (!integer) {
            if (linear) {
                // The hardware sampler repeats. Clamp to texel centers so its
                // bilinear footprint never crosses the opposite edge.
                Float2 edge = .5f / make_float2(size_);
                Float2 coords = clamp(uv, edge, 1.f - edge);
                return narrow(texture_.sample(4u, coords).as_vec4());
            }
        }
        return nearest(make_int2(floor(uv * make_float2(size_))));
    }

    // HLSL Gather order is bottom-left, bottom-right, top-right, top-left.
    // Use typed loads so uint32 indices do not round through float.
    [[nodiscard]] Uint4 gather_uint(const Float2 &uv) const requires(integer) {
        Int2 p = gather_origin(uv);
        return make_uint4(nearest(p + make_int2(0, 1)), nearest(p + make_int2(1)),
                          nearest(p + make_int2(1, 0)), nearest(p));
    }
    [[nodiscard]] Float4 gather(const Float2 &uv, uint component = 0u) const {
        if constexpr (integer) {
            return make_float4(gather_uint(uv));
        } else {
            Int2 p = gather_origin(uv);
            auto load = [&](const Int2 &q) -> Float {
                Float4 value = texture_.read_native<float4>(clamped(q));
                return value[component];
            };
            return make_float4(load(p + make_int2(0, 1)), load(p + make_int2(1)),
                               load(p + make_int2(1, 0)), load(p));
        }
    }
    template<uint Component>
    [[nodiscard]] Float4 gather(const Float2 &uv) const {
        static_assert(Component == 0u || Component == 2u);
        return gather(uv, Component);
    }
};
}
