#pragma once
#include "render_core/denoiser/filter_weights.h"
#include "dsl/dsl.h"
#include "filter.h"

namespace vision::relax {
using namespace ocarina;

inline Float4 catrom_weights(const Float &f) {
    return make_float4(f * (f * (-.5f * f + 1.f) - .5f),
                       f * f * (1.5f * f - 2.5f) + 1.f,
                       f * (f * (-1.5f * f + 2.f) + .5f),
                       f * f * (.5f * f - .5f));
}

// Two words store RGBA16F. The scalar storage intrinsics use native
// binary16 conversions and keep interpolation and moments in FP32.
inline Uint2 encode_fp16(const Float4 &v) {
    return make_uint2(f32tof16(v.x) | (f32tof16(v.y) << 16u),
                      f32tof16(v.z) | (f32tof16(v.w) << 16u));
}

inline auto decode_fp16(const Uint2 &v) {
    return make_float4(f16tof32(v.x & 0xffffu), f16tof32(v.x >> 16u),
                       f16tof32(v.y & 0xffffu), f16tof32(v.y >> 16u));
}

inline Var<Guide> load_guide(Var<FilterParam> &p, const Uint &index) {
    Uint n = p.size.x * p.size.y;
    Var<Guide> g;
    g.position = field2d_view(p.guide).read_at(index);
    g.depth_position = field2d_view(p.guide).read_at(n + index);
    g.normal_roughness = field2d_view(p.guide).read_at(2u * n + index);
    g.diffuse_factor = field2d_view(p.guide).read_at(3u * n + index);
    g.specular_factor = field2d_view(p.guide).read_at(4u * n + index);
    g.motion = field2d_view(p.guide).read_at(5u * n + index).xy();
    g.identity = as<uint4>(field2d_view(p.guide).read_at(6u * n + index));
    return g;
}

// The prefix has a 9-bit branch and reserves bits 5..15 in the guide
// flags. Keep both identifiers and the signed FP16 depth delta lossless.
inline Uint4 pack_attributes(const Uint4 &id, const Float4 &nr) {
    // Use the NRD input basis before octahedral quantization. Reflecting
    // after quantization would move the normal by up to one grid cell.
    Float3 n = make_float3(nr.xy(), -nr.z);
    Float2 xy = n.xy() / max(1e-8f, abs(n.x) + abs(n.y) + abs(n.z));
    Float2 flip = make_float2(select(xy.x >= 0.f, 1.f, -1.f), select(xy.y >= 0.f, 1.f, -1.f));
    xy = select(n.z < 0.f, (1.f - abs(xy.yx())) * flip, xy);
    Uint2 uv = make_uint2(round(xy * 511.5f + 511.5f));
    Uint code = uv.x | (uv.y << 10u) | (cast<uint>(round(saturate(nr.w) * 1023.f)) << 20u);
    return make_uint4(id.x, id.y, id.w | (id.z << 5u), code);
}

inline Uint4 unpack_identity(const Uint4 &a) {
    return make_uint4(a.x, a.y, (a.z >> 5u) & 511u, a.z & 0xffff001fu);
}

inline Float4 unpack_normal(const Uint4 &a) {
    Uint code = a.w;
    Float2 xy = make_float2(make_uint2(code & 1023u, (code >> 10u) & 1023u)) * (1.f / 511.5f) - 1.f;
    Float z = 1.f - abs(xy.x) - abs(xy.y);
    Float t = max(-z, 0.f);
    xy += make_float2(select(xy.x >= 0.f, -t, t), select(xy.y >= 0.f, -t, t));
    Float3 n = make_float3(xy, -z);
    return make_float4(n * rsqrt(max(dot(n, n), 1e-20f)), cast<float>(code >> 20u) * (1.f / 1023.f));
}

// NRD keeps previous normals and roughness in RGBA8_UNORM.
inline Uint pack_previous_normal(const Float4 &nr) {
    Uint4 v = make_uint4(round(saturate(make_float4(nr.xyz() * .5f + .5f, nr.w)) * 255.f));
    return v.x | (v.y << 8u) | (v.z << 16u) | (v.w << 24u);
}

inline Float4 previous_normal_rgba(const Uint &bits) {
    Uint4 v = make_uint4(bits, bits >> 8u, bits >> 16u, bits >> 24u) & 255u;
    return make_float4(make_float3(v.xyz()) * (2.f / 255.f) - 1.f, cast<float>(v.w) * (1.f / 255.f));
}

inline Float4 ray_position(Var<FilterParam> &p, const Int2 &pixel, const Float &z) {
    Float2 uv = (make_float2(pixel) + .5f - .5f * make_float2(p.size)) * p.unproject;
    Float3 ray = make_float3(uv, 1.f);
    Float3 dir = make_float3(dot(ray, p.world_to_ray[0].xyz()), dot(ray, p.world_to_ray[1].xyz()),
                             dot(ray, p.world_to_ray[2].xyz()));
    return make_float4(p.camera.as_vec3() + dir * z, z);
}

// Match pixel_index at the image border, including the clamping tile halo.
inline Uint2 read_spatial(Var<FilterParam> &p, const Int2 &pixel, bool previous = false) {
    Int2 xy = clamp(pixel, make_int2(0), make_int2(p.size) - 1);
    return previous ? field2d_view<uint2>(p.prev_spatial).read(xy) : field2d_view<uint2>(p.spatial).read(xy);
}

// Spatial taps never need the anchor, motion or demodulation columns.
inline Var<Guide> load_geometry(Var<FilterParam> &p, const Uint &index, bool compact = false, const Int2 &pixel = make_int2(0)) {
    Var<Guide> g;
    g.position = compact ? ray_position(p, pixel, as<float>(read_spatial(p, pixel).y)) : field2d_view(p.positions).read_at(index);
    Uint4 a = as<uint4>(field2d_view(p.identities).read_at(index));
    g.normal_roughness = compact ? unpack_normal(make_uint4(0u, 0u, 0u, read_spatial(p, pixel).x)) : field2d_view(p.normals).read_at(index);
    g.identity = compact ? unpack_identity(a) : a;
    return g;
}

// A-trous needs just the same packed normal and axial depth as reprojection.
// Dot products between normals are rotation invariant. Only the center
// normal needs to be in view space for the plane distance test.
inline Var<Guide> spatial_guide(Var<FilterParam> &p, const Int2 &pixel) {
    Uint2 packed = read_spatial(p, pixel);
    Float z = as<float>(packed.y);
    Float2 xy = (make_float2(pixel) + .5f - .5f * make_float2(p.size)) * p.unproject;
    Var<Guide> g;
    g.position = make_float4(make_float3(xy, 1.f) * z, z);
    g.normal_roughness = unpack_normal(make_uint4(0u, 0u, 0u, packed.x));
    g.identity = make_uint4(1u);
    return g;
}

inline Uint occupancy_index(const Uint2 &pixel, const Uint &width) {
    return (pixel.y / 4u) * ((width + 7u) / 8u) + pixel.x / 8u;
}

inline void skip_empty_group(Var<FilterParam> &p) {
    $if(p.shared_planes != 0u) {
        Uint group = occupancy_index(dispatch_idx().xy(), p.size.x);
        $if(field2d_view(p.guide).read_at(5u * p.size.x * p.size.y + group).x == 0.f) { $return(); };
    };
}

// The shared producer publishes zero depth for every empty guide. Other
// columns and scratch signals may still contain the preceding plane.
inline Bool empty_plane(Var<FilterParam> &p, const Uint &index) {
    return p.shared_planes != 0u && field2d_view(p.positions).read_at(index).w == 0.f;
}

template<typename B>
inline void store_guide(B &buffer, const Uint &n, const Uint &index, const Var<Guide> &g) {
    field2d_view(buffer).write_at(index, g.position);
    field2d_view(buffer).write_at(n + index, g.depth_position);
    field2d_view(buffer).write_at(2u * n + index, g.normal_roughness);
    field2d_view(buffer).write_at(3u * n + index, g.diffuse_factor);
    field2d_view(buffer).write_at(4u * n + index, g.specular_factor);
    field2d_view(buffer).write_at(5u * n + index, make_float4(g.motion, 0.f, 0.f));
    field2d_view(buffer).write_at(6u * n + index, as<float4>(g.identity));
}

inline Float4 decode_history_meta(const Uint &bits) {
    return make_float4(cast<float>(bits & 255u), cast<float>((bits >> 8u) & 255u) * (1.f / 255.f),
                       f16tof32(bits >> 16u), 0.f);
}
inline Float4 compact_history_meta(Var<FilterParam> &p, const Uint &index) {
    return decode_history_meta(field2d_view(p.compact_meta).read_at(index));
}
inline Float4 history_meta(Var<FilterParam> &p, const Uint &index) {
    Float4 meta;
    $if(p.shared_planes != 0u) { meta = field2d_view(p.guide).read_at(p.size.x * p.size.y + index); }
    $else { meta = field2d_view(p.history).read_at(index).meta; };
    return meta;
}

template<typename Full, typename Half>
inline void write_signal(bool compact, Full &full, Half &half, const Uint &idx, const Float4 &value) {
    if (compact) field2d_view(half).write_at(idx, encode_fp16(clamp(value, 0.f, 65504.f)));
    else field2d_view(full).write_at(idx, value);
}

inline Float luminance(const Float3 &c) { return dot(c, make_float3(.2126f, .7152f, .0722f)); }
inline Float3 safe_normalize(const Float3 &v) { return v * rsqrt(max(dot(v, v), 1e-20f)); }
inline Float smooth01(const Float &v) { Float x = saturate(v); return x * x * (3.f - 2.f * x); }
inline Float linear_step(float a, float b, const Float &x) { return saturate((x - a) / (b - a)); }
inline Float nonexp_weight(const Float &x) { return smooth01(1.f - abs(x)); }
inline Float exponential_weight(const Float &x) { Float t = 3.f * abs(x); return 1.f / (t * t + t + 1.f); }
inline Float spec_magic(const Float &r) { return (1.f - exp2(-200.f * r * r)) * pow(saturate(r), .25f); }
inline Float lobe_tan(const Float &r, const Float &volume) {
    return sqrt(denoiser::cone_slope_squared(r, volume));
}
inline Float legacy_lobe_tan(const Float &r, const Float &volume) {
    return denoiser::cone_slope_squared(r, volume);
}
inline Float4 dominant_direction(const Float3 &n, const Float3 &v, const Float &roughness) {
    // GGX G2 dominant direction used for virtual reprojection.
    Float a = .298475f * log(39.4115f - 39.0029f * roughness);
    Float f = saturate(lerp(pow(saturate(1.f - abs(dot(n, v))), 10.8649f), a, 1.f));
    Float3 reflection = vision::reflect(v, n);
    return make_float4(safe_normalize(lerp(f, n, reflection)), f);
}
inline Bool valid_guide(const Var<Guide> &g) { return g.identity.w != 0u && g.position.w > 0.f; }
inline Bool spatial_compatible(const Var<Guide> &a, const Var<Guide> &b) {
    return valid_guide(b) && a.identity.y == b.identity.y && a.identity.z == b.identity.z;
}
inline Float plane_weight(const Var<Guide> &a, const Var<Guide> &b, const Float &threshold) {
    Float d = abs(dot(b.position.xyz() - a.position.xyz(), a.normal_roughness.xyz()));
    return select(d < threshold * a.position.w, 1.f, 0.f);
}

inline Float2 project_pixel(const Float4x4 &matrix, const Float3 &position) {
    Float4 clip = matrix * make_float4(position, 1.f);
    Float w = select(abs(clip.w) > 1e-8f, clip.w, 1e-8f);
    return clip.xy() / w;
}
inline Float encoding_normal_weight(const Float3 &a, const Float3 &b, const Float &angle,
                                    const Float &curvature_angle, float threshold, bool remap) {
    Float w = smooth01(1.f - (denoiser::normal_distance(dot(a, b)) - curvature_angle - threshold) / max(angle, 1e-6f));
    return remap ? smooth01((w - .05f) / .9f) : w;
}
inline Float thin_lens(const Float &distance, const Float &curvature) {
    Float denominator = 2.f * curvature * distance + 1.f;
    denominator = select(abs(denominator) < 1e-6f, select(denominator < 0.f, -1e-6f, 1e-6f), denominator);
    return distance / denominator;
}
inline Float3 to_ycocg(const Float3 &c) {
    return make_float3(dot(c, make_float3(.25f, .5f, .25f)), (c.x - c.z) * .5f,
                       dot(c, make_float3(-.25f, .5f, -.25f)));
}
inline Float3 to_rgb(const Float3 &c) { return make_float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z); }
inline Float2 atrous_normal_params(const Float &r, const Float &frames, const Float &confidence,
                                   const Float &relaxation, const Float &fraction, const Float &slack) {
    Float relax = saturate(frames / 5.f) * lerp(relaxation, 1.f, confidence);
    Float angle = atan(legacy_lobe_tan(r, fraction)) * (10.f - 9.f * relax) + slack * .01745329252f;
    return make_float2(min(1.57079632679f, angle), .9f + .1f * relax);
}
inline Float atrous_specular_normal(const Float2 &params, const Float3 &n, const Float3 &sample_n,
                                    const Float3 &v, const Float3 &sample_v) {
    Float angle = denoiser::normal_distance(min(dot(n, sample_n), dot(v, sample_v)));
    return saturate(1.f - smooth01(angle / max(params.x, 1e-6f)) * params.y);
}

inline Float4 pack_signal(const Float4 &signal, const Float3 &factor) {
    Float3 rgb = signal.xyz() / max(factor, make_float3(.01f));
    Bool invalid = any(ocarina::isnan(rgb)) || any(ocarina::isinf(rgb));
    rgb = select(invalid, make_float3(0.f), clamp(rgb, 0.f, 65504.f));
    Float distance = select(ocarina::isnan(signal.w) || ocarina::isinf(signal.w), 0.f, clamp(signal.w, 0.f, 65504.f));
    return make_float4(rgb, distance);
}

inline Float2 motion_to_uv(const Float2 &motion, const Uint2 &size) {
    return -motion / make_float2(size);
}

inline Uint pixel_index(const Int2 &pos, const Uint2 &size) {
    Int2 p = clamp(pos, make_int2(0), make_int2(size) - 1);
    return cast<uint>(p.y) * size.x + cast<uint>(p.x);
}

inline Bool inside(const Int2 &pos, const Uint2 &size) {
    return all(pos >= make_int2(0)) && all(pos < make_int2(size));
}

template<typename B>
inline Float4 sample_linear(const B &buffer, const Float2 &pos, const Uint2 &size) {
    Float2 origin = floor(pos - .5f);
    Float2 f = pos - .5f - origin;
    Int2 p = make_int2(origin);
    Float4 a = lerp(f.x, field2d_view(buffer).read_at(pixel_index(p, size)), field2d_view(buffer).read_at(pixel_index(p + make_int2(1, 0), size)));
    Float4 b = lerp(f.x, field2d_view(buffer).read_at(pixel_index(p + make_int2(0, 1), size)), field2d_view(buffer).read_at(pixel_index(p + make_int2(1, 1), size)));
    return lerp(f.y, a, b);
}

template<typename B>
inline Float4 sample_bicubic(const B &buffer, const Float2 &pos, const Uint2 &size) {
    Float2 center = floor(pos - .5f) + .5f;
    Float2 f = saturate(pos - center);
    Float2 w0 = f * (f * (-.5f * f + 1.f) - .5f);
    Float2 w1 = f * (f * (1.5f * f - 2.5f)) + 1.f;
    Float2 w2 = f * (f * (-1.5f * f + 2.f) + .5f);
    Float2 w3 = f * (f * (.5f * f - .5f));
    Float2 w12 = w1 + w2, tc = w2 / w12;
    Float a = w12.x * w0.y, b = w0.x * w12.y, c = w12.x * w12.y;
    Float d = w3.x * w12.y, e = w12.x * w3.y;
    Float4 color = sample_linear(buffer, center + make_float2(tc.x, -1.f), size) * a;
    color += sample_linear(buffer, center + make_float2(-1.f, tc.y), size) * b;
    color += sample_linear(buffer, center + tc, size) * c;
    color += sample_linear(buffer, center + make_float2(2.f, tc.y), size) * d;
    color += sample_linear(buffer, center + make_float2(tc.x, 2.f), size) * e;
    return color / max(a + b + c + d + e, .0001f);
}
}
