#include "gpu_runtime/material_compile_batch.h"
#include "restir_gi.h"
#include "base/scattering/pt_material_callable.h"
#include "base/sensor/primary_jitter.h"
#include "../di/common.h"
#include "../denoiser_signals.h"
#include "restir_gi_boiling.h"
#include "restir_gi_candidate.h"
#include "restir_gi_lights.h"
#include "restir_gi_material_inputs.h"
#include "restir_gi_prefix_storage.h"
#include "restir_gi_pt.h"
#include "restir_gi_rays.h"
#include "base/integral/integrator.h"
#include "base/integral/path_work_capture.h"
#include "base/scattering/gi_ideal_glass.h"
#include "core/util/switch_profile.h"
#include "math/base.h"
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>

namespace vision::restir_gi {
using namespace ocarina;

Uint encode_radiance(const Float3 &rgb) noexcept {
    Float3 xyz = make_float3(
        dot(rgb, make_float3(.4123907992659595f, .3575843393838780f, .1804807884018343f)),
        dot(rgb, make_float3(.2126390058715104f, .7151686787677559f, .0721923153607337f)),
        dot(rgb, make_float3(.0193308187155918f, .1191947797946259f, .9505321522496608f)));
    Uint packed = 0u;
    $if(xyz.y > 0.f) {
        Uint le = cast<uint>(clamp(409.6f * (log2(xyz.y) + 20.f), 0.f, 16383.f));
        $if(le != 0u) {
            Float inv = 1.f / (-2.f * xyz.x + 12.f * xyz.y + 3.f * (xyz.x + xyz.y + xyz.z));
            Uint u = cast<uint>(clamp(820.f * 4.f * xyz.x * inv, 0.f, 511.f));
            Uint v = cast<uint>(clamp(820.f * 9.f * xyz.y * inv, 0.f, 511.f));
            packed = (le << 18u) | (u << 9u) | v;
        };
    };
    return packed;
}

Float3 decode_radiance(const Uint &packed) noexcept {
    Float3 rgb = make_float3(0.f);
    Uint le = packed >> 18u;
    $if(le != 0u) {
        Float Y = exp2((cast<float>(le) + .5f) / 409.6f - 20.f);
        Float u = (cast<float>((packed >> 9u) & 511u) + .5f) / 820.f;
        Float v = (cast<float>(packed & 511u) + .5f) / 820.f;
        Float inv = 1.f / (6.f * u - 16.f * v + 12.f);
        Float x = 9.f * u * inv, y = 4.f * v * inv;
        Float s = Y / y;
        Float3 xyz = make_float3(s * x, Y, s * (1.f - x - y));
        rgb = max(make_float3(
            dot(xyz, make_float3(3.240969941904522f, -1.537383177570094f, -.4986107602930032f)),
            dot(xyz, make_float3(-.9692436362808803f, 1.875967501507721f, .04155505740717569f)),
            dot(xyz, make_float3(.05563007969699373f, -.2039769588889765f, 1.056971514242878f))), make_float3(0.f));
    };
    return rgb;
}

Uint encode_normal(const Float3 &normal) noexcept {
    Float denominator = abs(normal.x) + abs(normal.y) + abs(normal.z);
    Float x = 0.f, y = 0.f;
    $if(denominator > 0.f) {
        x = normal.x / denominator;
        y = normal.y / denominator;
        $if(normal.z < 0.f) {
            Float old_x = x;
            x = (1.f - abs(y)) * select(old_x >= 0.f, 1.f, -1.f);
            y = (1.f - abs(old_x)) * select(y >= 0.f, 1.f, -1.f);
        };
    };
    Int ix = cast<int>(round(clamp(x, -1.f, 1.f) * 32767.f));
    Int iy = cast<int>(round(clamp(y, -1.f, 1.f) * 32767.f));
    return (cast<uint>(ix) & 65535u) | (cast<uint>(iy) << 16u);
}

Float3 decode_normal(const Uint &packed) noexcept {
    Int ix = cast<int>(packed & 65535u), iy = cast<int>(packed >> 16u);
    ix = select(ix >= 32768, ix - 65536, ix);
    iy = select(iy >= 32768, iy - 65536, iy);
    Float x = max(cast<float>(ix) / 32767.f, -1.f);
    Float y = max(cast<float>(iy) / 32767.f, -1.f);
    Float z = 1.f - abs(x) - abs(y);
    $if(z < 0.f) {
        Float old_x = x;
        x = (1.f - abs(y)) * select(old_x >= 0.f, 1.f, -1.f);
        y = (1.f - abs(old_x)) * select(y >= 0.f, 1.f, -1.f);
    };
    return normalize(make_float3(x, y, z));
}

ReSTIRGIStorageVar pack(const ReSTIRGIReservoirVar &r) noexcept {
    ReSTIRGIStorageVar result;
    for (uint i = 0; i < 3u; ++i) result.words[i] = as<uint>(r.sample.sp.pos[i]);
    result.words[3] = min(r.M, 255u) | (min(r.age, 255u) << 8u);
    result.words[4] = encode_radiance(r.sample.Lo.as_vec3());
    result.words[5] = as<uint>(r.weight);
    result.words[6] = encode_normal(r.sample.sp->normal());
    result.words[7] = 0u;
    return result;
}

ReSTIRGIReservoirVar unpack(const ReSTIRGIStorageVar &stored) noexcept {
    ReSTIRGIReservoirVar r;
    for (uint i = 0; i < 3u; ++i) r.sample.sp.pos[i] = as<float>(stored.words[i]);
    r.M = stored.words[3] & 255u;
    r.age = (stored.words[3] >> 8u) & 255u;
    r.sample.Lo.set(decode_radiance(stored.words[4]));
    r.weight = as<float>(stored.words[5]);
    r.sample.sp->set_normal(decode_normal(stored.words[6]));
    return r;
}

Float jacobian(const Float3 &receiver, const Float3 &source,
               const Float3 &position, const Float3 &normal) noexcept {
    Float3 n = receiver - position, o = source - position;
    Float dn = length(n), od = length(o);
    Float cn = saturate(dot(normal, n / dn)), co = saturate(dot(normal, o / od));
    const Float ratio = (cn * od * od) / (co * dn * dn);
    return zero_if_nan_inf(ratio);
}

Bool validate_jacobian(Float &value) noexcept {
    Bool valid = value >= .1f && value <= 10.f;
    value = clamp(value, 1.f / 3.f, 3.f);
    return valid;
}

Bool combine(ReSTIRGIReservoirVar &out, const ReSTIRGIReservoirVar &source,
             const Float &random, const Float &target) noexcept {
    Float w = target * source.weight * cast<float>(source.M);
    out.M += source.M;
    out.weight += w;
    Bool selected = random * out.weight <= w;
    $if(selected) {
        out.sample = source.sample;
        out.age = source.age;
    };
    return selected;
}

void finalize(ReSTIRGIReservoirVar &r, const Float &numerator, const Float &denominator) noexcept {
    r.weight = select(denominator == 0.f, 0.f, r.weight * numerator / denominator);
}

Float luminance_709(const Float3 &rgb) noexcept {
    return dot(rgb, make_float3(.2126f, .7152f, .0722f));
}

// Material similarity and final MIS use the same luminance weights.
Float luminance_legacy(const Float3 &rgb) noexcept {
    return dot(rgb, make_float3(.299f, .587f, .114f));
}

Float mis_initial_weight(const Float3 &true_f, const Float3 &rough_f) noexcept {
    Float3 rough = clamp(rough_f, 1e-4f, 1e4f), exact = clamp(true_f, 0.f, 1e4f);
    Float w = saturate(luminance_legacy(exact) / luminance_legacy(exact + rough));
    return w * w * w;
}
}// namespace vision::restir_gi

namespace vision {
using namespace ocarina;

namespace {
float3 unpack_gi_normal_host(uint packed) noexcept {
    if (packed == 0x80008000u) return make_float3(0.f);
    int x = int(packed & 0xffffu), y = int(packed >> 16u);
    x -= x >= 32768 ? 65536 : 0;
    y -= y >= 32768 ? 65536 : 0;
    return ocarina::octahedral_decode(make_float2(float(x) / 32767.f, float(y) / 32767.f));
}

// Group neighboring receivers into short columns of 8x8 workgroups to
// reuse surface and reservoir cache lines. Leave both partial edges alone.
Uint2 reuse_pixel(const Uint2 &resolution) {
    Uint2 pixel = dispatch_idx().xy();
    Uint base_y = pixel.y & ~127u;
    Uint columns = resolution.x >> 3u;
    Uint linear = (pixel.x >> 3u) + ((pixel.y >> 3u) & 15u) * columns;
    Uint2 tile = make_uint2(linear >> 4u, linear & 15u) * 8u;
    tile.y += base_y;
    Bool complete = (pixel.x >> 3u) < columns && base_y + 128u <= resolution.y;
    return select(complete, tile + (pixel & make_uint2(7u)), pixel);
}

// Native ReSTIR GI uses independent, pixel-addressed streams for the two
// reservoir passes. Their IDs are part of the sampling sequence, unrelated
// to the ordering of Camera and PathTracing in the global Dimension enum.
struct ReuseSampler {
    enum class Pass : uint { Temporal = 5u, Spatial = 6u };
    Uint state;

    static Uint hash(Uint x) noexcept {
        x ^= x >> 16u;
        x *= 0x7feb352du;
        x ^= x >> 15u;
        x *= 0x846ca68bu;
        return x ^ (x >> 16u);
    }
    static Uint combine(const Uint &seed, const Uint &value) noexcept {
        return seed ^ (hash(value) + 0x9e3779b9u + (seed << 6u) + (seed >> 2u));
    }
    ReuseSampler(const Uint2 &pixel, const Uint &frame, Pass pass) noexcept {
        Uint base = combine(hash(static_cast<uint>(pass) + 0x035f9f29u), (pixel.x << 16u) | pixel.y);
        state = combine(combine(base, Uint{0u}), frame);
    }
    [[nodiscard]] Float next_1d() noexcept {
        state = hash(state);
        return cast<float>(state >> 8u) * (1.f / 16777216.f);
    }
};

Uint native_jenkins(Uint a) {
    a = (a + 0x7ed55d16u) + (a << 12u);
    a = (a ^ 0xc761c23cu) ^ (a >> 19u);
    a = (a + 0x165667b1u) + (a << 5u);
    a = (a + 0xd3a2646cu) ^ (a << 9u);
    a = (a + 0xfd7046c5u) + (a << 3u);
    return (a ^ 0xb55a4f09u) ^ (a >> 16u);
}
static void half_rate_history(const Float2 &motion, const Float &roughness, const Float3 &diffuse,
                              bool relax, const Uint &random, Int &mask, Uint &limit) {
    // The low four bits offset the permutation. Use an independent bit to
    // break up correlated matte history without swapping distant cells every frame.
    Bool slow = dot(motion, motion) < .25f;
    Bool matte = false;
    if (relax) matte = slow && roughness >= .999f && (diffuse.x + diffuse.y + diffuse.z) > 3.f * .8f;
    mask = select(slow && (!matte || (random & 16u) != 0u), 1, 3);
    limit = select(matte, limit - limit / 4u, limit - limit / 2u);
}
Int2 permute(Int2 p, const Uint &random, const Int &mask) {
    Int2 offset = make_int2(cast<int>(random & 3u), cast<int>((random >> 2u) & 3u));
    p += offset;
    p.x = p.x ^ mask;
    p.y = p.y ^ mask;
    return p - offset;
}
Int2 temporal_offset(const Int &sample) {
    Int s = sample & 7, m2 = (s >> 1) & 1, m4 = 1 - ((s >> 2) & 1);
    Int x = -1 + 2 * (s & 1), y = 1 - 2 * m2;
    return make_int2(x * (m4 | m2), x * y * (m4 | (1 - m2)));
}
}// namespace

Uint ReSTIRGI::reservoir_slot(uint slice) const noexcept {
    Uint slot = reservoirs_.index_var() + slice;
    if (slice == 0u) slot += ((frame_index() & 1u) ^ 1u) * 2u;
    return slot;
}

ReSTIRGIReservoirVar ReSTIRGI::read(const Uint &index, uint slice) const noexcept {
    auto buffer = pipeline()->bindless_array().buffer_var<ReservoirCodec::storage_type>(reservoir_slot(slice));
    return ReservoirCodec::decode(field2d_view(buffer).read_at(index));
}
void ReSTIRGI::write(const Uint &index, uint slice, const ReSTIRGIReservoirVar &r) const noexcept {
    auto buffer = pipeline()->bindless_array().buffer_var<ReservoirCodec::storage_type>(reservoir_slot(slice));
    field2d_view(buffer).write_at(index, ReservoirCodec::encode(r));
}
void ReSTIRGI::initialize(const Uint &frame, const Uint2 &pixel) const noexcept {
    auto &sampler = renderer().sampler();
    sampler->load_data();
    scene().sensor()->load_data();
    emplace_frame_index(frame);
    SampledWavelengths swl{spectrum()->dimension()};
    sampler->temporary([&](Sampler *) {
        sampler->set_seed(pixel, frame, -1);
        swl = spectrum()->sample_wavelength(sampler);
    });
    emplace_sampled_wavelengths(swl);
}
restir_gi::PTSurfaceView ReSTIRGI::read_pt_surface(const Uint &index, const Uint &frame, bool previous) const noexcept {
    Uint plane = select((frame & 1u) == 0u, 1u, 0u);
    if (previous) plane = 1u - plane;
    if (compact_receivers_) {
        auto buffer = pipeline()->bindless_array().buffer_var<ReSTIRGIBaseSurface>(surfaces_.index_var() + plane);
        return restir_gi::unpack_pt_surface(restir_gi::expand_surface(field2d_view(buffer).read_at(index)));
    }
    auto buffer = pipeline()->bindless_array().buffer_var<ReSTIRGIPTSurface>(surfaces_.index_var() + plane);
    return restir_gi::unpack_pt_surface(field2d_view(buffer).read_at(index));
}
void ReSTIRGI::write_pt_surface(const Uint &index, const restir_gi::PTSurfaceView &surface) const noexcept {
    auto packed = restir_gi::pack_pt_surface(surface);
    Uint plane = select((frame_index() & 1u) == 0u, 1u, 0u);
    if (compact_receivers_) {
        auto buffer = pipeline()->bindless_array().buffer_var<ReSTIRGIBaseSurface>(surfaces_.index_var() + plane);
        field2d_view(buffer).write_at(index, restir_gi::compact_surface(packed));
        return;
    }
    auto buffer = pipeline()->bindless_array().buffer_var<ReSTIRGIPTSurface>(surfaces_.index_var() + plane);
    field2d_view(buffer).write_at(index, packed);
    if (references_.has_registered()) {
        auto reference = pipeline()->bindless_array().buffer_var<ReSTIRGIPTReference>(references_.index_var());
        reference.write(index, restir_gi::pack_pt_reference(surface));
    }
}
ReSTIRGIReservoirVar ReSTIRGI::candidate(const Uint &index, const Interaction &receiver) const noexcept {
    ReSTIRGIReservoirVar r;
    r.weight = 0.f;
    Float4 proposal = restir_gi_proposals_.read(index);
    Float pdf = proposal.w;
    // A rejected draw (-1) still counts. Zero is reserved for an absent proposal.
    r.M = select(pdf == 0.f, 0u, 1u);
    $if(pdf > 0.f && !ocarina::isinf(pdf) && !ocarina::isnan(pdf)) {
        auto sample = samples_.read(index);
        r.sample.sp->set_position(proposal.xyz());
        r.sample.sp->set_normal(sample.ng.as_vec3());
        r.sample.Lo.set(sample.Lo.as_vec3());
        r.sample.age = 0.f;
        $if(!r.sample.sp->valid()) {
            r.sample.sp->set_position(receiver.pos + proposal.xyz() * 50000.f);
            r.sample.sp->set_normal(-proposal.xyz());
        };
        // Native secondary normal texture is UNORM16 octahedral, followed by
        // the SDK reservoir's separate SNORM16 packing at the pass boundary.
        Uint2 encoded = cast<uint2>(saturate(restir_gi::standard_oct(r.sample.sp->normal())) * 65534.f);
        r.sample.sp->set_normal(restir_gi::standard_unoct(saturate(make_float2(encoded) / 65534.f)));
        // Shared PT exports receiver-independent incident radiance. Keep the
        // proposal density in reservoir W and the current prefix outside Lo.
        Float3 incident = r.sample.Lo.as_vec3();
        // Round the normalized signal to FP16 before reuse.
        r.sample.Lo.set(make_float3(f16tof32(f32tof16(incident.x)),
                                   f16tof32(f32tof16(incident.y)),
                                   f16tof32(f32tof16(incident.z))));
        r.weight = 1.f / pdf;
        r.M = 1u;
        r.age = 0u;
    };
    return r;
}
Float ReSTIRGI::target(const restir_gi::PTSurfaceView &receiver, const ReSTIRGIReservoirVar &r,
                       const MaterialEvaluator *evaluator) const noexcept {
    Float value = 0.f;
    $if(r.M != 0u && any(r.sample.Lo.as_vec3() != make_float3(0.f)) && length_squared(r.sample.sp->position() - receiver.it.pos) > 0.f) {
        auto f = receiver.f(restir_gi::reconnection_direction(receiver.it, r.sample.sp->position()), sampled_wavelengths(), evaluator);
        value = max(0.f, zero_if_nan_inf(restir_gi::luminance_709(f * r.sample.Lo.as_vec3())));
    };
    return value;
}
Bool ReSTIRGI::similar(const restir_gi::PTSurfaceView &a, const restir_gi::PTSurfaceView &b,
                      const Float &normal_threshold, const Float &depth_threshold,
                      const Float &expected_depth) const noexcept {
    Bool geometry_match = dot(a.normal, b.normal) >= normal_threshold &&
        (depth_threshold <= 0.f || abs(expected_depth - b.depth) <= depth_threshold * max(expected_depth, b.depth));
    Float ar = a.roughness.y, br = b.roughness.y;
    Bool materials = abs(ar - br) <= .5f * max(ar, br) &&
        abs(restir_gi::luminance_legacy(a.diffuse_guide) - restir_gi::luminance_legacy(b.diffuse_guide)) <= .25f &&
        abs(restir_gi::luminance_legacy(a.specular_guide) - restir_gi::luminance_legacy(b.specular_guide)) <= .25f;
    // Reconnecting across nearby but different glass interfaces can pick
    // the opposite side of a thin wall. Preserve the side and material.
    Bool compatible = !a.transmission_path() ||
        (a.it.material_id() == b.it.material_id() &&
         dot(a.it.ng, a.it.wo) * dot(b.it.ng, b.it.wo) > 0.f);
    return a.valid && b.valid && geometry_match && materials && compatible && a.plane_hash == b.plane_hash;
}

// Each cell visits (0,0), (1,1), (1,0), (0,1) in consecutive frames.
static Uint2 gi_phase(const Uint &frame) noexcept {
    return make_uint2((frame ^ (frame >> 1u)) & 1u, frame & 1u);
}

Uint2 ReSTIRGI::sample_pixel(const Uint2 &cell, const Uint &frame) const noexcept {
    if (!half_resolution()) return cell;
    return min(cell * 2u + gi_phase(frame), make_uint2(pipeline()->resolution()) - 1u);
}

Uint ReSTIRGI::sample_index(const Uint2 &pixel) const noexcept {
    return pixel.y * pipeline()->resolution().x + pixel.x;
}

void ReSTIRGI::compile_temporal() noexcept {
    // This policy is host-owned; generate only the selected mode.
    const uint bias_correction = construct_param().restir_gi_bias_correction;
    OC_INFO_FORMAT("ReSTIR GI compiled bias correction: temporal mode={}", bias_correction);
    Kernel kernel = [&](Var<GIParam> param, Uint frame, Uint2 resolution) {
        Function::current()->require_ray_query_compute_workgroups();
        Uint2 pixel = dispatch_idx().xy();
        Uint index = pixel.x + pixel.y * resolution.x;
        Bool inside = all(pixel < resolution);
        const Uint2 screen = sample_pixel(pixel, frame);
        initialize(frame, screen);
        ReuseSampler reuse(screen, frame, ReuseSampler::Pass::Temporal);
        ReSTIRGIReservoirVar result;
        $if(inside) {
            auto surface = read_pt_surface(index, frame);
            $if(surface.valid) {
                Interaction it = surface.it;
                auto input = candidate(index, it);
                auto resample = [&]() {
                    Float selected_target = 0.f;
                    ReSTIRGIReservoirVar history;
                    restir_gi::PTSurfaceView history_surface;
                    Interaction old_it{geometry().process_mediums()};
                    Uint history_index = 0u;
                    Uint history_limit = param.history_limit;
                    Bool found = false, selected_history = false;
                    // Without a fresh draw, keep the validated history up to
                    // its configured limit. A new draw can retire it earlier.
                    Uint max_age = param.max_age;
                    $if(input.M != 0u && param.restir_gi_vary_age != 0u) {
                        max_age = cast<uint>(cast<float>(max_age) * (.5f + .5f * reuse.next_1d()));
                    };
                    {
                        // Corona stores current-minus-previous pixel motion.
                        const Uint2 packed_motion = restir_gi_prefix_aux_.read(half_resolution() ? sample_index(screen) : index).packed_motion;
                        Float2 motion = make_float2(f16tof32(packed_motion.x & 0xffffu),
                                                   f16tof32(packed_motion.x >> 16u));
                        Uint uniform = native_jenkins(frame);
                        Int mask = 3;
                        if (half_resolution()) {
                            half_rate_history(motion, surface.roughness.y, surface.diffuse_guide,
                                              uses_relax(), uniform, mask, history_limit);
                        }
                        Int2 projected;
                        auto project = [&](const Float2 &film, bool regular) {
                            Float2 prev = previous_reservoir_coord(film, motion);
                            if (half_resolution()) {
                                // Nearest previous sample. Keep exact one-pixel ties in
                                // the containing cell to prevent drift on a static camera.
                                Float2 cell = floor(prev * .5f);
                                Float2 delta = prev - (cell * 2.f + make_float2(gi_phase(frame - 1u)) + .5f);
                                projected = make_int2(cell) + make_int2(
                                    select(delta.x > 1.f, 1, select(delta.x < -1.f, -1, 0)),
                                    select(delta.y > 1.f, 1, select(delta.y < -1.f, -1, 0)));
                            } else if (regular) {
                                projected = make_int2(floor(prev));
                            } else {
                                projected = make_int2(round(prev - .5f));
                            }
                        };
                        if (frame_buffer().impl_type() == "normal") {
                            project(make_float2(screen) + .5f + reservoir_jitter_delta(frame, param.camera_jitter != 0u), true);
                        } else {
                            renderer().sampler()->temporary([&](Sampler *s) {
                                s->set_seed(screen, frame, Dimension::Camera);
                                auto ss = s->sensor_sample(screen, scene().sensor()->filter(), param.camera_jitter != 0u);
                                project(ss.p_film, false);
                            });
                        }
                        Float depth_motion = f16tof32(packed_motion.y & 0xffffu);
                        Float expected = surface.depth + depth_motion;
                        Int start = cast<int>(reuse.next_1d() * 8.f);
                        // No discarded lane may leave before the group boiling barriers.
                        $for(Uint i = 0u; i < 6u; ++i) {
                            Bool fallback = i == 5u;
                            $if(fallback && param.restir_gi_fallback == 0u) { $continue; };
                            Int2 p = projected;
                            $if(i > 0u && !fallback) { p += temporal_offset(start + cast<int>(i)); };
                            // The last attempt uses the unpermuted projection. The current pixel
                            // can still point at the previous occluder after camera translation.
                            $if(!surface.transmission_receiver() && input.M != 0u && param.restir_gi_permutation != 0u && i == 0u) {
                                p = permute(p, uniform, mask);
                            };
                            $if(any(p < 0) || any(p >= make_int2(resolution))) { $continue; };
                            Uint n = cast<uint>(p.x) + cast<uint>(p.y) * resolution.x;
                            auto previous = read_pt_surface(n, frame, true);
                            $if(!similar(surface, previous, param.t_dot, param.t_depth, expected)) { $continue; };
                            auto old = read(n, 1u);
                            $if(old.M == 0u) { $continue; };
                            history = old;
                            history_surface = previous;
                            history_index = n;
                            found = true;
                            $break;
                        };
                    };
                    $if(found) {
                        old_it = history_surface.it;
                        Float J = restir_gi::jacobian(restir_gi::native_offset_origin(it.pos, it.ng), restir_gi::native_offset_origin(old_it.pos, old_it.ng), history.sample.sp->position(), history.sample.sp->normal());
                        found = restir_gi::validate_jacobian(J);
                        history.weight *= J;
                        history.M = min(history.M, history_limit);
                        history.age += 1u;
                        found &= history.age <= max_age;
                    };
                    // All forward targets share the receiver. Bias correction uses each source material.
                    surface.with_evaluator(sampled_wavelengths(), [&](const MaterialEvaluator &bsdf) {
                        selected_target = target(surface, input, &bsdf);
                        $if(input.M != 0u) { (void)restir_gi::combine(result, input, .5f, selected_target); };
                        $if(found) {
                            Float p = target(surface, history, &bsdf);
                            selected_history = restir_gi::combine(result, history, reuse.next_1d(), p);
                            selected_target = select(selected_history, p, selected_target);
                        };
                    });
                    if (bias_correction >= 1u) {
                        Float pi = selected_target, sum = selected_target * cast<float>(input.M);
                        $if(found && result.M != 0u) {
                            Float p = target(history_surface, result);
                            if (bias_correction == 3u) {
                                $if(p > 0.f) {
                                    // Test the reused sample against the current frame's BVH.
                                    p *= cast<float>(!restir_gi::native_occluded(it, result.sample.sp->position(), restir_gi_materials(), sampled_wavelengths()));
                                };
                            }
                            pi = select(selected_history, p, pi);
                            sum += p * cast<float>(history.M);
                        };
                        restir_gi::finalize(result, pi, sum * selected_target);
                    } else {
                        restir_gi::finalize(result, 1.f, selected_target * cast<float>(result.M));
                    }
                };
                // Without temporal reuse, forward the original proposal, including zero draws.
                $if(param.temporal != 0u) { resample(); }
                $else { result = input; };
            };
        };
        // The flag is dispatch-uniform: every padded lane reaches both native
        // group barriers, or every lane skips the complete boiling filter.
        $if(param.restir_gi_boiling != 0u) {
            Float q = restir_gi::luminance_709(result.sample.Lo.as_vec3()) * result.weight;
            Uint2 local_index = pixel & make_uint2(7u);
            $if(restir_gi::native_boiling_filter(local_index, param.restir_gi_boiling_strength,
                                               select(inside, q, 0.f))) {
                result = ReSTIRGIReservoirVar{};
            };
        };
        $if(inside) { write(index, 0u, result); };
    };
    kernel.function()->set_block_dim(8u, 8u, 1u);
    ocarina::gpu::MaterialCompileBatch::submit(device(), temporal_shader_, std::move(kernel), "ReSTIR GI temporal resampling", {.reuse_static_program = true});
}

void ReSTIRGI::compile_spatial(const DirectShading &shade_direct) {
    // This policy is host-owned; generate only the selected mode.
    const uint bias_correction = construct_param().restir_gi_bias_correction;
    OC_INFO_FORMAT("ReSTIR GI compiled bias correction: spatial mode={}", bias_correction);
    const char *signal_override = std::getenv("VISION_GI_SIGNAL_DIAGNOSTIC");
    const string_view signal_mode = signal_override && *signal_override ? string_view{signal_override} : string_view{"full"};
    OC_ERROR_IF(signal_mode != "full" && signal_mode != "half-mis" && signal_mode != "world-miss" &&
                signal_mode != "half-mis-world-miss" && signal_mode != "mis-distance-only", "Unknown GI signal diagnostic.");
    const bool half_mis = signal_mode == "half-mis" || signal_mode == "half-mis-world-miss";
    const bool mis_distance_only = signal_mode == "mis-distance-only";
    OC_INFO_FORMAT("GI signal final diagnostic: mode={}, MIS={}, fresh_guard={}, distance={}", signal_mode,
                   half_mis ? "legacy half" : "native directional cubic", half_mis ? "M nonzero" : "positive weight",
                   half_mis || mis_distance_only ? "legacy half with M guard" : "native directional cubic");
    const bool split = split_native_reblur();
    const bool preserve_support = half_resolution() && uses_relax();
    const bool native_reblur = native_reblur_enabled();
    const bool lobes = !native_reblur && integrator()->denoiser() && integrator()->denoiser()->requires_lobe_signals();
    OC_ERROR_IF(native_reblur != bool(shade_direct), "Combined ReBLUR requires DI final shading.");
    auto finish = [&](const Var<GIParam> &param, const Uint &frame, const Uint2 &pixel, const Uint &index,
                      const Bool &shaded, const Float3 &diffuse_result, const Float3 &specular_result,
                      const Float &hit_distance) {
        // DI also shades misses and receivers without a valid GI reservoir.
        const auto direct = shade_direct(frame, pixel, index);
        const auto output = native_reblur_storage();
        const Bool shared = param.denoiser_di_active != 0u;
        Uint plane = restir_gi::pt_prefix_aux_plane(prefix_aux(index));
        if (split) {
            Float scale = select(shared && plane < StablePlaneCount, param.denoiser_di_factor, 0.f);
            auto split_di = [&](const Float4 &signal) {
                return restir_gi::native_reblur_half(restir_gi::native_reblur_commit(
                    make_float4(0.f), signal.xyz() * scale, signal.w));
            };
            output.write(index, StablePlaneCount, split_di(direct.diffuse), split_di(direct.specular));
        }
        // Build's dominant plane can receive DI even if Fill took a different
        // branch, terminated early, or produced no usable GI reservoir.
        $if(plane < 3u && (shaded || shared)) {
            Float4 d = restir_gi::native_reblur_commit(output.read_diffuse(index, plane), diffuse_result, hit_distance);
            Float4 s = restir_gi::native_reblur_commit(output.read_specular(index, plane), specular_result, hit_distance);
            Float support = d.w;
            $if(shared) {
                if (split) {
                    d = make_float4(d.xyz() * param.denoiser_gi_factor, d.w);
                    s = make_float4(s.xyz() * param.denoiser_gi_factor, s.w);
                } else {
                    d = restir_gi::native_reblur_merge_direct(d, direct.diffuse, param.denoiser_di_factor, param.denoiser_gi_factor);
                    s = restir_gi::native_reblur_merge_direct(s, direct.specular, param.denoiser_di_factor, param.denoiser_gi_factor);
                }
            };
            if (preserve_support) d.w = select(support < 0.f, support, d.w);
            output.write(index, plane, restir_gi::native_reblur_half(d), restir_gi::native_reblur_half(s));
        };
        // Build already stored the stable emission. Only touch it again
        // to scale GI or add a camera-visible emitter or sky contribution.
        $if(shared && (param.denoiser_gi_factor != 1.f || any(direct.bypass.xyz() != make_float3(0.f)))) {
            Float3 stable = restir_gi_prefix_stable_.read(index).xyz() * param.denoiser_gi_factor;
            stable += direct.bypass.xyz() * param.denoiser_di_factor;
            restir_gi_prefix_stable_.write(index, make_float4(stable, 0.f));
        };
    };
    Kernel kernel = [&](Var<GIParam> param, Uint frame, Uint2 resolution) {
        Function::current()->require_ray_query_compute_workgroups();
        Uint2 pixel = reuse_pixel(resolution);
        $if(any(pixel >= resolution)) { $return(); };
        Uint index = pixel.x + pixel.y * resolution.x;
        const Uint2 screen = sample_pixel(pixel, frame);
        initialize(frame, screen);
        ReuseSampler reuse(screen, frame, ReuseSampler::Pass::Spatial);
        auto surface = read_pt_surface(index, frame);
        auto temporal = pipeline()->bindless_array().buffer_var<ReservoirCodec::storage_type>(reservoir_slot(0u));
        auto packed_input = field2d_view(temporal).read_at(index);
        auto packed_result = packed_input;
        $if(surface.valid && param.spatial != 0u) {
            auto input = ReservoirCodec::decode(packed_input);
            ReSTIRGIReservoirVar result;
            Interaction it = surface.it;
            auto resample = [&]() {
                Float selected_target = 0.f;
                Uint mask = 0u;
                Int selected = -1;
                Uint start = cast<uint>(reuse.next_1d() * 8192.f);
                Uint count = select(param.spatial != 0u, min(param.N, 32u), 0u);
                // Small displacements preserve overlap of narrow refraction lobes.
                Float radius = select(surface.transmission_path(),
                                      min(param.s_radius, select(surface.transmission_receiver(), 5.f, 10.f)),
                                      param.s_radius);
                if (half_resolution()) radius *= .5f;
                auto neighbor_pixel = [&](const Uint &i) {
                    Float2 offset = neighbors_.read((start + i) & 8191u) * radius;
                    return clamp(make_int2(pixel) + make_int2(round(offset)), make_int2(0), make_int2(resolution) - 1);
                };
                // All forward targets share the receiver. Bias correction uses each source material.
                surface.with_evaluator(sampled_wavelengths(), [&](const MaterialEvaluator &bsdf) {
                    selected_target = target(surface, input, &bsdf);
                    $if(input.M != 0u) { (void)restir_gi::combine(result, input, .5f, selected_target); };
                    $for(Uint i = 0u; i < count; ++i) {
                        Int2 p = neighbor_pixel(i);
                        Uint n = cast<uint>(p.x) + cast<uint>(p.y) * resolution.x;
                        // Rounding or edge clamping can return the already streamed center.
                        $if(n == index) { $continue; };
                        auto neighbor_surface = read_pt_surface(n, frame);
                        $if(!similar(surface, neighbor_surface, param.s_dot, param.s_depth, surface.depth)) { $continue; };
                        auto neighbor = read(n, 0u);
                        $if(neighbor.M == 0u) { $continue; };
                        Float J = restir_gi::jacobian(restir_gi::native_offset_origin(it.pos, it.ng), restir_gi::native_offset_origin(neighbor_surface.it.pos, neighbor_surface.it.ng), neighbor.sample.sp->position(), neighbor.sample.sp->normal());
                        $if(!restir_gi::validate_jacobian(J)) { $continue; };
                        Float p_hat = target(surface, neighbor, &bsdf);
                        mask |= 1u << i;
                        Bool picked = restir_gi::combine(result, neighbor, reuse.next_1d(), p_hat * J);
                        selected = select(picked, cast<int>(i), selected);
                        selected_target = select(picked, p_hat, selected_target);
                    };
                });
                if (bias_correction >= 1u) {
                    Float pi = selected_target, sum = selected_target * cast<float>(input.M);
                    // Visit the accepted neighbors in the original ascending order.
                    $loop {
                        $if(mask == 0u) { $break; };
                        Uint i = ocarina::firstbitlow(mask);
                        mask &= mask - 1u;
                        Int2 p = neighbor_pixel(i);
                        Uint n = cast<uint>(p.x) + cast<uint>(p.y) * resolution.x;
                        auto neighbor_surface = read_pt_surface(n, frame);
                        auto neighbor = read(n, 0u);
                        Interaction n_it = neighbor_surface.it;
                        Float p_hat = target(neighbor_surface, result);
                        if (bias_correction == 3u) {
                            $if(p_hat > 0.f) {
                                p_hat *= cast<float>(!restir_gi::native_occluded(n_it, result.sample.sp->position(), restir_gi_materials(), sampled_wavelengths()));
                            };
                        }
                        pi = select(selected == cast<int>(i), p_hat, pi);
                        sum += p_hat * cast<float>(neighbor.M);
                    };
                    restir_gi::finalize(result, pi, sum * selected_target);
                } else {
                    restir_gi::finalize(result, 1.f, selected_target * cast<float>(result.M));
                }
            };
            resample();
            packed_result = ReservoirCodec::encode(result);
            // Principled can reorient a two-sided shading frame during evaluation.
            // Final shading must start from the original decoded receiver.
            surface.it.shading = it.shading;
        };
        auto history = pipeline()->bindless_array().buffer_var<ReservoirCodec::storage_type>(reservoirs_.index_var() + 1u);
        // Shade with the spatial winner once. Feeding it back into history
        // spreads bright paths across silhouettes over successive frames.
        field2d_view(history).write_at(index, packed_input);
        Float3 radiance = make_float3(0.f);
        if (retain_raw_) radiance = restir_gi_bypass_.read(index).xyz();
        Float3 specular = radiance;
        Float3 diffuse_result = make_float3(0.f), specular_result = make_float3(0.f);
        Bool shaded = false;
        Float hit_distance = 0.f;
        $if(surface.valid) {
            const auto &it = surface.it;
            auto selected = ReservoirCodec::decode(packed_result);
            $if(selected.M != 0u && length_squared(selected.sample.sp->position() - it.pos) > 0.f) {
                Float3 direction = restir_gi::reconnection_direction(it, selected.sample.sp->position());
                hit_distance = length(selected.sample.sp->position() - it.pos);
                auto evaluated = surface.evaluate(direction, sampled_wavelengths());
                Float3 f = evaluated.diffuse + evaluated.specular;
                Float3 li = selected.sample.Lo.as_vec3() * selected.weight;
                $if(param.restir_gi_final_visibility != 0u) {
                    li *= cast<float>(!restir_gi::native_occluded(it, selected.sample.sp->position(), restir_gi_materials(), sampled_wavelengths()));
                };
                // Only a usable reservoir needs the fresh sample for final MIS.
                auto fresh = candidate(index, it);
                Float selected_weight = 1.f, initial_weight = 0.f;
                Float3 fresh_diffuse = make_float3(0.f), fresh_specular = make_float3(0.f);
                Float initial_distance = 0.f;
                $if(param.restir_gi_final_mis != 0u && fresh.M != 0u) {
                    // ReSTIR GIFinalShading partitions each sampled direction
                    // using true/roughened BRDF response, never proposal PDFs.
                    if (half_mis) {
                        selected_weight = .5f;
                    } else {
                        Float3 rough_f = surface.f_roughness_clamp(.2f, direction, sampled_wavelengths());
                        selected_weight = 1.f - restir_gi::mis_initial_weight(f, rough_f);
                    }
                    Bool fresh_valid = half_mis ? fresh.M != 0u : fresh.weight > 0.f;
                    $if(fresh_valid && length_squared(fresh.sample.sp->position() - it.pos) > 0.f) {
                        Float3 fresh_direction = restir_gi::reconnection_direction(it, fresh.sample.sp->position());
                        initial_distance = length(fresh.sample.sp->position() - it.pos);
                        auto fresh_evaluated = surface.evaluate(fresh_direction, sampled_wavelengths());
                        Float3 fresh_f = fresh_evaluated.diffuse + fresh_evaluated.specular;
                        fresh_diffuse = fresh_evaluated.diffuse;
                        fresh_specular = fresh_evaluated.specular;
                        if (half_mis) {
                            initial_weight = .5f;
                        } else {
                            Float3 fresh_rough_f = surface.f_roughness_clamp(.2f, fresh_direction, sampled_wavelengths());
                            initial_weight = restir_gi::mis_initial_weight(fresh_f, fresh_rough_f);
                        }
                    };
                };
                Float3 fresh_li = fresh.sample.Lo.as_vec3() * fresh.weight * initial_weight;
                diffuse_result = evaluated.diffuse * li * selected_weight + fresh_diffuse * fresh_li;
                specular_result = evaluated.specular * li * selected_weight + fresh_specular * fresh_li;
                Float3 prefix = restir_gi_prefix_aux_.read(half_resolution() ? sample_index(screen) : index).prefix_throughput.as_vec3();
                diffuse_result *= prefix;
                specular_result *= prefix;
                Bool invalid = any(ocarina::isnan(diffuse_result)) || any(ocarina::isinf(diffuse_result)) ||
                               any(ocarina::isnan(specular_result)) || any(ocarina::isinf(specular_result));
                diffuse_result = select(invalid, make_float3(0.f), diffuse_result);
                specular_result = select(invalid, make_float3(0.f), specular_result);
                // Receiver-independent Lo receives the current prefix once.
                radiance += diffuse_result + specular_result;
                if (lobes) specular += specular_result;
                if (mis_distance_only) {
                    // GI diagnostic: retain native RGB weights and replace only
                    // the final distance by the exact previous half-MIS rule.
                    $if(param.restir_gi_final_mis != 0u) {
                        Float legacy_initial_distance = 0.f;
                        $if(fresh.M != 0u && length_squared(fresh.sample.sp->position() - it.pos) > 0.f) {
                            legacy_initial_distance = length(fresh.sample.sp->position() - it.pos);
                        };
                        hit_distance = .5f * hit_distance + .5f * legacy_initial_distance;
                    };
                } else {
                    hit_distance = hit_distance * selected_weight + initial_distance * initial_weight;
                }
                shaded = true;
            };
        };
        if (half_resolution()) {
            const auto output = half_signals();
            Uint plane = restir_gi::pt_prefix_aux_plane(prefix_aux(sample_index(screen)));
            $if(plane < StablePlaneCount && shaded) {
                output.write(index, plane,
                    restir_gi::native_reblur_commit(output.read_diffuse(index, plane), diffuse_result, hit_distance),
                    restir_gi::native_reblur_commit(output.read_specular(index, plane), specular_result, hit_distance));
            };
        } else if (native_reblur) {
            finish(param, frame, pixel, index, shaded, diffuse_result, specular_result, hit_distance);
        }
        write_radiance(index, make_float4(radiance, 1.f));
        if (lobes) {
            $if(param.precise_lobes != 0u) {
                Float4 direct = make_float4(0.f), di_specular = make_float4(0.f);
                Float3 bypass = make_float3(0.f);
                $if(param.denoiser_di_active != 0u) {
                    direct = frame_buffer().denoiser_di_specular().read(index);
                    di_specular = make_float4(frame_buffer().denoiser_gi_specular().read(index).xyz(), direct.w);
                    bypass = frame_buffer().denoiser_di_bypass().read(index).xyz();
                };
                auto merged = denoiser_signals::merge_restir_lobes(direct.xyz(), radiance, di_specular,
                    make_float4(specular, hit_distance), bypass, param.denoiser_di_factor,
                    param.denoiser_gi_factor, make_float4(0.f), make_float4(0.f), make_float4(0.f));
                frame_buffer().denoiser_diffuse().write(index, merged.diffuse);
                frame_buffer().denoiser_specular().write(index, merged.specular);
                frame_buffer().denoiser_bypass().write(index, merged.bypass);
                frame_buffer().denoiser_di_specular().write(index, di_specular);
            };
            frame_buffer().denoiser_gi_specular().write(index, make_float4(specular, hit_distance));
        }
    };
    kernel.function()->set_block_dim(8u, 8u, 1u);
    ocarina::gpu::MaterialCompileBatch::submit(device(), spatial_shader_, std::move(kernel), native_reblur ? "ReSTIR GI spatial resampling and DI + GI final shading"
                                                            : "ReSTIR GI spatial resampling and final shading", {.reuse_static_program = true});
    if (half_resolution()) {
        Kernel resolve = [&](Var<GIParam> param, Uint frame, Uint2 grid, Uint settled) {
            const Uint2 pixel = dispatch_idx().xy();
            const Uint index = dispatch_id();
            initialize(frame, pixel);
            upsample(pixel, index, frame, grid, settled != 0u);
            finish(param, frame, pixel, index, Bool{false}, make_float3(0.f), make_float3(0.f), Float{0.f});
        };
        // The gather and direct shading share one kernel. Keep adjacent
        // pixels together in a single warp for the RELAX path.
        if (preserve_support) resolve.function()->set_block_dim(16u, 2u, 1u);
        else resolve.function()->set_block_dim(8u, 8u, 1u);
        resolve_shader_ = device().compile(resolve, "ReSTIR GI upsample and DI final shading", {.reuse_static_program = true});
        resolve_shader_.prewarm_compute();
    } else {
        resolve_shader_ = {};
    }
}

static Float glossy_tolerance(const Float &roughness, const Bool &settled) {
    // Once history has settled, match the normal cone to
    // the lobe width (1 - cos(alpha) ~ alpha^2 / 2). In motion keep support.
    Float alpha = roughness * roughness;
    Float cone = .5f * max(.002f, alpha * alpha);
    Float tolerance = max(.01f, roughness * .2f);
    return select(settled, min(cone, tolerance), tolerance);
}

// Gather from separate GI planes. Reading in-place while adding full-rate DI
// would race neighboring pixels and count their direct illumination again.
void ReSTIRGI::upsample(const Uint2 &pixel, const Uint &index, const Uint &frame, const Uint2 &grid,
                        const Bool &settled) const noexcept {
    const auto storage = prefix_storage();
    const auto input = half_signals();
    const bool relax = uses_relax();
    const Uint4 header = storage.headers.read(index);
    const Float2 coord = (make_float2(pixel) - make_float2(gi_phase(frame))) * .5f;
    const Int2 base = make_int2(floor(coord));
    const Float2 t = coord - floor(coord);
    $for(Uint plane = 0u; plane < StablePlaneCount; ++plane) {
        Float4 diffuse = make_float4(0.f), specular = make_float4(0.f);
        Uint branch = header[plane];
        $if(branch != restir_gi::PrefixInvalid && branch != restir_gi::PrefixQueued) {
            const auto center = storage.read(plane, index);
            Float wd = 0.f, ws = 0.f;
            Float roughness = center.direction_vertex.w;
            Float tolerance = glossy_tolerance(roughness, settled);
            $for(Uint tap = 0u; tap < 4u; ++tap) {
                Uint2 offset = make_uint2(tap & 1u, tap >> 1u);
                Float weight = select(offset.x == 0u, 1.f - t.x, t.x) *
                               select(offset.y == 0u, 1.f - t.y, t.y);
                $if(weight == 0.f) { $continue; };
                Uint2 cell = cast<uint2>(clamp(base + make_int2(offset), make_int2(0), make_int2(grid) - 1));
                Uint source = sample_index(sample_pixel(cell, frame));
                Uint4 other = storage.headers.read(source);
                $if(other[plane] != branch) { $continue; };
                const auto neighbor = storage.read(plane, source);
                $if(restir_gi::pt_prefix_guide_valid(center) != restir_gi::pt_prefix_guide_valid(neighbor)) { $continue; };
                Float glossy = 1.f;
                Float3 diffuse_ratio = make_float3(1.f);
                $if(restir_gi::pt_prefix_guide_valid(center)) {
                    // Reconstruct irradiance in the center's material domain.
                    // Match the guide floor from Build and leave hit distance alone.
                    diffuse_ratio = clamp(center.throughput_flags.xyz() / max(neighbor.throughput_flags.xyz(), make_float3(.04f)), .25f, 4.f);
                    Float z = center.virtual_position.w;
                    Float dz = abs(neighbor.virtual_position.w - z) / max(abs(z), 1e-5f);
                    Float cosine = saturate(dot(center.origin_distance.xyz(), neighbor.origin_distance.xyz()));
                    Float dr = abs(roughness - neighbor.direction_vertex.w);
                    weight *= saturate(1.f - 32.f * dz) * saturate(5.f * cosine - 4.f);
                    // For RELAX, use same-surface history instead of a different instance.
                    weight *= select(center.hit_words.x == neighbor.hit_words.x, 1.f, relax ? 0.f : 1e-4f);
                    glossy = saturate(1.f - 4.f * dr) *
                             saturate(1.f - (1.f - cosine) / tolerance);
                };
                Uint address = cell.x + cell.y * grid.x;
                diffuse += input.read_diffuse(address, plane) * make_float4(diffuse_ratio, 1.f) * weight;
                specular += input.read_specular(address, plane) * (weight * glossy);
                wd += weight;
                ws += weight * glossy;
            };
            diffuse /= max(wd, 1e-8f);
            specular /= max(ws, 1e-8f);
            if (relax) {
                // RELAX does not track diffuse distance. Mark missing GI support
                // separately from a valid zero-radiance sample, even after DI.
                diffuse.w = select(wd <= 1e-8f, -2.f, select(ws <= 1e-8f, -1.f, diffuse.w));
            }
        };
        storage.denoiser.write(index, plane, diffuse, specular);
    };
}

void ReSTIRGI::reset_history() noexcept {
    stationary_frames_ = 0u;
    previous_frame_ = InvalidUI32;
    previous_jitter_ = InvalidUI32;
}

void ReSTIRGI::allocate_reservoirs() noexcept {
    const size_t count = size_t(extent_.x) * extent_.y;
    const bool registered = reservoirs_.has_registered();
    // Layout: [position 0 | tiled DI 0 | tiled DI 1 | position 1 | GI history].
    const bool shared = !retain_raw_;
    const size_t region = shared ? (di_position_count() * sizeof(uint4) +
        restir_di::reservoir_slice_size(pipeline()->resolution()) * sizeof(restir_di::Reservoir)) / sizeof(ReSTIRGIStorage) : 0u;
    const size_t history = shared ? 2u * region : count;
    reservoirs_.super() = device().create_field2d<ReSTIRGIReservoir>(extent_, Storage::Buffer,
        shared ? "ReSTIR DI geometry and reservoirs with GI scratch and history" : "ReSTIR GI SDK32 reservoirs x2",
        history + count);
    reservoirs_.register_self(0u, count);
    if (registered) reservoirs_.register_view_index(1u, history, count);
    else reservoirs_.register_view(history, count);
    // Slots 0/2 address the retired DI region for odd/even frames. Outside
    // shared mode both resolve to the same scratch, including live switches.
    if (registered) reservoirs_.register_view_index(2u, region, count);
    else reservoirs_.register_view(region, count);
    vector<ReSTIRGIStorage> empty(shared ? count : count * 2u);
    reservoirs_.view(shared ? history : 0u).upload_immediately(empty.data());
}

void ReSTIRGI::allocate_receivers() noexcept {
    const size_t stride = compact_receivers_ ? sizeof(ReSTIRGIBaseSurface) : sizeof(ReSTIRGIPTSurface);
    size_t count = size_t(extent_.x) * extent_.y * (stride / sizeof(uint));
    // Split ReBLUR borrows the retired receiver slice for full-size guides.
    if (half_resolution() && split_native_reblur()) {
        count = std::max(count, size_t(pipeline()->pixel_num()) * (sizeof(reblur::CompactGuide) / sizeof(uint)));
    }
    const bool surface_registered = surfaces_.has_registered();
    surfaces_.super() = device().create_field2d<uint>(extent_, Storage::Buffer, compact_receivers_
        ? "ReSTIR GI Principled receiver72 x2" : "ReSTIR GI Principled receiver88 x2", count * 2u);
    surfaces_.register_self(0u, count);
    if (surface_registered) surfaces_.register_view_index(1u, count, count);
    else surfaces_.register_view(count, count);
    vector<uint> empty_surfaces(count * 2u);
    surfaces_.upload_immediately(empty_surfaces.data());
}

void ReSTIRGI::resize_reuse_buffers(uint2 resolution) noexcept {
    extent_ = sampling_extent(resolution);
    const uint count = extent_.x * extent_.y;
    OC_INFO_FORMAT("ReSTIR GI grid {}x{}, full {}x{}", extent_.x, extent_.y, resolution.x, resolution.y);
    allocate_reservoirs();
    allocate_receivers();
    const char *validation = std::getenv("VISION_GI_PT_VALIDATE_OUTPUT");
    if (validation && *validation) {
        references_.super() = device().create_buffer<ReSTIRGIPTReference>(count, "GI validation original Interaction only");
        references_.register_self();
    }
    reset_history();
}

void ReSTIRGI::prepare_reuse_buffers(bool layout_changed) noexcept {
    const uint2 resolution = pipeline()->resolution();
    if (!reservoirs_.has_registered() || sampling_grid_changed()) {
        resize_reuse_buffers(resolution);
    } else if (layout_changed) {
        allocate_receivers();
        reset_history();
    }
    if (!neighbors_.has_registered()) {
        vector<float2> values;
        values.reserve(8192u);
        float u = .5f, v = .5f;
        constexpr float phi = 1.f / 1.3247179572447f;
        while (values.size() < 8192u) {
            u += phi; v += phi * phi;
            if (u >= 1.f) u -= 1.f;
            if (v >= 1.f) v -= 1.f;
            float x = u - .5f, y = v - .5f;
            if (x * x + y * y > .25f) continue;
            values.push_back(make_float2(float(int(x * 250.f)), float(int(y * 250.f))) / 127.f);
        }
        neighbors_.super() = device().create_buffer<float2>(8192u, "ReSTIR GI SDK neighbor offsets");
        neighbors_.register_self();
        neighbors_.upload_immediately(values.data());
    }
}

void ReSTIRGI::compile_pt_validation() noexcept {
    pt_validation_pending_ = false;
    const char *output = std::getenv("VISION_GI_PT_VALIDATE_OUTPUT");
    if (!output || !*output) return;
    constexpr uint samples = 2048u;
    MaterialDesc fixture_desc;
    fixture_desc.init(ParameterSet(DataWrap::parse(R"({"type":"principled_bsdf","param":{
        "color":[0.61,0.37,0.19],"roughness":0.43,"metallic":0.23,"ior":1.53,
        "anisotropic":0.41,"spec_tint":[0.81,0.93,0.67],
        "sheen_weight":0.17,"sheen_roughness":0.48,"sheen_tint":[0.73,0.31,0.59],
        "coat_weight":0.21,"coat_roughness":0.37,"coat_ior":1.47,"coat_tint":[0.83,0.71,0.63],
        "transmission_weight":0.29}})")));
    auto fixture = Material::create_root(fixture_desc);
    fixture->prepare();
    pt_validation_output_ = device().create_buffer<float4>(samples, "GI packed Principled numerical validation only");
    Kernel kernel = [&](Uint frame) {
        Uint index = (dispatch_id() * 15485863u) % (extent_.x * extent_.y);
        Uint2 pixel = make_uint2(index % extent_.x, index / extent_.x);
        initialize(frame, pixel);
        auto surface = read_pt_surface(index, frame);
        auto reference = pipeline()->bindless_array().buffer_var<ReSTIRGIPTReference>(references_.index_var());
        auto saved = reference.read(index);
        auto reference_surface = restir_gi::unpack_pt_reference(saved);
        Float4 result = make_float4(0.f);
        $if(surface.valid) {
            auto original = geometry().compute_surface_interaction(reference_surface.hit, true);
            original.wo = reference_surface.it.wo;
            Float3 f0 = make_float3(0.f), f1 = make_float3(0.f);
            Float p0 = 0.f, p1 = 0.f, f_error = 0.f, p_error = 0.f;
            Bool finite = true;
            Float3 sampled = make_float3(saved.fields[4].w, saved.fields[11].w, saved.fields[12].w);
            std::array<Float3, 3> directions{normalize(surface.normal + make_float3(.17f, .23f, .31f)),
                -surface.normal, select(length_squared(sampled) > 0.f, sampled, surface.normal)};
            for (uint i = 0u; i < directions.size(); ++i) {
                scene().materials().dispatch(original.material_id(), [&](const Material *material) {
                    auto bsdf = material->create_evaluator(original, sampled_wavelengths());
                    auto e = bsdf.evaluate(original.wo, directions[i], MaterialEvalMode::All);
                    f0 = spectrum()->linear_srgb(e.f, sampled_wavelengths()); p0 = e.pdf();
                });
                {
                    gi_principled::CompilationScope decode{true};
                    surface.load_parameters();
                    scene().materials().dispatch(surface.it.material_id(), [&](const Material *material) {
                        auto bsdf = material->create_evaluator(surface.it, sampled_wavelengths());
                        auto e = bsdf.evaluate(surface.it.wo, directions[i], MaterialEvalMode::All);
                        f1 = spectrum()->linear_srgb(e.f, sampled_wavelengths()); p1 = e.pdf();
                    });
                }
                Float3 error = abs(f0 - f1) / (make_float3(1.f) + abs(f0));
                f_error = max(f_error, max(error.x, max(error.y, error.z)));
                p_error = max(p_error, abs(p0 - p1) / (1.f + abs(p0)));
                finite &= !any(ocarina::isnan(f0)) && !any(ocarina::isinf(f0)) &&
                          !any(ocarina::isnan(f1)) && !any(ocarina::isinf(f1)) &&
                          !ocarina::isnan(p0) && !ocarina::isinf(p0) && !ocarina::isnan(p1) && !ocarina::isinf(p1);
            }
            result = make_float4(f_error, p_error, select(finite, 1.f, 0.f), 1.f);
        };
        // Last32 rows exercise every child independently, including sheen,
        // coat, anisotropy, F82 tint and transmission absent in many scenes.
        $if(dispatch_id() >= 2016u) {
            restir_gi::PTSurfaceView test;
            test.it.pos = make_float3(0.f); test.depth = 1.f; test.plane_hash = 1u;
            test.it.ng = make_float3(0.f, 0.f, 1.f);
            test.it.shading.x = make_float3(1.f, 0.f, 0.f);
            test.it.shading.y = make_float3(0.f, 1.f, 0.f);
            test.it.shading.z = test.it.ng;
            Float x = (cast<float>(dispatch_id() - 2016u) - 15.5f) / 32.f;
            test.it.wo = normalize(make_float3(x, .27f, .8f));
            Float3 wi = normalize(make_float3(-.21f, x, select((dispatch_id() & 1u) != 0u, -.75f, .75f)));
            std::array<Float4, 6> expected{make_float4(0.f),make_float4(0.f),make_float4(0.f),
                                         make_float4(0.f),make_float4(0.f),make_float4(0.f)};
            {
                gi_principled::CompilationScope capture{false};
                auto bsdf = fixture->create_evaluator(test.it, sampled_wavelengths());
                for (uint i = 0u; i < 6u; ++i) test.parameters[i] = gi_principled::row(i);
                test.valid = gi_principled::captured(test.it.material_id());
                bsdf.dispatch([&](const Lobe *root) {
                    const auto *set = root->prepared_lobe_set();
                    OC_ASSERT(set && set->lobe_num() == 6u);
                    set->for_each([&](const WeightedLobe &lobe, uint i) {
                        auto e = lobe->evaluate(test.it.wo, wi, MaterialEvalMode::All, BxDFFlag::All, Radiance);
                        expected[i] = make_float4(e.f.vec3() * lobe.weight(), e.pdf() * lobe.sample_weight());
                    });
                });
            }
            auto decoded = restir_gi::unpack_pt_surface(restir_gi::pack_pt_surface(test));
            Float fe = 0.f, pe = 0.f; Bool finite = decoded.valid;
            Uint mask = 0u;
            {
                gi_principled::CompilationScope decode{true};
                decoded.load_parameters();
                auto bsdf = fixture->create_evaluator(decoded.it, sampled_wavelengths());
                bsdf.dispatch([&](const Lobe *root) {
                    root->prepared_lobe_set()->for_each([&](const WeightedLobe &lobe, uint i) {
                        auto e = lobe->evaluate(decoded.it.wo, wi, MaterialEvalMode::All, BxDFFlag::All, Radiance);
                        Float4 actual = make_float4(e.f.vec3() * lobe.weight(), e.pdf() * lobe.sample_weight());
                        Float4 error = abs(actual - expected[i]) / (1.f + abs(expected[i]));
                        fe = max(fe, max(error.x, max(error.y, error.z))); pe = max(pe, error.w);
                        finite &= !any(ocarina::isnan(actual)) && !any(ocarina::isinf(actual));
                        mask |= 1u << i;
                    });
                });
            }
            result = make_float4(fe, pe, select(finite, 1.f, 0.f), -cast<float>(mask));
        };
        pt_validation_output_.write(dispatch_id(), result);
    };
    pt_validation_ = device().compile(kernel, "GI compressed96B Principled six-lobe numerical validation only");
    pt_validation_pending_ = true;
}

CommandBatch ReSTIRGI::dispatch_reuse(uint frame, GIParam param) const noexcept {
    uint2 padded = make_uint2((extent_.x + 7u) & ~7u, (extent_.y + 7u) & ~7u);
    CommandBatch batch;
    batch << temporal_shader_(param, frame, extent_).dispatch(padded);
    batch << spatial_shader_(param, frame, extent_).dispatch(padded);
    if (half_resolution()) {
        const uint settled = uses_relax() && stationary_frames_ >= std::max(1u, max_age_);
        batch << resolve_shader_(param, frame, extent_, settled).dispatch(pipeline()->resolution());
    }
    if (pt_validation_pending_ && frame >= 2u) {
        pt_validation_pending_ = false;
        auto host = std::make_shared<vector<float4>>(2048u);
        const std::filesystem::path output{std::getenv("VISION_GI_PT_VALIDATE_OUTPUT")};
        batch << pt_validation_(frame).dispatch(2048u)
              << pt_validation_output_.download(host->data()) << synchronize();
        batch << [host, output, frame] {
            float f_error = 0.f, p_error = 0.f, fixture_f = 0.f, fixture_p = 0.f;
            uint valid = 0u, nonfinite = 0u, fixtures = 0u, lobe_mask = 0u;
            for (auto value : *host) {
                if (value.w == 0.f) continue;
                if (value.z == 0.f || !std::isfinite(value.x) || !std::isfinite(value.y)) ++nonfinite;
                if (value.w < 0.f) {
                    ++fixtures; lobe_mask |= uint(-value.w);
                    fixture_f = std::max(fixture_f, value.x); fixture_p = std::max(fixture_p, value.y);
                } else {
                    ++valid;
                    f_error = std::max(f_error, value.x); p_error = std::max(p_error, value.y);
                }
            }
            bool passed = valid > 0u && nonfinite == 0u && fixtures == 32u && lobe_mask == 63u &&
                          fixture_f <= .05f && fixture_p <= .05f;
            std::ofstream file{output};
            file << std::setprecision(9) << "{\n\"passed\":" << (passed ? "true" : "false")
                 << ",\n\"sampled_pixels\":2048,\n\"valid_receivers\":" << valid
                 << ",\n\"directions_per_receiver\":3,\n\"frame\":" << frame
                 << ",\n\"nonfinite_receivers\":" << nonfinite
                 << ",\n\"maximum_relative_F_error\":" << f_error
                 << ",\n\"maximum_relative_PDF_error\":" << p_error
                 << ",\n\"receiver_bytes\":" << sizeof(ReSTIRGIPTSurface)
                 << ",\n\"material_parameter_bytes\":36,\n\"fixture_cases\":" << fixtures
                 << ",\n\"fixture_lobe_mask\":" << lobe_mask
                 << ",\n\"fixture_maximum_relative_F_error\":" << fixture_f
                 << ",\n\"fixture_maximum_relative_PDF_error\":" << fixture_p
                 << ",\n\"lobe_coverage\":[\"Sheen\",\"Coat\",\"Metallic\",\"Trans\",\"Spec\",\"Diffuse\"]"
                 << ",\n\"scope\":\"Actual GPU compressed Principled cache versus original complete BSDF; scene quantization error recorded,32 moderate-direction fixtures independently check each lobe within5%; diagnostic timings excluded\"\n}\n";
        };
    }
    return batch;
}

void ReSTIRGI::download_storage(vector<GISample> &samples, vector<GIReservoir> &reservoirs) const noexcept {
    const uint count = extent_.x * extent_.y;
    samples.resize(count);
    vector<ReSTIRGICandidate> candidates(count);
    vector<float4> proposals(count);
    vector<ReSTIRGIStorage> packed(count * 2u);
    pipeline()->stream() << samples_.view().download(candidates.data())
                         << restir_gi_proposals_.view().download(proposals.data())
                         << reservoirs_.view(((previous_frame_ & 1u) ^ 1u) * di_region_size(), count).download(packed.data())
                         << reservoirs_.view(reservoirs_.size() - count, count).download(packed.data() + count)
                         << synchronize() << commit();
    // Preserve the GISample dump ABI, including zero position on a miss.
    for (uint i = 0; i < count; ++i) {
        auto &sample = samples[i];
        sample = GISample{};
        sample.sp.ng = candidates[i].ng;
        sample.Lo = candidates[i].Lo;
        if (sample.sp.valid()) sample.sp.set_position(proposals[i].xyz());
    }
    reservoirs.resize(count * 2u);
    for (uint i = 0; i < count * 2u; ++i) {
        const auto &words = packed[i].words;
        auto &value = reservoirs[i];
        value.C = float(words[3] & 255u);
        value.W = std::bit_cast<float>(words[5]);
        value.weight_sum = 0.f; // Native stores normalized W, not streaming S.
        value.sample.age = float((words[3] >> 8u) & 255u);
        for (uint c = 0; c < 3u; ++c) value.sample.sp.pos[c] = std::bit_cast<float>(words[c]);
        value.sample.sp.set_normal(unpack_gi_normal_host(words[6]));
        uint le = words[4] >> 18u;
        value.sample.Lo = {0.f, 0.f, 0.f};
        if (le != 0u) {
            float Y = std::exp2((float(le) + .5f) / 409.6f - 20.f);
            float u = (float((words[4] >> 9u) & 511u) + .5f) / 820.f;
            float v = (float(words[4] & 511u) + .5f) / 820.f;
            float inv = 1.f / (6.f * u - 16.f * v + 12.f);
            float x = 9.f * u * inv, y = 4.f * v * inv, s = Y / y;
            float X = s * x, Z = s * (1.f - x - y);
            value.sample.Lo = {std::max(3.240969941904522f * X - 1.537383177570094f * Y - .4986107602930032f * Z, 0.f),
                               std::max(-.9692436362808803f * X + 1.875967501507721f * Y + .04155505740717569f * Z, 0.f),
                               std::max(.05563007969699373f * X - .2039769588889765f * Y + 1.056971514242878f * Z, 0.f)};
        }
    }
}

ReSTIRGI::ReSTIRGI(IntegratorPtr integrator,
                   const vision::ParameterSet &desc)
    : ReSTIR(integrator, desc) {
    resolution_divisor_ = desc["resolution_divisor"].as_uint(1u);
    OC_ERROR_IF(resolution_divisor_ != 1u && resolution_divisor_ != 2u, "GI resolution_divisor must be 1 or 2.");
    const string backend = desc["backend"].as_string("restir_gi");
    if (backend != "restir_gi") {
        unsupported_backend_ = "Unsupported ReSTIR GI backend '" + backend + "'. Expected restir_gi.";
    }
    spatial_.sample_num = spatial_.open ? desc["spatial"]["sample_num"].as_uint(3u) : 1u;
    // Keep more temporal candidates, but reject spatial reuse across depth and normal edges.
    temporal_.limit = desc["temporal"]["history_limit"].as_uint(10u);
    temporal_.depth_threshold = desc["temporal"]["depth"].as_float(.08f);
    spatial_.theta = desc["spatial"]["theta"].as_float(30.f);
    spatial_.depth_threshold = desc["spatial"]["depth"].as_float(.08f);
}

void ReSTIRGI::compile(bool refresh_lighting) noexcept {
    ocarina::switch_profile::Scope profile{"ReSTIR.GI.compile", "compile"};
    backend_error_.clear();
    if (!unsupported_backend_.empty()) {
        backend_error_ = unsupported_backend_;
        return;
    }
    if (scene().process_mediums() || spectrum()->dimension() != 3u) {
        backend_error_ = scene().process_mediums()
            ? "ReSTIR GI does not support participating media" : "ReSTIR GI requires an RGB spectrum";
        return;
    }
    if (native_reblur_enabled_) prepare_native_reblur_buffers();
    if (!restir_gi_materials_) restir_gi_materials_ = make_shared<restir_gi::StandardMaterialInputs>();
    restir_gi_materials_->prepare();
    bool compact = !std::getenv("VISION_GI_PT_VALIDATE_OUTPUT") && !std::getenv("VISION_EVAL_DEBUG_DIR");
    if (compact) {
        scene().materials().for_each_instance([&](const SP<Material> &material) {
            const auto *layers = dynamic_cast<const gi_principled::ReceiverLayers *>(material.get());
            if (!layers || layers->uses_sheen_or_coat()) compact = false;
        });
    }
    // A topology edit at the same extent can change the live lobe set.
    const bool layout_changed = compact != compact_receivers_;
    // A whole-pipeline compile can follow light or topology replacement.
    // Revalidate lights and rebuild the diagnostic buffers after the scene is rebound.
    const bool refresh = refresh_lighting || !restir_gi_lights_;
    if (refresh) {
        if (!restir_gi_lights_) restir_gi_lights_ = make_shared<restir_gi::NativeLightSampler>();
        try {
            restir_gi_lights_->prepare();
        } catch (const std::runtime_error &error) {
            backend_error_ = error.what();
            restir_gi_lights_.reset();
            return;
        }
    }
    if (refresh || layout_changed) {
        compact_receivers_ = compact;
        prepare_reuse_buffers(layout_changed);
        // These buffers register bindless views after the pipeline's prepare-time upload.
        pipeline()->upload_bindless_array();
    }
    // Shared Fill and Final capture DI buffers once DI has prepared its lights.
    if (!native_reblur_enabled()) compile_initial_samples();
    if (compact_receivers_) {
        OC_INFO("GI receiver evaluation: inactive Sheen and Coat, packed 72B receiver, 20B sampled numeric parameters");
    } else {
        OC_INFO("GI receiver evaluation: full Principled six-lobe MaterialEvaluator, packed 88B receiver, 36B sampled numeric parameters");
    }
    compile_temporal();
    // With shared planes, DI finishes compilation once its resources are bound.
    if (!native_reblur_enabled()) compile_spatial();
    compile_pt_validation();
    OC_INFO("ReSTIR GI active: shared ordinary PT, complete BSDF, private proposals, packed32 reservoirs, temporal/spatial reuse");
}

namespace {
void gi_signal_switch_plane(PTPathCapture &capture, Uint &current_plane,
                            const Uint &plane, const Uint &bounce) {
    current_plane = plane;
    capture.signal_bounce = bounce;
    capture.signal_hit_distance = 0.f;
    // The delta-only flag belongs to the whole path and survives plane switches.
}

void gi_signal_commit(Float4 &diffuse, Float4 &specular, const Float3 &secondary,
                       const Float &hit_distance, const Bool &base_diffuse) {
    // Native CommitDenoiserRadiance merges the whole secondaryL once, using
    // the final sampleHitT even when early delta suffix vertices emitted.
    $if(base_diffuse) {
        diffuse = restir_gi::native_reblur_commit(diffuse, secondary, hit_distance);
    } $else {
        specular = restir_gi::native_reblur_commit(specular, secondary, hit_distance);
    };
}

void gi_signal_commit_visit(Float4 &committed_diffuse, Float4 &committed_specular,
                             Float4 &base_diffuse, Float4 &base_specular, Float3 &secondary,
                             const Float &hit_distance, const Bool &scatter_diffuse) {
    gi_signal_commit(base_diffuse, base_specular, secondary, hit_distance, scatter_diffuse);
    committed_diffuse = restir_gi::native_reblur_commit(committed_diffuse, Float3{base_diffuse.xyz()}, base_diffuse.w);
    committed_specular = restir_gi::native_reblur_commit(committed_specular, Float3{base_specular.xyz()}, base_specular.w);
    base_diffuse = make_float4(0.f); base_specular = make_float4(0.f); secondary = make_float3(0.f);
}

void gi_signal_commit_buffer_visit(const restir_gi::NativeReblurStorage &storage,
                                   const Uint &pixel, const Uint &plane,
                                   Float4 &base_diffuse, Float4 &base_specular, Float3 &secondary,
                                   const Float &hit_distance, const Bool &scatter_diffuse) {
    Float4 diffuse = storage.read_diffuse(pixel, plane);
    Float4 specular = storage.read_specular(pixel, plane);
    gi_signal_commit_visit(diffuse, specular, base_diffuse, base_specular, secondary, hit_distance, scatter_diffuse);
    // Keep the existing float32 accumulation. Native packs FP16 here, but that
    // would change the signal values and confound this retained-state test.
    storage.write(pixel, plane, diffuse, specular);
}

}// namespace

void ReSTIRGI::compile_initial_samples(const AreaLightPoint &area_point) noexcept {
    ocarina::switch_profile::Scope profile{"GI.initial.compile", "compile"};
    const char *nee_diagnostic = std::getenv("VISION_GI_NEE_DIAGNOSTIC");
    OC_ERROR_IF(nee_diagnostic && string_view(nee_diagnostic) != "1x1",
                "Standard ReSTIR GI currently supports NEE 1x1 only.");
    OC_ERROR_IF(scene().process_mediums(), "Standard ReSTIR GI does not support participating media.");
    OC_ERROR_IF(spectrum()->dimension() != 3u, "Standard ReSTIR GI requires RGB rendering.");
    OC_INFO("GI NEE diagnostic: 1x1, candidates=1, full_samples=1, visibility=true");
    OC_INFO("GI candidate transport: shared ordinary PT, full MaterialEvaluator, camera_path=true, single_reservoir=true, full_rate=true, NEE=1/1");
    OC_INFO_FORMAT("ReSTIR GI candidate transport: backend=restir_gi, native_transport=false, max_candidates_per_pixel=1, NEE_candidates_per_shadow=1, NEE_shadow_samples=1, RR=ordinary immediate, max_surface_depth={}, suffix_depth={}, terminal_endpoint=emission only, BSDF=complete Corona",
                   integrator()->suffix_depth() + 1u, integrator()->suffix_depth());
    OC_INFO("ReSTIR GI private stable planes: count=3, max_vertex_depth=5, primary_replacement=true, incident_Lo=unweighted, shared_ReSTIR_DI_primary=true");
    OC_INFO("ReSTIR GI glass policy: complete pure RGB dielectric, roughness^2<0.0064 ideal delta, exact Fresnel, thick sqrt tint per interface, occupied-slot transmission continuation; ordinary PT/ReSTIR DI unchanged");
    OC_INFO("ReSTIR GI stable emission: continuous first reflection owned by DI; first transmission and uncovered delta reflection retained by PT/Build exactly once");
    const bool count_work = path_cost::enabled();
    const char *cost_override = std::getenv("VISION_GI_EXPORT_COST");
    const string_view cost_mode = cost_override && *cost_override ? string_view{cost_override} : string_view{"full"};
    const array<string_view, 9> cost_modes{"full", "no-distance", "no-aux", "no-guides", "no-surface",
                                         "no-endpoint", "no-radiance", "no-observer", "plain"};
    uint cost_rank = 0u;
    if (cost_mode == "zero-surface") cost_rank = 3u;
    else if (cost_mode == "zero-material") cost_rank = 0u;
    else if (cost_mode == "plain-output48" || cost_mode == "plain-no-bridge" ||
             cost_mode == "plain-output48-no-bridge") cost_rank = 8u;
    else if (cost_mode != "no-distance-math") {
        while (cost_rank < cost_modes.size() && cost_modes[cost_rank] != cost_mode) ++cost_rank;
        OC_ERROR_IF(cost_rank == cost_modes.size(), "Unknown GI export cost diagnostic.");
    }
    const bool skip_distance = cost_rank >= 1u, skip_aux = cost_rank >= 2u, skip_guides = cost_rank >= 3u;
    const bool skip_surface = cost_rank >= 4u, skip_endpoint = cost_rank >= 5u;
    const bool skip_radiance = cost_rank >= 6u, skip_observer = cost_rank >= 7u;
    const bool no_parameter_bridge = cost_mode == "plain-no-bridge" || cost_mode == "plain-output48-no-bridge";
    OC_INFO_FORMAT("GI export cost mode={}, production={}", cost_mode, cost_mode == "full");
    const char *signal_cost_override = std::getenv("VISION_GI_SIGNAL_COST");
    const string_view signal_cost_mode = signal_cost_override && *signal_cost_override
        ? string_view{signal_cost_override} : string_view{"optimized-buffer"};
    const bool reuse_signal_distance = signal_cost_mode == "reuse-distance" || signal_cost_mode == "optimized" ||
                                       signal_cost_mode == "optimized-buffer" || signal_cost_mode == "optimized-native";
    const bool stop_leaf_match = signal_cost_mode == "stop-leaf-match" || signal_cost_mode == "optimized" ||
                                 signal_cost_mode == "optimized-buffer" || signal_cost_mode == "optimized-native";
    const bool skip_signal_direct_fraction = signal_cost_mode == "skip-direct-fraction";
    const bool skip_signal_commit = signal_cost_mode == "no-commit";
    const bool buffer_signal_commit = signal_cost_mode == "buffer-commit" || signal_cost_mode == "optimized-buffer" ||
                                      signal_cost_mode == "optimized-native";
    const bool skip_dominant_signal_suffix = signal_cost_mode == "skip-dominant-suffix" ||
                                             signal_cost_mode == "optimized-native";
    const bool stop_zero_signal_branch = signal_cost_mode == "optimized-buffer" || signal_cost_mode == "optimized-native";
    OC_ERROR_IF(signal_cost_mode != "full" && !reuse_signal_distance && !stop_leaf_match &&
                !skip_signal_direct_fraction && !skip_signal_commit && !buffer_signal_commit && !skip_dominant_signal_suffix,
                "Unknown GI signal cost diagnostic.");
    const char *signal_override = std::getenv("VISION_GI_SIGNAL_DIAGNOSTIC");
    const string_view signal_mode = signal_override && *signal_override ? string_view{signal_override} : string_view{"full"};
    const bool native_signal_miss = signal_mode != "world-miss" && signal_mode != "half-mis-world-miss";
    OC_ERROR_IF(signal_mode != "full" && signal_mode != "half-mis" && signal_mode != "mis-distance-only" && native_signal_miss,
                "Unknown GI signal diagnostic.");
    OC_INFO_FORMAT("GI signal cost mode={}, reuse_distance={}, stop_leaf_match={}, direct_fraction={}, visit_commit={}, buffer_commit={}, dominant_suffix={}, stop_zero_branch={}",
                   signal_cost_mode, reuse_signal_distance, stop_leaf_match,
                   !skip_signal_direct_fraction, !skip_signal_commit, buffer_signal_commit,
                   !skip_dominant_signal_suffix, stop_zero_signal_branch);
    OC_INFO_FORMAT("GI signal diagnostic mode={}, native_miss={}", signal_mode, native_signal_miss);
    const char *endpoint_normal_override = std::getenv("VISION_GI_ENDPOINT_NORMAL");
    const string_view endpoint_normal_mode = endpoint_normal_override && *endpoint_normal_override
        ? string_view{endpoint_normal_override} : string_view{"shading-facing"};
    OC_ERROR_IF(endpoint_normal_mode != "geometric" && endpoint_normal_mode != "geometric-facing" &&
                endpoint_normal_mode != "shading-facing", "Unknown GI endpoint normal diagnostic.");
    // Without a normal input, gi_unoriented_shading_normal returns the
    // interpolated normal for every material. Skip the extra dispatch at
    // GI endpoints only when this holds for the entire compiled scene.
    bool mapped_normals = false;
    scene().materials().for_each_instance([&](const SP<Material> &material) {
        const auto *slot = material->input_slot("normal");
        mapped_normals |= material_program(material.get()) || (slot && slot->valid());
    });
    OC_INFO_FORMAT("GI endpoint normal diagnostic: mode={}, material_normal={}, native_grazing_adjust={}",
                   endpoint_normal_mode, endpoint_normal_mode == "shading-facing", endpoint_normal_mode == "shading-facing");
    OC_INFO_FORMAT("GI Fill transport: 1 spp, counters={}", count_work);
    const bool reuse_camera_hit = native_reblur_enabled() && signal_cost_mode == "optimized-buffer" &&
                                  signal_mode == "full" && cost_mode == "full";
    Kernel build = [&](Var<GBufferParam> gbuffer, Uint di_active,
                       Var<ReSTIRGICameraParam> camera) {
        gi_principled::CompilationScope parameters{false};
        // A missing Fill write must not inherit a previous frame's path count.
        if (count_work) path_work_counters_.write(dispatch_id(), path_cost::PathWorkCountersVar{});
        initial(sampler(), gbuffer.frame_index, spectrum());
        scene().sensor()->load_data();
        sampler()->load_data();
        integrator()->load_data();
        auto storage = prefix_storage();
        ReSTIRGIPrefixAuxVar aux;
        Float4 stable = restir_gi::build_pt_prefix(storage, *this, di_active, gbuffer,
                                                  skip_aux ? nullptr : &camera, aux, reuse_camera_hit);
        // Both Fill and REBLUR consume the same deterministic emission.
        field2d_view(storage.stable_radiance).write_at(dispatch_id(), cost_mode == "no-observer" ? make_float4(0.f) : stable);
        restir_gi_prefix_aux_.write(dispatch_id(), aux);
    };
    build.function()->set_block_dim(32u, 1u, 1u);
    ocarina::gpu::MaterialCompileBatch::submit(device(), restir_gi_prefix_build_, std::move(build), "ReSTIR GI stable plane build", {.reuse_static_program = true});
    // Specialize the same PT loop for pixels that cannot change stable planes.
    // Both dispatches read the immutable Build header and own disjoint pixels.
    auto fill = [&](const Uint &frame_index, const Uint &di_active, const Float &gi_factor,
                    const Uint &history_limit, bool camera_only) {
        gi_principled::CompilationScope parameters{false, !no_parameter_bridge};
        const Uint cell = dispatch_id();
        const Uint2 pixel = sample_pixel(dispatch_idx().xy(), frame_index);
        Uint index = half_resolution() ? sample_index(pixel) : cell;
        auto storage = prefix_storage();
        if (half_resolution()) {
            storage.pixel_count = pipeline()->pixel_num();
            storage.denoiser = half_signals();
        }
        Bool transmissive = false;
        Uint4 header = storage.headers.read(index, &transmissive);
        if (reuse_camera_hit) {
            $if(restir_gi::pt_prefix_camera_only(header) != Bool{camera_only}) { $return(); };
        }
        initialize(frame_index, pixel);
        integrator()->load_data();
        sampler()->set_seed(pixel, frame_index, PTParam{}.dimension_index);
        optional<path_cost::PathWorkCountersVar> work_counters;
        if (count_work) work_counters.emplace();
        if (cost_mode == "plain" || cost_mode == "plain-output48" ||
            cost_mode == "plain-no-bridge" || cost_mode == "plain-output48-no-bridge") {
            RadType3Var direct, specular;
            HitContext context{direct, specular};
            context.restir_shadow_connections = true;
            context.work_counters = work_counters ? &*work_counters : nullptr;
            RayState ray = frame_buffer().rays().read(index)->to_ray_state();
            Float3 total = integrator()->Li(ray, Float{1e16f}, integrator()->runtime_suffix_depth() + 1u,
                spectrum()->one(), false, context, *this);
            if (cost_mode == "plain-output48" || cost_mode == "plain-output48-no-bridge") {
                restir_gi_bypass_.write(index, make_float4(total, 1.f));
                auto denoiser = prefix_storage().denoiser;
                OC_ASSERT(denoiser.enabled());
                denoiser.write(index, Uint{0u},
                    make_float4(total - make_float3(specular), 1.f), make_float4(specular, 1.f));
                if (work_counters) path_work_counters_.write(index, *work_counters);
                return;
            }
            restir_gi_bypass_.write(index, make_float4(total, 1.f));
            restir_gi::CandidateTraceResult empty;
            empty.sample.Lo.set(make_float3(specular));
            samples_.write(cell, empty.sample);
            restir_gi_proposals_.write(cell, empty.proposal);
            if (work_counters) path_work_counters_.write(index, *work_counters);
            return;
        }
        optional<array<Float4, 3>> signal_diffuse, signal_specular;
        if (!buffer_signal_commit) { signal_diffuse.emplace(); signal_specular.emplace(); }
        if (!buffer_signal_commit) {
            for (uint p = 0u; p < 3u; ++p) {
                (*signal_diffuse)[p] = make_float4(0.f); (*signal_specular)[p] = make_float4(0.f);
            }
        }
        if (buffer_signal_commit && storage.denoiser.enabled()) {
            // This invocation owns all three plane addresses for its
            // pixel. Initialize them before any visit reads them.
            for (uint p = camera_only ? 1u : 0u; p < 3u; ++p) {
                storage.denoiser.write(cell, Uint{p}, make_float4(0.f), make_float4(0.f));
            }
        }
        Uint dominant = header.w & 3u;
        const bool signals = storage.denoiser.enabled();
        restir_gi::CandidateTraceResult candidate;
        PTPathCapture capture;
        capture.reuse_camera_hit = true;
        capture.reflection_only_direct = true;
        // Shared DI and direct-light lobe fractions only run at secondary receivers.
        if (!camera_only) capture.shared_plane_di = &di_active;
        if (area_point) capture.area_point = &area_point;
        capture.first_reflection_covered_by_di = restir_gi::pt_prefix_aux_di_reflection(prefix_aux(index));
        capture.record_radiance = !skip_radiance;
        capture.record_hit_distance = cost_mode != "no-distance-math";
        capture.reuse_signal_distance = reuse_signal_distance;
        capture.evaluate_signal_direct_fraction = !camera_only && !skip_signal_direct_fraction;
        capture.native_signal_miss = native_signal_miss;
        // Publish the endpoint and its radiance together after tracing.
        // A miss keeps the zero normal used by resampling.
        GISampleVar candidate_sample;
        Float4 draw = make_float4(0.f);
        // The camera receiver has unit prefix. A delta path replaces it
        // before we fold in the receiver BSDF / PDF exactly once.
        Float3 fresh_scale = make_float3(1.f);
        Bool terminal_seen = false, receiver_written = false;
        Uint signal_plane = 0u;
        Bool sampled_stable_event = false;
        Float4 signal_base_diffuse = make_float4(0.f), signal_base_specular = make_float4(0.f);
        Float3 signal_secondary = make_float3(0.f);
        Bool signal_scatter_diffuse = false;
        Uint sampled_branch = 1u;
        Bool ideal_prefix = true;
        Float3 sampled_stable = make_float3(0.f);
        auto matches_plane = [&](const Interaction &it, const TriangleHitVar &hit, const Uint &bounce,
                                 const Uint &branch, const ReSTIRGIPrefixPlaneVar &node) {
            Float2 bary = as<float2>(Uint2{node.hit_words.zw()});
            return gi_prefix_endpoint_matches(sampled_branch, bounce + 1u, -it.wo, branch,
                       restir_gi::pt_prefix_depth(node), node.direction_vertex.xyz()) &&
                   hit.inst_id == node.hit_words.x && hit.prim_id == node.hit_words.y &&
                   length_squared(Float2{hit.bary} - bary) <= 1e-6f;
        };
        auto export_receiver = [&](const Interaction &it, const TriangleHitVar &hit,
                                   const MaterialEvaluator &bsdf, const Uint &bounce,
                                   const SampledSpectrum &throughput, const Uint &plane,
                                   const Uint &branch, const Float &depth) {
            restir_gi::PTSurfaceView receiver;
            receiver.it = it; receiver.hit = hit;
            receiver.depth = depth;
            receiver.plane_hash = (plane << 24u) | branch;
            // A pure narrow dielectric has almost no overlap after endpoint
            // reconnection. Keep the original BSDF draw in the plane signal
            // and reuse that signal without perturbing its direction.
            Bool narrow_glass = gi_principled::value(18u) == 1.f && gi_principled::value(7u) == 0.f &&
                                gi_principled::value(3u) < .2f;
            receiver.valid = gi_principled::captured(it.material_id()) && !narrow_glass;
            for (uint i = 0u; i < 6u; ++i) receiver.parameters[i] = gi_principled::row(i);
            if (cost_mode == "zero-material") {
                // Cost diagnostic only: preserve receiver eligibility,
                // configuration, geometry, guides and all96B stores.
                for (uint i = 0u; i < 5u; ++i) receiver.parameters[i] = make_float4(0.f);
                receiver.parameters[5].xyz() = make_float3(0.f);
            }
            if (!skip_guides) {
                receiver.normal = bsdf.shading_frame().normal();
                SampledSpectrum d{spectrum()->dimension()}, sp{spectrum()->dimension()}; Float2 roughness;
                bsdf.reuse_material(d, sp, roughness);
                receiver.diffuse_guide = spectrum()->linear_srgb(d, sampled_wavelengths());
                receiver.specular_guide = spectrum()->linear_srgb(sp, sampled_wavelengths());
                receiver.roughness = roughness;
            }
            if (cost_mode == "zero-surface") {
                // Keep the same receiver stores; let unused
                // interaction payload reconstruction disappear.
                restir_gi::PTSurfaceView empty;
                write_pt_surface(cell, empty);
            } else if (!skip_surface) {
                write_pt_surface(cell, receiver);
            }
            receiver_written = receiver.valid;
            $if(bounce != 0u) {
                auto aux = restir_gi_prefix_aux_.read(index);
                fresh_scale = spectrum()->linear_srgb(throughput, sampled_wavelengths());
                aux.prefix_throughput.set(fresh_scale);
                restir_gi_prefix_aux_.write(index, aux);
            };
            capture.receiver_bounce = bounce;
        };
        auto record_proposal = [&](const BSDFSample &sample, const SampledSpectrum &throughput) {
            Bool delta = BxDFFlag::is_specular(sample.eval.flags) || ocarina::isinf(sample.eval.pdf());
            Float3 physical = spectrum()->linear_srgb(throughput * sample.eval.throughput(), sampled_wavelengths());
            capture.active = receiver_written && sample.valid() && !delta && any(physical != make_float3(0.f));
            $if(capture.active) {
                Float pdf = sample.eval.pdf();
                fresh_scale *= ocarina::zero_if_nan_inf<Float3>(sample.eval.f.vec3() / pdf);
                draw = make_float4(sample.wi, pdf);
            };
        };
        // Only REBLUR visits the other planes. For GI alone, Build already
        // selected an unconsumed leaf (3 means none). Export it before BSDF
        // evaluation so material parameters do not span the random draw.
        Uint target_branch = signals ? Uint{0u} : select(dominant == 3u, Uint{0u}, Uint{header[dominant]});
        if (!signals) {
            capture.on_surface = [&](const Interaction &it, const TriangleHitVar &hit,
                                     const MaterialEvaluator &bsdf, const Uint &bounce,
                                     const SampledSpectrum &throughput) {
                $if(!terminal_seen && sampled_branch != 0u && sampled_branch == target_branch) {
                    auto node = storage.read(dominant, index);
                    $if(matches_plane(it, hit, bounce, target_branch, node)) {
                        terminal_seen = true;
                        export_receiver(it, hit, bsdf, bounce, throughput, dominant, target_branch, node.virtual_position.w);
                    };
                };
            };
        }
        capture.on_sample = [&](const Interaction &it, const TriangleHitVar &hit,
                                const MaterialEvaluator &bsdf, const BSDFSample &sample,
                                const Uint &bounce, const SampledSpectrum &throughput) {
            $if(bounce == 0u) {
                const Float3 n = bsdf.shading_frame().normal();
                capture.first_scatter_transmission = dot(n, it.wo) * dot(n, sample.wi) < 0.f;
            };
            if (camera_only) {
                // The default signal visit already starts at bounce zero.
                // A miss or ineligible receiver still keeps the camera residual.
                $if(bounce == 0u && dominant == 0u) {
                    auto node = storage.read(Uint{0u}, index);
                    $if(matches_plane(it, hit, bounce, Uint{1u}, node)) {
                        export_receiver(it, hit, bsdf, Uint{0u}, throughput, Uint{0u}, Uint{1u}, node.virtual_position.w);
                        record_proposal(sample, throughput);
                    };
                };
                return;
            }
            auto match_planes = [&] {
                // A split appends different two-bit lobe IDs. No two of the
                // three terminal branches can have the same code.
                Uint plane = select(header.x == sampled_branch, 0u,
                                    select(header.y == sampled_branch, 1u, 2u));
                $if(header[plane] == sampled_branch && sampled_branch != restir_gi::PrefixInvalid &&
                    sampled_branch != restir_gi::PrefixQueued) {
                    auto node = storage.read(plane, index);
                    $if(matches_plane(it, hit, bounce, sampled_branch, node)) {
                        // Signals follow every visited plane, including a
                        // consumed primary and an ineligible GI receiver.
                        if (!skip_signal_commit && buffer_signal_commit) {
                            // Commit the previous visit before switching planes.
                            // Buffer storage accepts the actual plane as an index.
                            $if(bounce != 0u) {
                                gi_signal_commit_buffer_visit(storage.denoiser, cell, signal_plane,
                                    signal_base_diffuse, signal_base_specular, signal_secondary,
                                    skip_distance ? Float{0.f} : capture.signal_hit_distance, signal_scatter_diffuse);
                            };
                        } else if (!skip_signal_commit) {
                            for (uint p = 0u; p < 3u; ++p) {
                                $if(bounce != 0u && signal_plane == p) {
                                    gi_signal_commit_visit((*signal_diffuse)[p], (*signal_specular)[p], signal_base_diffuse,
                                        signal_base_specular, signal_secondary,
                                        skip_distance ? Float{0.f} : capture.signal_hit_distance, signal_scatter_diffuse);
                                };
                            }
                        }
                        gi_signal_switch_plane(capture, signal_plane, plane, bounce);
                        $if(!terminal_seen && !restir_gi::pt_prefix_consumed(node)) {
                            terminal_seen = true;
                            $if(plane == dominant) {
                                export_receiver(it, hit, bsdf, bounce, throughput, plane, sampled_branch, node.virtual_position.w);
                                record_proposal(sample, throughput);
                            };
                        };
                    };
                };
            };
            if (!signals) {
                $if(capture.receiver_bounce == bounce) { record_proposal(sample, throughput); };
            } else if (stop_leaf_match) {
                // The prefix producer stores no descendant of an unconsumed
                // endpoint. Consumed-parent visits still run before the leaf.
                if (stop_zero_signal_branch) {
                    // A zero sampled branch is absorbing and cannot match
                    // any stored endpoint at this or a later bounce.
                    $if(!terminal_seen && sampled_branch != 0u) { match_planes(); };
                } else {
                    $if(!terminal_seen) { match_planes(); };
                }
            } else {
                match_planes();
            }
            sampled_branch = gi_prefix_next_branch(sampled_branch, sample.stable_lobe_index, sample.valid());
            ideal_prefix = ideal_prefix && BxDFFlag::is_specular(sample.eval.flags) && sample.valid();
        };
        // Represented stable emission starts at depth two.
        if (!camera_only) capture.on_emission = [&](const TriangleHitVar &hit, const Float3 &direction, const Uint &bounce,
                                  const Float3 &radiance, const Float3 &) {
            Bool represented = false;
            $if(gi_prefix_stable_emission_allowed(ideal_prefix, bounce + 1u, sampled_branch,
                capture.first_reflection_covered_by_di)) {
                Uint4 emission_header = signals ? header : storage.headers.read(index);
                $for(Uint plane = 0u; plane < 3u; ++plane) {
                    $if(emission_header[plane] == restir_gi::PrefixInvalid || emission_header[plane] == restir_gi::PrefixQueued) { $continue; };
                    auto node = storage.read(plane, index);
                    $if(!restir_gi::pt_prefix_ideal_path(node)) { $continue; };
                    Bool identity = hit->is_miss() && node.hit_words.x == InvalidUI32 && node.hit_words.y == InvalidUI32;
                    $if(hit->is_hit()) {
                        Float2 bary = as<float2>(Uint2{node.hit_words.zw()});
                        identity = hit.inst_id == node.hit_words.x && hit.prim_id == node.hit_words.y &&
                            length_squared(Float2{hit.bary} - bary) <= 1e-6f;
                    };
                    represented |= gi_prefix_emission_represented(ideal_prefix, sampled_branch, bounce + 1u,
                        direction, emission_header[plane], restir_gi::pt_prefix_depth(node), node.direction_vertex.xyz(), identity,
                        capture.first_reflection_covered_by_di);
                    $if(represented) { $break; };
                };
            };
            $if(represented) {
                sampled_stable += radiance;
            };
            sampled_stable_event = represented;
        };
        if (storage.denoiser.enabled()) {
            capture.on_signal = [&](const Float3 &radiance, const Float3 &specular,
                                     const Float &hit_distance, const Float &,
                                     const Uint &bounce, bool emission) {
                signal_scatter_diffuse = capture.signal_base_diffuse;
                // First retained light stays in the camera-plane residual,
                // not receiver Lo. Build replaces represented ideal events.
                const Bool direct_owned = gi_camera_emission_owned_by_di(capture.first_scatter_transmission,
                    capture.first_reflection_covered_by_di, bounce);
                $if(bounce > 0u && !(Bool{emission} && (direct_owned || sampled_stable_event))) {
                    $if(Bool{!emission} && bounce == capture.signal_bounce) {
                        Float distance = skip_distance ? Float{0.f} : hit_distance;
                        signal_base_diffuse = make_float4(radiance - specular, distance);
                        signal_base_specular = make_float4(specular, distance);
                    } $else {
                        if (skip_dominant_signal_suffix) {
                            // Native dominant GI writes this suffix to the
                            // candidate, rather than adding then cancelling it.
                            // Diagnostic: an invalidated candidate cannot
                            // recover suffix events already omitted here.
                            $if(!capture.active) { signal_secondary += radiance; };
                        } else {
                            signal_secondary += radiance;
                        }
                    };
                };
            };
        }
        capture.on_endpoint = [&](const Interaction &it) {
            candidate_sample.sp->set(it);
            if (endpoint_normal_mode != "geometric") {
                Float side = select(dot(it.ng, it.wo) >= 0.f, 1.f, -1.f);
                Float3 normal = it.ng * side;
                if (endpoint_normal_mode == "shading-facing") {
                    // The endpoint callback precedes ordinary material
                    // evaluation. Read the deterministic unoriented normal;
                    // no BSDF sample, throughput, PDF or RNG is changed.
                    if (!mapped_normals) {
                        normal = it.shading.normal() * side;
                    } else {
                        scene().materials().dispatch(it.material_id(), [&](const Material *material) {
                            normal = material->gi_unoriented_shading_normal(it, sampled_wavelengths()) * side;
                        });
                    }
                    // Native Bridge::loadSurface first orients Ns by the
                    // geometric front-face test, then adjustShadingNormal
                    // blends it towards the oriented Ng below NdotV=.1.
                    Float3 geometric = it.ng * side;
                    Float sign_n = select(dot(normal, geometric) >= 0.f, 1.f, -1.f);
                    Float3 oriented = normal * sign_n;
                    Float cosine = dot(it.wo, oriented);
                    $if(cosine <= .1f) {
                        normal = sign_n * normalize(lerp(geometric, oriented, saturate(cosine * 10.f)));
                    };
                }
                candidate_sample.sp->set_normal(normal);
            }
        };
        if (skip_endpoint) capture.on_endpoint = {};
        RadType3Var direct = make_RadType3(make_float3(0.f));
        HitContext context{direct};
        context.restir_shadow_connections = true;
        auto camera_hit = frame_buffer().cur_visibility_buffer_var(frame_index).read(index);
        context.hit = &camera_hit;
        if (!skip_observer) context.path_capture = &capture;
        context.work_counters = work_counters ? &*work_counters : nullptr;
        context.restir_direct_split = true;
        // Complete the last scatter's MIS pair without sampling another vertex.
        context.complete_terminal_direct = true;
        // Traced suffixes use the ordinary camera PT depth, BSDF and roulette.
        RayState ray = frame_buffer().rays().read(index)->to_ray_state();
        Float3 total = integrator()->Li(ray, Float{1e16f}, integrator()->runtime_suffix_depth() + 1u,
            spectrum()->one(), false, context, *this);
        Float3 indirect = total - make_float3(direct);
        if (retain_raw_ && !skip_observer) {
            indirect -= sampled_stable;
        }
        Bool visited = receiver_written && capture.receiver_bounce != InvalidUI32;
        $if(capture.active) {
            candidate_sample.Lo.set(ocarina::zero_if_nan_inf(capture.radiance));
            Float3 fresh = fresh_scale * candidate_sample.Lo.as_vec3();
            candidate.set(candidate_sample, draw);
            if (references_.has_registered() && !skip_surface) {
                // Validation needs the exact BSDF draw, even for hits. Use
                // the three spare lanes of the validation-only reference.
                auto reference = pipeline()->bindless_array().buffer_var<ReSTIRGIPTReference>(references_.index_var());
                auto saved = reference.read(cell);
                saved.fields[4].w = draw.x;
                saved.fields[11].w = draw.y;
                saved.fields[12].w = draw.z;
                reference.write(cell, saved);
            }
            indirect -= fresh;
            if (storage.denoiser.enabled() && !skip_dominant_signal_suffix) {
                // An eligible terminal receiver's candidate is the final
                // visit; earlier visits have already been committed.
                signal_secondary -= fresh;
            }
        };
        if (storage.denoiser.enabled()) {
            // The dominant signal is scaled in Final, after receiver shading.
            // Other planes contain only Fill's stochastic residual.
            auto store_plane = [&](uint p, const Float4 &diffuse, const Float4 &specular) {
                Float scale = select(di_active != 0u && dominant != p, gi_factor, 1.f);
                storage.denoiser.write(cell, Uint{p},
                    make_float4(ocarina::zero_if_nan_inf(Float3{diffuse.xyz()}) * scale, diffuse.w),
                    make_float4(ocarina::zero_if_nan_inf(Float3{specular.xyz()}) * scale, specular.w));
            };
            if (camera_only) {
                Float4 diffuse = make_float4(0.f), specular = make_float4(0.f);
                gi_signal_commit_visit(diffuse, specular,
                    signal_base_diffuse, signal_base_specular, signal_secondary,
                    capture.signal_hit_distance, signal_scatter_diffuse);
                store_plane(0u, diffuse, specular);
            } else if (buffer_signal_commit) {
                auto finalize_plane = [&](uint p) {
                    Float4 diffuse = storage.denoiser.read_diffuse(cell, Uint{p});
                    Float4 specular = storage.denoiser.read_specular(cell, Uint{p});
                    $if(signal_plane == p) {
                        gi_signal_commit_visit(diffuse, specular,
                            signal_base_diffuse, signal_base_specular, signal_secondary,
                            skip_distance ? Float{0.f} : capture.signal_hit_distance, signal_scatter_diffuse);
                    };
                    store_plane(p, diffuse, specular);
                };
                finalize_plane(0u);
                for (uint p = 1u; p < 3u; ++p) {
                    $if(header[p] != restir_gi::PrefixInvalid && header[p] != restir_gi::PrefixQueued) {
                        finalize_plane(p);
                    };
                }
            } else {
                for (uint p = 0u; p < 3u; ++p) {
                    if (!skip_signal_commit) {
                        $if(signal_plane == p) {
                            gi_signal_commit_visit((*signal_diffuse)[p], (*signal_specular)[p], signal_base_diffuse,
                                signal_base_specular, signal_secondary,
                                skip_distance ? Float{0.f} : capture.signal_hit_distance, signal_scatter_diffuse);
                        };
                    }
                    store_plane(p, (*signal_diffuse)[p], (*signal_specular)[p]);
                }
            }
        }
        restir_gi_proposals_.write(cell, candidate.proposal);
        samples_.write(cell, candidate.sample);
        $if(!visited) {
            restir_gi::PTSurfaceView empty;
            if (!skip_surface) write_pt_surface(cell, empty);
        };
        if (retain_raw_) {
            Float3 stable = make_float3(0.f);
            if (!skip_observer) stable = field2d_view(storage.stable_radiance).read_at(index).xyz();
            // Reuse only the path residual. Stable emission is identical here,
            // and DI and the selected GI candidate get their own history later.
            Float3 bypass = ocarina::zero_if_nan_inf(indirect) + stable;
            Float count = select(transmissive, 1.f, 0.f);
            if (!signals) {
                $if(transmissive && history_limit > 0u) {
                    Float4 previous = restir_gi_bypass_.read(index);
                    count = min(previous.w + 1.f, cast<float>(history_limit));
                    bypass = previous.xyz() + (bypass - previous.xyz()) / count;
                };
            }
            restir_gi_bypass_.write(index, make_float4(bypass, count));
        }
        if (work_counters) path_work_counters_.write(index, *work_counters);
    };
    const auto material_source = pt_material_callable(scene(), device());
    auto compile_fill = [&](bool camera_only, bool inline_only = false) {
        Kernel kernel = [&](Uint frame_index, Uint di_active, Float gi_factor, Uint history_limit) {
            if (!inline_only && !material_source.empty()) Function::current()->set_ray_callable(material_source);
            fill(frame_index, di_active, gi_factor, history_limit, camera_only);
        };
        kernel.function()->set_block_dim(camera_only ? 16u : 8u, camera_only ? 2u : 4u, 1u);
        const auto *label = camera_only ? "ReSTIR GI camera PT initial candidates"
                                        : "ReSTIR GI shared PT initial candidates";
        if (inline_only) {
            (void)device().compile(kernel, label, {.reuse_static_program = true});
            return;
        }
        auto &out = camera_only ? restir_gi_camera_samples_.emplace() : restir_gi_initial_samples_;
        ocarina::gpu::MaterialCompileBatch::submit(device(), out, std::move(kernel), label,
                                                   {.reuse_static_program = true});
    };
    // Only the offline package builder needs both implementations.
    if (!material_source.empty() && std::getenv("CORONA_BAKE_PT_VARIANTS")) {
        compile_fill(false, true);
        if (reuse_camera_hit) compile_fill(true, true);
    }
    restir_gi_camera_samples_.reset();
    compile_fill(false);
    if (reuse_camera_hit) compile_fill(true);
}

GIParam ReSTIRGI::construct_param() const noexcept {
    GIParam param;
    param.camera_jitter = integrator()->jitter_primary_samples();
    param.max_age = max_age_;

    param.spatial = static_cast<uint>(spatial_.open);
    param.N = spatial_.sample_num;
    param.s_dot = spatial_.dot_threshold();
    param.s_depth = spatial_.depth_threshold;
    param.s_radius = spatial_.sampling_radius;

    param.temporal = static_cast<uint>(temporal_.open);
    param.history_limit = temporal_.limit;
    param.t_dot = temporal_.dot_threshold();
    param.t_depth = temporal_.depth_threshold;
    return param;
}

CommandBatch ReSTIRGI::dispatch_build(uint frame_index, bool di_active) const noexcept {
    CommandBatch ret;
    const Pipeline *rp = pipeline();
    ReSTIRGICameraParam camera;
    const float4x4 world_to_camera = inverse(scene().sensor()->host_c2w());
    const float4x4 camera_to_raster = inverse(scene().sensor()->host_raster_to_sensor());
    for (uint column = 0u; column < 4u; ++column) {
        camera.columns[column] = world_to_camera[column];
        camera.columns[4u + column] = camera_to_raster[column];
    }
    // A zero motion vector on the first stopped frame says nothing about
    // older reprojected highlights. Use the same continuity check as glass.
    if ((retain_raw_ && !native_reblur_enabled()) || (half_resolution() && uses_relax())) {
        const auto revision = scene().geometry().gpu_resource()->visibility_revision();
        bool stationary = temporal_.open && !integrator()->jitter_primary_samples() &&
                          history_.valid(frame_index, 0u) && previous_frame_ + 1u == frame_index &&
                          previous_visibility_ == revision;
        for (uint i = 0; stationary && i < camera.columns.size(); ++i) {
            stationary = all(camera.columns[i] == previous_camera_.columns[i]);
        }
        // Wait one reservoir lifetime before relying on narrow-cone history.
        stationary_frames_ = stationary ? std::min(stationary_frames_ + 1u, max_age_) : 0u;
        transmission_history_limit_ = stationary ? std::min(temporal_.limit, max_age_) : 0u;
        previous_camera_ = camera;
        previous_visibility_ = revision;
    }
    ret << restir_gi_prefix_build_(frame_buffer().gbuffer_param(frame_index), uint(di_active), camera).dispatch(rp->resolution());
    return ret;
}

CommandBatch ReSTIRGI::dispatch_initial(uint frame_index, bool di_active, float gi_factor) const noexcept {
    CommandBatch ret;
    const Pipeline *rp = pipeline();
    if (restir_gi_camera_samples_) {
        ret << (*restir_gi_camera_samples_)(frame_index, uint(di_active), gi_factor, transmission_history_limit_).dispatch(extent_);
    }
    ret << restir_gi_initial_samples_(frame_index, uint(di_active), gi_factor, transmission_history_limit_).dispatch(extent_);
    if (path_cost::enabled()) ret << path_cost::capture(path_work_counters_.view(), frame_index, rp->resolution(), "gi");
    return ret;
}

CommandBatch ReSTIRGI::dispatch_final(uint frame_index, bool precise_lobes, float di_factor, float gi_factor,
                                      bool di_active) const noexcept {
    GIParam param = construct_param();
    param.precise_lobes = uint(precise_lobes);
    param.denoiser_di_active = uint(di_active);
    param.denoiser_di_factor = di_factor;
    param.denoiser_gi_factor = gi_factor;
    // The first frame after a mode/scene reset must not reuse old reservoirs.
    bool history_valid = history_.begin_frame(frame_index, param.camera_jitter);
    const bool continuous = previous_frame_ != InvalidUI32 && previous_frame_ + 1u == frame_index;
    const bool same_lattice = previous_jitter_ == param.camera_jitter;
    param.temporal = param.temporal && history_valid && frame_index != 0u && continuous && same_lattice;
    previous_frame_ = frame_index;
    previous_jitter_ = param.camera_jitter;
    return dispatch_reuse(frame_index, param);
}

void ReSTIRGI::update_resolution(ocarina::uint2 res) noexcept {
    if (compact_radiance_) allocate_compact_radiance();
    if (reservoirs_.has_registered()) resize_reuse_buffers(res);
    if (restir_gi_lights_) restir_gi_lights_->update_resolution(res);
    prepare_restir_gi_candidate_buffers();
    if (native_reblur_enabled_) {
        prepare_native_reblur_buffers();
        if (reservoirs_.has_registered() && backend_error_.empty()) {
            if (half_resolution()) compile_temporal();
            compile_denoiser_passes();
        }
    }

    allocate_samples();
}

void ReSTIRGI::allocate_samples() noexcept {
    const auto grid = sampling_extent(pipeline()->resolution());
    const auto count = size_t(grid.x) * grid.y;
    samples_.super() = device().create_field2d<ReSTIRGICandidate>(grid, Storage::Buffer, "ReSTIRGI::samples_");
    samples_.register_self();
    vector<ReSTIRGICandidate> vec(count);
    samples_.upload_immediately(vec.data());
    if (half_resolution()) {
        half_diffuse_ = device().create_field2d<float4>(grid, Storage::Buffer, "ReSTIR GI diffuse", count * StablePlaneCount);
        half_specular_ = device().create_field2d<float4>(grid, Storage::Buffer, "ReSTIR GI specular", count * StablePlaneCount);
    } else {
        half_diffuse_.reset();
        half_specular_.reset();
    }
}

restir_gi::NativeReblurStorage ReSTIRGI::half_signals() const noexcept {
    return {&half_diffuse_, &half_specular_, nullptr, extent_.x * extent_.y};
}

void ReSTIRGI::resize_sampling_grid() noexcept {
    allocate_samples();
    prepare_proposals();
    if (reservoirs_.has_registered()) resize_reuse_buffers(pipeline()->resolution());
}

void ReSTIRGI::allocate_compact_radiance() noexcept {
    // Preserve bindless indices without reserving full images for unused outputs.
    const uint count = retain_raw_ ? pipeline()->pixel_num() : 1u;
    raw_radiance_.super() = device().create_field2d<uint2>(retain_raw_ ? pipeline()->resolution() : make_uint2(1u),
        Storage::Buffer, radiance_->name() + " rgb21");
    raw_radiance_.register_self();
    vector<uint2> zero(count, make_uint2(0u));
    raw_radiance_.upload_immediately(zero.data());
}

void ReSTIRGI::set_compact_radiance(bool compact, bool retain_raw) noexcept {
    // Apply grid changes only after the render loop has drained readers and
    // released DI's views. The ensuing compile runs in the scene GPU context.
    if (radiance_prepared_ && retain_raw == retain_raw_ && sampling_grid_changed()) resize_sampling_grid();
    if (radiance_prepared_ && compact == compact_radiance_ && retain_raw == retain_raw_) return;
    if (retain_raw != retain_raw_) {
        retain_raw_ = retain_raw;
        if (radiance_prepared_) {
            allocate_bypass();
            resize_sampling_grid();
            prepare_prefix_planes();
        }
    }
    ByteBufferView empty{};
    if (radiance_prepared_) {
        // remove_buffer renumbers later slots; preserve their captured indices.
        if (compact_radiance_) {
            pipeline()->bindless_array().set_buffer(raw_radiance_.index().hv(), empty);
            raw_radiance_.super().reset();
        } else {
            frame_buffer().unregister(radiance_);
            pipeline()->bindless_array().set_buffer(radiance_->index().hv(), empty);
            radiance_->clear_all();
        }
    }
    compact_radiance_ = compact;
    if (compact) {
        allocate_compact_radiance();
    } else {
        frame_buffer().prepare_screen_buffer(radiance_);
        vector<float4> zero(pipeline()->pixel_num(), make_float4(0.f));
        radiance_->device_buffer().upload_immediately(zero.data());
    }
    radiance_prepared_ = true;
}

vector<float4> ReSTIRGI::download_radiance() const noexcept {
    OC_ASSERT(retain_raw_);
    vector<float4> result(pipeline()->pixel_num());
    if (compact_radiance_) {
        vector<uint2> stored(result.size());
        pipeline()->stream() << raw_radiance_.view().download(stored.data()) << synchronize() << commit();
        for (size_t i = 0u; i < result.size(); ++i) result[i] = unpack_restir_radiance_host(stored[i]);
    } else {
        pipeline()->stream() << radiance_->view().download(result.data()) << synchronize() << commit();
    }
    return result;
}

void ReSTIRGI::prepare(bool compact_radiance, bool retain_raw) noexcept {
    ocarina::switch_profile::Scope profile{"ReSTIRGI::prepare", "buffers"};
    set_compact_radiance(compact_radiance, retain_raw);

    allocate_samples();
    prepare_restir_gi_candidate_buffers();
}

void ReSTIRGI::allocate_bypass() noexcept {
    const uint pixels = retain_raw_ ? pipeline()->pixel_num() : 1u;
    restir_gi_bypass_.super() = device().create_field2d<float4>(retain_raw_ ? pipeline()->resolution() : make_uint2(1u),
        Storage::Buffer, "ReSTIRGI::restir_gi_bypass_ [native-standard-v1]");
    restir_gi_bypass_.register_self();
    vector<float4> bypass(pixels, make_float4(0.f));
    restir_gi_bypass_.upload_immediately(bypass.data());
}

void ReSTIRGI::prepare_proposals() noexcept {
    const auto grid = sampling_extent(pipeline()->resolution());
    const uint pixels = grid.x * grid.y;
    // Fill overwrites every proposal. Final MIS is its last reader, before
    // shared ReBLUR starts writing the resolved image on the same stream.
    if (!retain_raw_ && frame_buffer().rt_buffer_size() >= pixels) {
        restir_gi_proposals_.update_buffer(Field2D<float4>::from_buffer(grid, frame_buffer().rt_buffer().view(0u, pixels)));
        return;
    }
    restir_gi_proposals_.super() = device().create_field2d<float4>(grid, Storage::Buffer,
        "ReSTIRGI::restir_gi_proposals_ [position-or-wi-pdf]");
    restir_gi_proposals_.register_self();
    vector<float4> proposals(pixels, make_float4(0.f, 0.f, 0.f, -1.f));
    restir_gi_proposals_.upload_immediately(proposals.data());
}

bool ReSTIRGI::uses_relax() const noexcept {
    const auto *filter = integrator()->denoiser();
    return filter && filter->impl_type() == "ReLAX";
}

bool ReSTIRGI::compact_prefix() const noexcept {
    // retain_raw_ covers standalone GI and original plane readback. Non-fused
    // guide generation also needs the full virtual position.
    if (retain_raw_ || uses_relax()) return false;
    auto enabled = [](const char *name) {
        const char *value = std::getenv(name);
        return !value || string_view(value) != "0";
    };
    return enabled("REBLUR_FUSE_GUIDES") && enabled("REBLUR_COMPACT_GUIDE_CACHE");
}

void ReSTIRGI::prepare_prefix_planes() noexcept {
    const size_t stride = compact_prefix() ? sizeof(ReSTIRGICompactPrefix) : sizeof(ReSTIRGIPrefixPlane);
    const size_t count = size_t(pipeline()->pixel_num()) * StablePlaneCount * (stride / sizeof(uint4));
    restir_gi_prefix_planes_.super() = device().create_field2d<uint4>(pipeline()->resolution(), Storage::Buffer,
        "ReSTIR shared stable planes x3", count);
    restir_gi_prefix_planes_.register_self();
}

void ReSTIRGI::prepare_restir_gi_candidate_buffers() noexcept {
    const uint pixels = pipeline()->pixel_num();
    if (path_cost::enabled()) path_work_counters_ = device().create_buffer<path_cost::PathWorkCounters>(pixels, "GI Fill work counters");
    prepare_proposals();
    allocate_bypass();
    prepare_prefix_planes();
    restir_gi_prefix_headers_.super() = device().create_field2d<uint2>(pipeline()->resolution(), Storage::Buffer,
        "ReSTIR shared stable plane headers");
    restir_gi_prefix_headers_.register_self();
    restir_gi_prefix_stable_.super() = device().create_field2d<float4>(pipeline()->resolution(), Storage::Buffer,
        "ReSTIR stable emission and combined REBLUR bypass");
    restir_gi_prefix_stable_.register_self();
    restir_gi_prefix_aux_.super() = device().create_field2d<ReSTIRGIPrefixAux>(pipeline()->resolution(), Storage::Buffer,
        "ReSTIR shared prefix throughput and half motion [24B-v5]");
    restir_gi_prefix_aux_.register_self();
}

bool ReSTIRGI::split_native_reblur() const noexcept {
    // RELAX accumulates direct and indirect light together per stable plane.
    if (uses_relax()) return false;
    // The buffer layout and compiled spatial shader must agree for their entire lifetime.
    static const bool split = [] {
        const char *value = std::getenv("VISION_RESTIR_SPLIT_REBLUR");
        return !value || value[0] != '0';
    }();
    return split;
}

void ReSTIRGI::prepare_native_reblur_buffers() noexcept {
    const uint pixels = pipeline()->pixel_num();
    const auto count = size_t(pixels) * (StablePlaneCount + uint(split_native_reblur()));
    if (native_reblur_diffuse_.size() == count &&
        native_reblur_motion_y_.size() == size_t(pixels) * 3u) return;
    native_reblur_diffuse_ = device().create_field2d<float4>(pipeline()->resolution(), Storage::Buffer,
        "ReSTIR native REBLUR diffuse", count);
    native_reblur_specular_ = device().create_field2d<float4>(pipeline()->resolution(), Storage::Buffer,
        "ReSTIR native REBLUR specular", count);
    native_reblur_motion_y_ = device().create_field2d<float>(pipeline()->resolution(), Storage::Buffer,
        "ReSTIR GI native REBLUR FP32 motion Y x3", size_t(pixels) * 3u);
}

void ReSTIRGI::compile_denoiser_passes() noexcept {
    if (!native_reblur_enabled()) {
        compile_initial_samples();
        compile_spatial();
    }
    reset_history();
}

bool ReSTIRGI::set_native_reblur_enabled(bool enabled) noexcept {
    if (enabled == native_reblur_enabled_) return false;
    native_reblur_enabled_ = enabled;
    if (reservoirs_.has_registered() && backend_error_.empty()) {
        if (enabled) prepare_native_reblur_buffers();
        compile_temporal();
        compile_denoiser_passes();
    }
    invalidate_history();
    if (!enabled && native_reblur_diffuse_.size() != 0u) {
        native_reblur_diffuse_.reset(); native_reblur_specular_.reset();
        native_reblur_motion_y_.reset();
    }
    return true;
}
}// namespace vision
