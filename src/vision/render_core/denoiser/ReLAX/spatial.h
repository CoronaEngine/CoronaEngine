#pragma once

#include "dsl/dsl.h"
#include "dsl/types/field2d.h"

namespace vision::relax {
using namespace ocarina;
struct Spatial {
    float4 normal_roughness{};
    float depth{};
    uint miss_present{}; // Only meaningful for zero-depth samples (sky or empty).
};
}

OC_STRUCT(vision::relax, Spatial, normal_roughness, depth, miss_present) {
    // Reprojection tests the original bit pattern, including signed zero.
    [[nodiscard]] Bool missing() const { return as<uint>(depth) == 0u; }
    [[nodiscard]] Bool has_depth() const { return as<uint>(depth) != 0u; }
};

template<>
struct ocarina::FieldCodec<vision::relax::Spatial> {
    using storage_type = uint2;
    using Sample = vision::relax::SpatialVar;

    static Uint2 encode_miss(const Uint &present) { return make_uint2(present, 0u); }

    // The prefix already separates hits from misses and needs the same quantized
    // normal for receiver history. Compute its code only once.
    static Uint pack_normal(const Float4 &nr) {
        // Use the NRD input basis before octahedral quantization. Reflecting
        // after quantization would move the normal by up to one grid cell.
        Float3 n = make_float3(nr.xy(), -nr.z);
        Float2 xy = n.xy() / max(1e-8f, abs(n.x) + abs(n.y) + abs(n.z));
        Float2 flip = make_float2(select(xy.x >= 0.f, 1.f, -1.f), select(xy.y >= 0.f, 1.f, -1.f));
        xy = select(n.z < 0.f, (1.f - abs(xy.yx())) * flip, xy);
        Uint2 uv = make_uint2(round(xy * 511.5f + 511.5f));
        Uint code = uv.x | (uv.y << 10u) | (cast<uint>(round(saturate(nr.w) * 1023.f)) << 20u);
        return code;
    }

    static Uint2 encode(const Uint &code, const Float &depth) {
        return make_uint2(code, as<uint>(depth));
    }

    static Uint2 encode(const Sample &sample) {
        Uint code = select(sample->missing(), sample.miss_present, pack_normal(sample.normal_roughness));
        return encode(code, sample.depth);
    }

    static Float4 unpack_normal(const Uint4 &attributes) {
        Uint code = attributes.w;
        Float2 xy = make_float2(make_uint2(code & 1023u, (code >> 10u) & 1023u)) * (1.f / 511.5f) - 1.f;
        Float z = 1.f - abs(xy.x) - abs(xy.y);
        Float t = max(-z, 0.f);
        xy += make_float2(select(xy.x >= 0.f, -t, t), select(xy.y >= 0.f, -t, t));
        Float3 n = make_float3(xy, -z);
        return make_float4(n * rsqrt(max(dot(n, n), 1e-20f)), cast<float>(code >> 20u) * (1.f / 1023.f));
    }

    // Keep only the texel in the recording proxy. A depth test must not emit
    // any octahedral decode, especially on the early-out path.
    class View {
        Uint2 bits_;
    public:
        View() = default;
        explicit View(Uint2 bits) : bits_(std::move(bits)) {}
        [[nodiscard]] auto depth() const { return as<float>(bits_.y); }
        [[nodiscard]] auto has_depth() const { return bits_.y != 0u; }
        [[nodiscard]] auto missing() const { return bits_.y == 0u; }
        [[nodiscard]] auto miss_present() const { return bits_.x != 0u; }
        [[nodiscard]] Float4 normal_roughness() const {
            return unpack_normal(make_uint4(0u, 0u, 0u, bits_.x));
        }
    };

    static View decode_view(Uint2 bits) { return View{std::move(bits)}; }

    static Sample decode(const Uint2 &bits) {
        auto view = decode_view(bits);
        Sample sample;
        sample.depth = view.depth();
        sample.miss_present = cast<uint>(view.miss_present());
        sample.normal_roughness = view.normal_roughness();
        return sample;
    }
};

namespace vision::relax {
using SpatialSample = FieldCodec<Spatial>::View;

class SpatialReader {
    using Codec = FieldCodec<Spatial>;
    TextureField2DView<Codec::storage_type> field_;
    const Uint2 &size_;

public:
    SpatialReader(Texture2DVar &texture, const Uint2 &size)
        : field_(field2d_view<Codec::storage_type>(texture)), size_(size) {}
    [[nodiscard]] SpatialSample read(const Int2 &pixel) const {
        // Match pixel_index at the image border, including the clamping tile halo.
        Int2 xy = clamp(pixel, make_int2(0), make_int2(size_) - 1);
        return Codec::decode_view(field_.read(xy));
    }
};

// NRD keeps previous normals and roughness in RGBA8_UNORM.
inline Uint pack_previous_normal(const Float4 &nr) {
    Uint4 v = make_uint4(round(saturate(make_float4(nr.xyz() * .5f + .5f, nr.w)) * 255.f));
    return v.x | (v.y << 8u) | (v.z << 16u) | (v.w << 24u);
}

// Empty receivers use the first word for the sky occupancy flag.
inline void write_spatial_miss(Texture2DVar &texture, const Bool &present) {
    using Codec = FieldCodec<Spatial>;
    Uint2 encoded = Codec::encode_miss(cast<uint>(present));
    field2d_view<Codec::storage_type>(texture).write(make_int2(dispatch_idx().xy()), encoded);
}

// The prefix has a 9-bit branch and reserves bits 5..15 in the guide
// flags. Keep both identifiers and the signed FP16 depth delta lossless.
inline Uint4 write_spatial(Texture2DVar &texture, const Uint4 &id,
                          const Float4 &normal_roughness, const Float &depth) {
    using Codec = FieldCodec<Spatial>;
    Uint code = Codec::pack_normal(normal_roughness);
    Uint4 attributes = make_uint4(id.x, id.y, id.w | (id.z << 5u), code);
    Uint2 encoded = Codec::encode(attributes.w, depth);
    field2d_view<Codec::storage_type>(texture).write(make_int2(dispatch_idx().xy()), encoded);
    attributes.w = pack_previous_normal(Codec::unpack_normal(attributes));
    return attributes;
}
}
