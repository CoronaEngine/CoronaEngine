#include "relax.h"
#include "render_core/integrator/restir/gi/restir_gi_denoiser_prepare.h"
#include "render_core/denoiser/filter_rotation.h"
#include "base/mgr/pipeline.h"
#include "base/integral/integrator.h"
#include "utils.h"
#include <cstdlib>
#include <fstream>
#include <type_traits>

namespace vision::relax {
namespace {
Settings read_settings(const DataWrap &data, Settings s) {
    auto read = [&](const char *key, float current, float low, float high) {
        const auto it = data.find(key);
        if (it == data.end() || !it->is_number()) return current;
        const auto value = it->get<float>();
        return std::isfinite(value) ? std::clamp(value, low, high) : current;
    };
    s.diffuse_history = read("diffuse_history", s.diffuse_history, 1.0f, 255.0f);
    s.specular_history = read("specular_history", s.specular_history, 1.0f, 255.0f);
    s.diffuse_fast_history = read("diffuse_fast_history", s.diffuse_fast_history, 0.0f, 255.0f);
    s.specular_fast_history = read("specular_fast_history", s.specular_fast_history, 0.0f, 255.0f);
    s.history_fix_frames = read("history_fix_frames", s.history_fix_frames, 0.0f, 255.0f);
    s.history_fix_stride = read("history_fix_stride", s.history_fix_stride, 0.0f, 100.0f);
    s.history_fix_normal_power = read("history_fix_normal_power", s.history_fix_normal_power, 0.0f, 128.0f);
    s.variance_history_threshold = read("variance_history_threshold", s.variance_history_threshold, 0.0f, 255.0f);
    s.diffuse_prepass = read("diffuse_prepass", s.diffuse_prepass, 0.0f, 100.0f);
    s.specular_prepass = read("specular_prepass", s.specular_prepass, 0.0f, 100.0f);
    s.min_hit_weight = read("min_hit_weight", s.min_hit_weight, 0.0f, 1.0f);
    s.diffuse_phi = read("diffuse_phi", s.diffuse_phi, 0.01f, 100.0f);
    s.specular_phi = read("specular_phi", s.specular_phi, 0.01f, 100.0f);
    s.lobe_fraction = read("lobe_fraction", s.lobe_fraction, 0.0f, 1.0f);
    s.roughness_fraction = read("roughness_fraction", s.roughness_fraction, 0.0f, 1.0f);
    s.specular_variance_boost = read("specular_variance_boost", s.specular_variance_boost, 0.0f, 10.0f);
    s.specular_lobe_slack = read("specular_lobe_slack", s.specular_lobe_slack, 0.0f, 1.0f);
    s.color_box_sigma = read("color_box_sigma", s.color_box_sigma, 0.0f, 10.0f);
    s.depth_threshold = read("depth_threshold", s.depth_threshold, 0.0f, 0.1f);
    s.luminance_relaxation = read("luminance_relaxation", s.luminance_relaxation, 0.0f, 1.0f);
    s.normal_relaxation = read("normal_relaxation", s.normal_relaxation, 0.0f, 1.0f);
    s.roughness_relaxation = read("roughness_relaxation", s.roughness_relaxation, 0.0f, 1.0f);
    s.antilag_acceleration = read("antilag_acceleration", s.antilag_acceleration, 0.0f, 1.0f);
    s.antilag_spatial_sigma = read("antilag_spatial_sigma", s.antilag_spatial_sigma, 0.0f, 10.0f);
    s.antilag_temporal_sigma = read("antilag_temporal_sigma", s.antilag_temporal_sigma, 0.0f, 10.0f);
    s.antilag_reset = read("antilag_reset", s.antilag_reset, 0.0f, 1.0f);
    s.diffuse_fast_history = std::min(s.diffuse_fast_history, s.diffuse_history);
    s.specular_fast_history = std::min(s.specular_fast_history, s.specular_history);
    s.atrous_iterations = static_cast<uint>(read("atrous_iterations", float(s.atrous_iterations), 2.f, 8.f));
    s.reconstruction = static_cast<uint>(read("reconstruction", float(s.reconstruction), 0.f, 2.f));
    for (auto [key, flag] : {std::pair{"anti_firefly", &s.anti_firefly}, std::pair{"roughness_stopping", &s.roughness_stopping}}) {
        const auto it = data.find(key);
        if (it != data.end() && it->is_boolean()) *flag = it->get<bool>();
    }
    return s;
}
Uint guide_instance(Uint receiver, Uint prefix) {
    return (prefix * 1664525u) ^ (receiver + 1013904223u);
}
Float3 safe_rgb(Float3 rgb) {
    return select(all(rgb == rgb) && all(abs(rgb) < 3.402823466e38f),
                  clamp(rgb, make_float3(0.f), make_float3(65504.f)), make_float3(0.f));
}
const char *profile_file() { return std::getenv("VISION_RELAX_PROFILE"); }
void record_time(string_view stage, uint frame, uint layer, double ms) {
    if (const auto *path = profile_file()) {
        std::ofstream out(path, std::ios::app);
        out << "{\"stage\":\"" << stage << "\",\"frame\":" << frame << ",\"layer\":" << layer << ",\"ms\":" << ms << "}\n";
    }
}
}
ReLAX::ReLAX(const DenoiserDesc &desc) : Denoiser(desc) {
    scene_settings_ = read_settings(desc.parameter_set().data(), Settings{});
    filter_->settings = scene_settings_;
}
bool ReLAX::set_relax_settings(const DataWrap& data) noexcept {
    if (settings_override_ == data) return false;
    if (!data.is_object()) return false;
    const auto previous = relax_settings();
    filter_->settings = read_settings(data, scene_settings_);
    settings_override_ = data;
    if (relax_settings() == previous) return false;
    filter_->reset(); frame_ = InvalidUI32;
    return true;
}
DataWrap ReLAX::relax_settings() const {
    const auto &s = filter_->settings;
    return DataWrap{
        {"diffuse_history", s.diffuse_history},
        {"specular_history", s.specular_history},
        {"diffuse_fast_history", s.diffuse_fast_history},
        {"specular_fast_history", s.specular_fast_history},
        {"history_fix_frames", s.history_fix_frames},
        {"history_fix_stride", s.history_fix_stride},
        {"history_fix_normal_power", s.history_fix_normal_power},
        {"variance_history_threshold", s.variance_history_threshold},
        {"diffuse_prepass", s.diffuse_prepass},
        {"specular_prepass", s.specular_prepass},
        {"min_hit_weight", s.min_hit_weight},
        {"atrous_iterations", s.atrous_iterations},
        {"diffuse_phi", s.diffuse_phi},
        {"specular_phi", s.specular_phi},
        {"lobe_fraction", s.lobe_fraction},
        {"roughness_fraction", s.roughness_fraction},
        {"specular_variance_boost", s.specular_variance_boost},
        {"specular_lobe_slack", s.specular_lobe_slack},
        {"color_box_sigma", s.color_box_sigma},
        {"depth_threshold", s.depth_threshold},
        {"luminance_relaxation", s.luminance_relaxation},
        {"normal_relaxation", s.normal_relaxation},
        {"roughness_relaxation", s.roughness_relaxation},
        {"antilag_acceleration", s.antilag_acceleration},
        {"antilag_spatial_sigma", s.antilag_spatial_sigma},
        {"antilag_temporal_sigma", s.antilag_temporal_sigma},
        {"antilag_reset", s.antilag_reset},
        {"reconstruction", s.reconstruction},
        {"anti_firefly", bool(s.anti_firefly)},
        {"roughness_stopping", bool(s.roughness_stopping)}};
}
void ReLAX::prepare() noexcept {
    update_resolution(frame_buffer().raytracing_resolution());
}
void ReLAX::update_resolution(uint2 resolution) noexcept {
    filter_->prepare(device(), resolution, pipeline()->renderer().integrator()->stable_planes_enabled() ? 3u : 1u);
    filter_->reset(); frame_ = InvalidUI32;
}
void ReLAX::set_enabled(bool enabled) noexcept {
    if (enabled_ != enabled) { filter_->reset(); frame_ = InvalidUI32; }
    enabled_ = enabled;
}
void ReLAX::set_stable_planes_enabled(bool enabled) noexcept {
    if (has_prepared_resources()) filter_->prepare(device(), frame_buffer().raytracing_resolution(), enabled ? 3u : 1u);
    filter_->reset(); frame_ = InvalidUI32;
}
Shader<void(GuideParam)> ReLAX::compile_guides() {
    auto &camera = scene().sensor(); auto &sampler = renderer().sampler();
    Kernel guides = [&](Var<GuideParam> p) {
        camera->load_data(); sampler->load_data();
        sampler->set_seed(dispatch_idx().xy(), p.frame, 1024u);
        Uint i = dispatch_id();
        Var<Guide> g;
        Float4 raw_diffuse = make_float4(0.f), raw_specular = make_float4(0.f);
        g.position = make_float4(0.f); g.normal_roughness = make_float4(0.f, 0.f, 1.f, 1.f);
        g.diffuse_factor = make_float4(1.f); g.specular_factor = make_float4(1.f);
        g.identity = make_uint4(0u); g.motion = field2d_view(p.motion).read_at(i);
        TriangleHitVar hit = field2d_view(p.visibility).read_at(i);
        Float3 eye = camera->device_position(), prefix = make_float3(1.f);
        Bool valid = hit->is_hit();
        SurfaceDataVar surface;
        Uint branch = 1u, instance_hash = hit.inst_id;
        $if(p.layered != 0u) {
            // Inspect ownership first. Empty secondary layers need only hit,
            // validity and motion, not the complete stable-plane payload.
            auto &plane = field2d_view(p.planes).at(i);
            hit = plane.surface.hit;
            valid = plane->valid() != 0u && hit->is_hit();
            g.motion = plane->motion();
            $if(valid) {
                surface = plane.surface;
                eye = plane.extension.view_pos.as_vec3(); prefix = plane.extension.throughput.as_vec3();
                branch = plane.branch_sequence; instance_hash = guide_instance(hit.inst_id, plane.instance_hash);
            };
        } $else {
            $if(p.stable != 0u) {
                surface = field2d_view(p.surfaces).read_at(i); hit = surface.hit;
                valid = hit->is_hit(); branch = surface.stable_branch;
                $if(surface.is_replaced != 0u) {
                    auto extension = field2d_view(p.extensions).read_at(i);
                    eye = extension.view_pos.as_vec3(); prefix = extension.throughput.as_vec3();
                };
            };
        };
        $if(valid) {
            raw_diffuse = field2d_view(p.diffuse).read_at(i); raw_specular = field2d_view(p.specular).read_at(i);
            auto it = pipeline()->geometry().compute_surface_interaction(hit, eye);
            g.position = make_float4(it.pos, camera->linear_depth(it.pos));
            g.depth_position = make_float4(it.pos, 1.f);
            g.identity = make_uint4(instance_hash, it.material_id(), branch, 1u);
            $if(it.has_material()) {
                SampledWavelengths swl{spectrum()->dimension()};
                scene().materials().dispatch(it.material_id(), [&](const Material *material) {
                    auto bsdf = material->create_evaluator(it, swl);
                    SampledSpectrum d{swl.dimension()}, s{swl.dimension()}, unused_d{swl.dimension()}, unused_s{swl.dimension()};
                    Float3 wo = select(dot(bsdf.shading_frame().normal(), it.wo) < 0.f, -it.wo, it.wo);
                    bsdf.denoiser_factors(wo, d, s);
                    Float2 roughness = make_float2(1.f);
                    bsdf.reuse_material(unused_d, unused_s, roughness);
                    Float r = sqrt(saturate(roughness.x * roughness.y));
                    g.normal_roughness = make_float4(bsdf.shading_frame().normal(), r);
                    g.diffuse_factor = make_float4(safe_rgb(spectrum()->linear_srgb(d, swl) * prefix), 0.f);
                    g.specular_factor = make_float4(safe_rgb(spectrum()->linear_srgb(s, swl) * prefix), 0.f);
                    // Independent lobe guide rays preserve valid black samples without changing estimator RNG.
                    for (bool spec : {false, true}) {
                        Float4 signal = spec ? raw_specular : raw_diffuse;
                        Float3 factor = spec ? g.specular_factor.xyz() : g.diffuse_factor.xyz();
                        $if(signal.w == 0.f && any(factor > 0.f)) {
                            auto sample = bsdf.sample_lobe(it.wo, sampler, spec);
                            $if(sample.valid()) {
                                auto ray = it.spawn_ray(sample.wi);
                                auto h = pipeline()->geometry().trace_closest(ray);
                                Float distance = scene().device_world_diameter();
                                $if(h->is_hit()) {
                                    auto next = pipeline()->geometry().compute_surface_interaction(h, ray);
                                    distance = length(next.pos - it.pos);
                                };
                                signal.w = max(distance, 1e-5f);
                            };
                            if (spec) field2d_view(p.specular).write_at(i, signal); else field2d_view(p.diffuse).write_at(i, signal);
                        };
                        if (spec) raw_specular = signal; else raw_diffuse = signal;
                    }
                });
            };
            $if(p.stable != 0u) {
                g.position = make_float4(surface.virtual_position.as_vec3(), camera->linear_depth(surface.depth_position.as_vec3()));
                g.depth_position = make_float4(surface.depth_position.as_vec3(), 1.f);
                g.normal_roughness = make_float4(normalize(surface.virtual_normal.as_vec3()), g.normal_roughness.w);
            };
            // Producer motion is a displacement between projections of the
            // same film sample. Keep it unchanged: a static camera has zero
            // motion even when the subpixel sample moves within the pixel.
        };
        store_guide(p.output, dispatch_dim().x * dispatch_dim().y, i, g);
        Float4 packed_d = make_float4(0.f), packed_s = make_float4(0.f);
        $if(valid_guide(g)) {
            packed_d = pack_signal(raw_diffuse, g.diffuse_factor.xyz());
            packed_s = pack_signal(raw_specular, g.specular_factor.xyz());
        };
        field2d_view(p.packed_diffuse).write_at(i, packed_d); field2d_view(p.packed_specular).write_at(i, packed_s);
    };
    return device().compile(guides, "RELAX-PrepareGuides");
}

Shader<void(PrefixParam)> ReLAX::compile_prefix(bool compact) {
    // Shared ReSTIR already traced the three planes and evaluated their materials.
    Kernel prefix = [&](Var<PrefixParam> p) {
        ocarina::configure_block(8u, 4u);
        Uint i = dispatch_id();
        Bool sparse_suffix = false;
        auto guide = restir_gi::load_pt_reblur_guide(p.planes, restir_gi::PrefixHeaders{p.headers}, p.motion_y,
            Uint2{dispatch_idx().xy()}, Uint2{dispatch_dim().xy()}, Uint{p.plane}, [&](const Uint &instance) -> Uint {
                return pipeline()->geometry().data()->instances().read(instance).mat_id;
            }, &sparse_suffix);
        Uint n = dispatch_dim().x * dispatch_dim().y;
        Bool valid = (guide.identity.w & 1u) != 0u && guide.position.w > 0.f;
        // Shared guides already carry motion in the two factor columns.
        // Reuse the spare motion column for a coarse 32-pixel occupancy map.
        Uint2 packed_header = field2d_view(p.headers).read_at(i);
        Uint4 branches = restir_gi::unpack_prefix_header(packed_header);
        Uint branch = branches[p.plane];
        Bool present = p.plane == 0u || (branch != restir_gi::PrefixInvalid && branch != restir_gi::PrefixQueued);
        Uint count = ocarina::warp_active_count_bits(present);
        $if(thread_idx().x == 0u && thread_idx().y == 0u) {
            field2d_view(p.output).write_at(5u * n + occupancy_index(dispatch_idx().xy(), dispatch_dim().x), make_float4(cast<float>(count)));
        };
        // Later planes overwrite the packed factors. Save the primary
        // displacement and both depths for reprojecting the sum of the planes.
        Bool transmitter = p.plane == 0u && (packed_header.x & restir_gi::PrefixTransmissionBit) != 0u;
        if (compact) {
            $if(p.plane == 0u) {
                Float z = guide.position.w;
                Float dz = f16tof32(guide.identity.w >> 16u);
                // Positive view depth leaves its sign free until ResolveEdges.
                Float tagged_z = select(transmitter, -z, z);
                field2d_view(p.output).write_at(6u * n + i, make_float4(guide.diffuse_factor.w, guide.specular_factor.w, tagged_z, z + dz));
            };
        }
        $if(!valid) {
            // Zero depth skips filtering. Remember occupied misses (sky) for composition.
            Float4 miss = make_float4(cast<float>(present), 0.f, 0.f, 0.f);
            if (compact) {
                write_spatial_miss(p.spatial, present);
            } else { field2d_view(p.output).write_at(i, miss); }
            $return();
        };
        // Nudge the composite toward the transmitted receiver by at most a
        // third of a pixel. Keep the front depths for silhouette rejection.
        if (compact) {
            $if(p.plane == 1u && restir_gi::prefix_has_transmission(branch)) {
                Float4 front = field2d_view(p.output).read_at(6u * n + i);
                Float2 residual = make_float2(guide.diffuse_factor.w, guide.specular_factor.w) - front.xy();
                $if(sparse_suffix) {
                    // The last ideal hit is a proxy for a stochastic continuation.
                    // Project the midpoint between the front and unfolded hit:
                    // both project to this pixel now, so previous depths weight
                    // their screen-space displacements in the previous view.
                    Float z = max(0.f, guide.position.w + f16tof32(guide.identity.w >> 16u));
                    residual *= z / max(z + max(front.w, 0.f), 1e-6f);
                    guide.diffuse_factor.w = front.x + residual.x;
                    guide.specular_factor.w = front.y + residual.y;
                };
                front.xy() += residual * (.33f / max(length(residual), 1.f));
                field2d_view(p.output).write_at(6u * n + i, front);
            };
        }
        // A split primary and an ideal interface at the depth limit both have
        // sparsely sampled residuals. Regular receivers keep their own bandwidth.
        Bool split = p.plane == 0u && branches.y < restir_gi::PrefixQueued && branches.z < restir_gi::PrefixQueued;
        $if(transmitter || restir_gi::prefix_has_transmission(branch)) { guide.identity.w |= Transmission; };
        $if(split) { guide.identity.w |= SplitResidual; };
        $if(sparse_suffix) { guide.identity.w |= TruncatedSuffix; };
        if (compact) {
            // Reprojection only needs motion. The final wavelet pass only
            // needs RGB factors. Keep each half pair contiguous across lanes.
            Float4 df = clamp(guide.diffuse_factor, -65504.f, 65504.f);
            Float4 sf = clamp(guide.specular_factor, -65504.f, 65504.f);
            Uint2 a = encode_fp16(make_float4(df.xyz(), sf.x));
            Uint2 b = encode_fp16(make_float4(sf.yz(), df.w, sf.w));
            field2d_view(p.factors).write_at(i, a.x);
            field2d_view(p.factors).write_at(n + i, a.y);
            field2d_view(p.factors).write_at(2u * n + i, b.x);
            field2d_view(p.factors).write_at(3u * n + i, b.y);
            Uint4 attributes = write_spatial(p.spatial, guide.identity, guide.normal_roughness, guide.position.w);
            field2d_view(p.geometry).write_at(i, as<float4>(attributes));
        } else {
            field2d_view(p.output).write_at(i, guide.position);
            field2d_view(p.output).write_at(2u * n + i, guide.normal_roughness);
            field2d_view(p.output).write_at(6u * n + i, as<float4>(guide.identity));
            field2d_view(p.output).write_at(3u * n + i, guide.diffuse_factor);
            field2d_view(p.output).write_at(4u * n + i, guide.specular_factor);
        }
        Float4 diffuse = field2d_view(p.diffuse).read_at(i), specular = field2d_view(p.specular).read_at(i);
        // A rare, high-energy refracted sample can spread through both
        // temporal moments and the spatial filter. Limit only isolated peaks
        // before demodulation, retaining the lobe ratio and both hit distances.
        $if(restir_gi::prefix_has_transmission(branch)) {
            Float peak = 0.f;
            Uint support = 0u;
            Int2 pixel = make_int2(dispatch_idx().xy());
            Uint2 size = dispatch_dim().xy();
            for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
                if (!x && !y) continue;
                Int2 pos = pixel + make_int2(x, y);
                $if(inside(pos, size)) {
                    Uint tap = pixel_index(pos, size);
                    Uint4 other = restir_gi::unpack_prefix_header(field2d_view(p.headers).read_at(tap));
                    $if(other[p.plane] == branch) {
                        Float l = luminance(field2d_view(p.diffuse).read_at(tap).xyz() + field2d_view(p.specular).read_at(tap).xyz());
                        peak = max(peak, l);
                        support += cast<uint>(l > 0.f);
                    };
                };
            }
            Float l = luminance(diffuse.xyz() + specular.xyz());
            Float limit = select(sparse_suffix, 12.f, 4.f) * peak;
            $if(support >= 4u && l > limit) {
                Float scale = limit / l;
                diffuse.xyz() *= scale;
                specular.xyz() *= scale;
            };
        };
        Float4 d = pack_signal(diffuse, guide.diffuse_factor.xyz());
        Float4 s = pack_signal(specular, guide.specular_factor.xyz());
        if (compact) {
            d.w = select(diffuse.w < 0.f, diffuse.w, d.w);
            field2d_view(p.noisy_d).write_at(i, encode_fp16(d)); field2d_view(p.noisy_s).write_at(i, encode_fp16(s));
        } else {
            field2d_view(p.packed_diffuse).write_at(i, d); field2d_view(p.packed_specular).write_at(i, s);
        }
    };
    return device().compile(prefix, "RELAX-PrepareReSTIR");
}

void ReLAX::compile() noexcept {
    Clock compile_clock;
    // Runtime enable can compile from dispatch(), outside Pipeline::compile().
    // Material guide evaluation needs this scene's LUT bindings on both paths.
    Global::SceneGpuContextScope scene_gpu_context{
        scene().geometry().bindless_array(), scene().geometry().gpu_resource()->device()};
    prepare_guides_ = compile_guides();
    // Specialize the resource layout so the fallback never binds a storage image.
    prepare_prefix_ = compile_prefix(false);
    prepare_compact_prefix_ = compile_prefix(true);
    Kernel publish = [](Var<PublishParam> p) {
        Uint i = dispatch_id();
        field2d_view(p.direct).write_at(i, make_RadType4(field2d_view(p.diffuse).read_at(i).xyz() + field2d_view(p.bypass).read_at(i).xyz(), 1.f));
        field2d_view(p.indirect).write_at(i, make_RadType4(field2d_view(p.specular).read_at(i).xyz(), 1.f));
    };
    publish_ = device().compile(publish, "RELAX-PublishPT");
    // A thin feature may move between stable planes. Reproject their sum
    // with the front surface and bound it to the current local color range.
    auto resolve = [](BufferVar<float4> &guide, auto &output, Uint frame, Uint valid, Float travel) {
        ocarina::configure_block(16u, 8u);
        Uint i = dispatch_id();
        Uint2 size = dispatch_dim().xy();
        Uint n = size.x * size.y;
        Int2 pixel = make_int2(dispatch_idx().xy());
        // The current slot is free after the final wave. The opposite slot
        // still holds the previous resolve across all three planes.
        Uint current = (1u + (frame & 1u)) * n;
        Uint previous = 3u * n - current;
        Float4 motion = field2d_view(guide).read_at(6u * n + i);
        Bool transmission = motion.z < 0.f;
        motion.z = abs(motion.z);
        Float3 c = field2d_view(guide).read_at(i).xyz();
        Float2 pos = make_float2(pixel) - motion.xy();
        Int2 base = make_int2(floor(pos));
        $if(valid != 0u && motion.z > 0.f && inside(base, size) && inside(base + 1, size)) {
            Float2 f = pos - make_float2(base);
            // Opposite taps predict the center along each possible edge.
            // A line needs just one supporting direction, not a majority.
            Float3 lo = make_float3(1e10f), hi = make_float3(0.f);
            Float3 lower = lo, upper = hi;
            Float variation = 0.f;
            Float2 gradient = make_float2(0.f);
            for (int axis = 0; axis < 4; ++axis) {
                Int2 offset = axis == 0 ? make_int2(1, 0) : make_int2(axis - 2, 1);
                Float3 a = field2d_view(guide).read_at(pixel_index(pixel - offset, size)).xyz();
                Float3 b = field2d_view(guide).read_at(pixel_index(pixel + offset, size)).xyz();
                lo = min(lo, min(a, b));
                hi = max(hi, max(a, b));
                // Inverse-luminance weighting limits the reach of HDR glints.
                Float wa = .25f + luminance(a), wb = .25f + luminance(b);
                variation += abs(wa - wb);
                gradient += make_float2(offset) * (wb - wa);
                Float3 estimate = (a * wb + b * wa) / (wa + wb);
                lower = min(lower, estimate);
                upper = max(upper, estimate);
            }
            // At a one-pixel break in a slanted line, two offset pairs
            // disagree but their signed gradients largely cancel. Interpolate
            // there and retain contrast along a coherent edge.
            Float range = luminance(hi - lo);
            Float net = abs(gradient.x) + abs(gradient.y);
            Float gap = saturate((min(variation, 2.f * range) - net) / (range + .001f));
            Float3 supported = clamp(c, lower, upper);
            // A refracted line can be narrower than an opposite pair. Preserve
            // the center within the neighbors' range and sharpen only where
            // their gradients agree. Isolated hot pixels remain bounded.
            Float detail = select(transmission, .5f * (1.f - gap), 0.f);
            supported = lerp(detail, supported, clamp(c, lo, hi));
            Float coherence = saturate(net / (range + .001f) - 1.f);
            // Compensate for detail lost at fractional sample positions.
            Float phase = saturate(4.f * dot(f, 1.f - f));
            Float strength = select(transmission, (.32f + .14f * phase) * coherence, .39f);
            // Avoid amplifying small fluctuations on low-contrast surfaces.
            Float contrast = luminance(upper - lower) / (.015f + .25f * luminance(lower));
            Float gain = lerp(gap, strength * saturate(contrast), -.5f);
            c = clamp(supported + gain * (2.f * supported - lower - upper), lo, hi);
            Float3 history;
            Float support = 0.f;
            // At rest, use the exact texel and avoid twelve identical-phase taps.
            Bool stationary = all(abs(motion.xy()) < 1.f / 512.f);
            $if(stationary) {
                Float4 v = field2d_view(guide).read_at(previous + i);
                history = v.xyz();
                support = cast<float>(abs(v.w - motion.w) <= .02f * motion.z);
            } $else {
                Float4 wx = catrom_weights(f.x), wy = catrom_weights(f.y);
                // Restore contrast on aligned refracted edges without
                // amplifying isolated highlights in the negative lobes.
                Float outer = select(transmission, .75f + .875f * coherence, 1.25f);
                Float3 sum = make_float3(0.f);
                Float mass = 0.f;
                for (int y = -1; y <= 2; ++y) for (int x = -1; x <= 2; ++x) {
                    if ((x == -1 || x == 2) && (y == -1 || y == 2)) continue;
                    Float4 v = field2d_view(guide).read_at(previous + pixel_index(base + make_int2(x, y), size));
                    Float w = wx[x + 1] * wy[y + 1];
                    if (x < 0 || x > 1 || y < 0 || y > 1) w *= outer;
                    // Resample transmitted HDR in square-root space. A bright
                    // glint otherwise pulls its dark edge along with the kernel.
                    Float3 tap = select(transmission, sqrt(max(v.xyz(), make_float3(0.f))), v.xyz());
                    sum += w * tap;
                    mass += w;
                    if (x >= 0 && x <= 1 && y >= 0 && y <= 1) {
                        Float b = (x ? f.x : 1.f - f.x) * (y ? f.y : 1.f - f.y);
                        support += b * cast<float>(abs(v.w - motion.w) <= .02f * motion.z);
                    }
                }
                history = sum / mass;
                // Negative lobes can undershoot black. Clamp before squaring
                // so a negative excursion cannot turn into a second highlight.
                Float3 root = max(history, make_float3(0.f));
                history = select(transmission, root * root, history);
            };
            // Test the central footprint as a whole. Discarding individual
            // background taps would snap a subpixel silhouette to one surface.
            // The front interface overestimates parallax for deeper receivers.
            // Keep depth rejection at the silhouette and fade the bounded
            // history more gradually behind a transmitting surface.
            Float parallax = travel / motion.z;
            // Accumulate stationary low-contrast regions longer, but let
            // highlights and sharp silhouettes respond to the current frame.
            Float feedback = select(stationary, lerp(saturate(contrast), .8f, .65f), .72f);
            Float falloff = select(transmission, .025f, .25f);
            Float weight = feedback * saturate(2.f * support) / (1.f + min(falloff * parallax, 1.f));
            c = lerp(weight, c, clamp(history, lo, hi));
        };
        field2d_view(guide).write_at(current + i, make_float4(c, motion.z));
        const Float4 color = make_float4(c, 1.f);
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(output)>, Texture2DVar>) {
            output.write(dispatch_idx().xy(), ocarina::Env::instance().zero_if_nan_inf(color));
        } else {
            field2d_view(output).write_at(i, color);
        }
    };
    Kernel buffer = [&](BufferVar<float4> guide, BufferVar<float4> output, Uint frame, Uint valid, Float travel) {
        resolve(guide, output, frame, valid, travel);
    };
    Kernel texture = [&](BufferVar<float4> guide, Texture2DVar output, Uint frame, Uint valid, Float travel) {
        resolve(guide, output, frame, valid, travel);
    };
    resolve_edges_ = device().compile(buffer, "RELAX-ResolveEdges");
    resolve_texture_ = device().compile(texture, "RELAX-ResolveEdgesTexture");
    filter_->compile(device());
    compiled_ = true;
    record_time("CompileCPU", 0u, 0u, compile_clock.elapse_ms());
    frame_ = InvalidUI32;
}

CommandBatch ReLAX::dispatch(RealTimeDenoiseInput &input) noexcept {
    CommandBatch ret;
    if (!enabled_) return ret;
    // A pipeline may start in raw mode and enable its selected denoiser later.
    // At dispatch the producer resources and scene context are already ready.
    if (!has_prepared_resources() || !compiled_) { prepare(); compile(); }
    Filter::PassSubmit submit;
    if (profile_file()) submit = [&](CommandBatch commands, string_view stage) {
        Clock clock;
        pipeline()->stream() << commands << synchronize() << commit();
        record_time(stage, input.frame_index, input.layer_index, clock.elapse_ms());
    };
    if (!input.has_lobe_signals) {
        OC_ERROR("RELAX requires explicit diffuse/specular radiance and world-space hit distances");
        return ret;
    }
    const bool shared = input.prepared_reblur_prefix.size() != 0u;
    filter_->prepare(device(), input.resolution, input.layer_count, shared, true);
    const auto &camera = scene().sensor();
    if (frame_ != input.frame_index || camera_revision_ != camera->external_camera_revision()) {
        if (frame_ == InvalidUI32 || frame_ + 1u != input.frame_index || fov_ != camera->fov_y() ||
            projection_revision_ != camera->external_projection_revision()) {
            filter_->reset();
            resolved_frame_ = InvalidUI32;
        }
        previous_raster_ = current_raster_; current_raster_ = camera->host_world_to_raster();
        previous_view_ = current_view_; current_view_ = inverse(camera->host_c2w());
        frame_ = input.frame_index; fov_ = camera->fov_y();
        camera_revision_ = camera->external_camera_revision();
        projection_revision_ = camera->external_projection_revision();
    }
    const float unproject = 2.f * std::tan(radians(camera->fov_y()) * .5f) / static_cast<float>(input.resolution.y);
    GuideParam gp;
    gp.visibility = input.visibility.descriptor(); gp.motion = input.motion_vec.descriptor();
    gp.planes = input.stable_planes.descriptor(); gp.surfaces = input.stable_surfaces.descriptor();
    gp.extensions = input.surface_extensions.descriptor();
    gp.layered = input.layer_count > 1u; gp.stable = input.use_stable_planes; gp.frame = input.frame_index;
    gp.output = filter_->guide_storage().descriptor();
    gp.packed_diffuse = filter_->packed_diffuse().descriptor(); gp.packed_specular = filter_->packed_specular().descriptor();
    gp.diffuse = input.lobe_signals.diffuse_radiance_hitdist.descriptor();
    gp.specular = input.lobe_signals.specular_radiance_hitdist.descriptor();
    if (shared) {
        PrefixParam prefix;
        prefix.planes = input.prepared_reblur_prefix.view_as<ReSTIRGIPrefixPlane>().descriptor();
        prefix.headers = input.prepared_reblur_headers.descriptor();
        prefix.motion_y = input.prepared_reblur_motion_y.descriptor();
        prefix.plane = input.layer_index;
        const size_t pixels = size_t(input.resolution.x) * input.resolution.y;
        prefix.factors = filter_->guide_storage().view(3u * pixels, pixels).view_as<uint>().descriptor();
        if (filter_->compact()) {
            prefix.spatial = filter_->spatial_storage();
            prefix.geometry = filter_->geometry_storage().descriptor();
        }
        prefix.noisy_d = filter_->prepass_diffuse().view_as<uint2>().descriptor();
        prefix.noisy_s = filter_->prepass_specular().view_as<uint2>().descriptor();
        prefix.output = gp.output;
        prefix.diffuse = gp.diffuse; prefix.specular = gp.specular;
        prefix.packed_diffuse = gp.packed_diffuse;
        prefix.packed_specular = gp.packed_specular;
        ret << (filter_->compact() ? prepare_compact_prefix_ : prepare_prefix_)(prefix).dispatch(input.resolution);
    } else {
        ret << prepare_guides_(gp).dispatch(input.resolution);
    }
    if (submit) { submit(ret, "PrepareGuidesAndPack"); ret.clear(); }
    FilterParam p;
    p.shared_planes = shared;
    p.half_resolution_gi = input.half_resolution_gi;
    p.compose = shared && input.allow_fused_composition;
    // Keep the explicit per-lobe AntiFirefly path unchanged.
    const bool resolve = p.compose && filter_->pack_to_prepass() && !filter_->settings.anti_firefly;
    if (p.compose) {
        // Column zero is spare while compact guides use the geometry buffer.
        p.composite = resolve ? filter_->guide_storage().view(0u, size_t(input.resolution.x) * input.resolution.y).descriptor()
                              : frame_buffer().rt_buffer().view().descriptor();
        p.base_radiance = input.layer_index == 0u ? input.prepared_reblur_bypass.descriptor() : p.composite;
    }
    input.composed_lobe_output = p.compose && input.layer_index + 1u == input.layer_count;
    p.frame = input.frame_index; p.history_valid = input.frame_index != 0u;
    p.raw_diffuse = gp.diffuse; p.raw_specular = gp.specular;
    p.output_diffuse = input.lobe_signals.output_diffuse.descriptor();
    p.output_specular = input.lobe_signals.output_specular.descriptor();
    p.camera = input.camera_pos; p.prev_camera = input.prev_camera_pos;
    p.world_to_raster = current_raster_; p.prev_world_to_raster = previous_raster_;
    p.prev_world_to_view = previous_view_;
    auto basis = camera->host_c2w();
    if ((current_raster_ * make_float4(camera->right(), 0.f)).x < 0.f) basis[0] *= -1.f;
    basis[1] *= -1.f;
    p.world_to_ray = transpose(basis);
    p.prev_ray_to_world = inverse(previous_view_);
    if ((previous_raster_ * make_float4(p.prev_ray_to_world[0].xyz(), 0.f)).x < 0.f)
        p.prev_ray_to_world[0] *= -1.f;
    double dt = pipeline()->frame_delta_ms();
    if (!std::isfinite(dt) || dt <= 0.0) dt = 1000.0 / 60.0;
    p.framerate_scale = std::clamp(16.66f / static_cast<float>(dt), .25f, 4.f);
    const auto phase = std::ldexp(float(denoiser::phase_bits(input.frame_index)), -24);
    p.rotator = denoiser::rotation_columns(denoiser::quarter_turn(phase + .5f));
    p.unproject = unproject;
    ret << filter_->dispatch(p, input.layer_index, submit);
    if (resolve && input.composed_lobe_output) {
        const bool valid = resolved_frame_ != InvalidUI32 && resolved_frame_ + 1u == input.frame_index;
        const auto &a = input.camera_pos;
        const auto &b = input.prev_camera_pos;
        const float travel = std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]) / unproject;
        if (auto *target = pipeline()->claim_linear_texture()) {
            ret << resolve_texture_(filter_->guide_storage(), *target, input.frame_index, uint(valid), travel)
                       .dispatch(input.resolution);
        } else {
            ret << resolve_edges_(filter_->guide_storage(), frame_buffer().rt_buffer().view(),
                                  input.frame_index, uint(valid), travel).dispatch(input.resolution);
        }
        resolved_frame_ = input.frame_index;
        if (submit) { submit(ret, "ResolveEdges"); ret.clear(); }
    }
    if (input.channel_kind == RealTimeDenoiseInput::ChannelKind::DiffuseSpecular) {
        PublishParam pp;
        pp.diffuse = p.output_diffuse; pp.specular = p.output_specular;
        pp.bypass = frame_buffer().denoiser_layer_view(frame_buffer().denoiser_bypass(), input.layer_index).descriptor();
        pp.direct = input.direct.descriptor(); pp.indirect = input.indirect.descriptor();
        ret << publish_(pp).dispatch(input.resolution);
        if (submit) { submit(ret, "PublishPT"); ret.clear(); }
    }
    return ret;
}
}

VS_MAKE_CLASS_CREATOR(vision::relax::ReLAX)
