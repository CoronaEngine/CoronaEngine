#include "reblur.h"
#include "base/sensor/primary_jitter.h"
#include "base/mgr/pipeline.h"
#include "base/integral/integrator.h"
#include "base/mgr/evaluation_debug.h"
#include "utils.h"
#include "render_core/integrator/restir/gi/restir_gi_denoiser_prepare.h"
#include <cstdlib>
#include <cstring>
#include <fstream>
#ifdef VISION_REBLUR_EDSL
#include "gpu_runtime/runtime.h"
#include "reblur_resources.h"
#endif

namespace vision::reblur {
namespace {
constexpr uint PreparedPrefix = 2u;
constexpr uint PreparedCompactPrefix = 3u;

#ifdef VISION_REBLUR_EDSL
bool reblur_option_enabled(const char *name) {
    const char *value = std::getenv(name);
    return !value || std::strcmp(value, "0") != 0;
}

void store_native_matrix(std::array<float, 16> &destination, const float4x4 &matrix) {
    for (uint column = 0; column != 4u; ++column)
        for (uint row = 0; row != 4u; ++row)
            destination[column * 4u + row] = matrix[column][row];
}

void update_native_camera(NativeCameraParams &camera, const float4x4 &world_to_raster,
                          const float4x4 &camera_to_world, uint2 size, bool restart, double frame_delta_ms) {
    camera.world_to_view_prev = camera.world_to_view;
    camera.view_to_clip_prev = camera.view_to_clip;
    const auto raster_to_clip = make_float4x4(
        make_float4(2.f / size.x, 0.f, 0.f, 0.f),
        make_float4(0.f, -2.f / size.y, 0.f, 0.f),
        make_float4(0.f, 0.f, 1.f, 0.f), make_float4(-1.f, 1.f, 0.f, 1.f));
    store_native_matrix(camera.world_to_view, inverse(camera_to_world));
    store_native_matrix(camera.view_to_clip, raster_to_clip * world_to_raster * camera_to_world);
    if (restart) {
        camera.world_to_view_prev = camera.world_to_view;
        camera.view_to_clip_prev = camera.view_to_clip;
    }
    camera.frame_delta_ms = frame_delta_ms > 0. ? static_cast<float>(frame_delta_ms) : 1000.f / 60.f;
}

Settings frame_settings(Settings settings, const FilterParam &p, bool restir, bool secondary = false) {
    // Reduce variance before reprojection on reflected and transmitted paths.
    // Keep the final filter tight to avoid spreading the accumulated signal.
    if (restir && secondary) {
        settings.specular_prepass = std::min(100.f, settings.specular_prepass * 1.4f);
        settings.max_radius = std::max(settings.min_radius, settings.max_radius * .75f);
    }
    // Translation separates reflected motion from surface motion. Bound the
    // radiance history as well as the fast luminance response during parallax.
    if (restir && p.history_valid && p.camera != p.prev_camera) {
        settings.responsive_roughness = .5f;
        // Equal frame counts disable fast history in the scheduler.
        if (static_cast<uint>(settings.fast_history) < static_cast<uint>(settings.max_history))
            settings.fast_history = std::min(settings.fast_history, settings.moving_fast_history);
        settings.max_history = std::min(settings.max_history, settings.moving_max_history);
        settings.fast_history = std::min(settings.fast_history, settings.max_history);
        settings.stabilization = std::min(settings.stabilization, 4.f / 5.f);
    }
    return settings;
}
#endif
Settings read_settings(const DataWrap &data, Settings s) {
    auto read = [&](const char *key, float current, float low, float high) {
        const auto it = data.find(key);
        if (it == data.end() || !it->is_number()) return current;
        const auto value = it->get<float>();
        return std::isfinite(value) ? std::clamp(value, low, high) : current;
    };
    s.max_history = read("max_history", s.max_history, 1.f, 63.f);
    s.fast_history = std::min(read("fast_history", s.fast_history, 0.f, 63.f), s.max_history);
    s.moving_max_history = read("moving_max_history", s.moving_max_history, 1.f, 63.f);
    s.moving_fast_history = read("moving_fast_history", s.moving_fast_history, 0.f, 63.f);
    s.history_fix_frames = read("history_fix_frames", s.history_fix_frames, 0.f, 63.f);
    s.history_fix_stride = read("history_fix_stride", s.history_fix_stride, 0.f, 100.f);
    s.diffuse_prepass = read("diffuse_prepass", s.diffuse_prepass, 0.f, 100.f);
    s.specular_prepass = read("specular_prepass", s.specular_prepass, 0.f, 100.f);
    s.max_radius = read("max_radius", s.max_radius, 0.f, 100.f);
    s.min_radius = std::min(read("min_radius", s.min_radius, 0.f, 100.f), s.max_radius);
    s.lobe_fraction = read("lobe_fraction", s.lobe_fraction, 0.f, 1.f);
    s.roughness_fraction = read("roughness_fraction", s.roughness_fraction, 0.f, 1.f);
    s.plane_sensitivity = read("plane_sensitivity", s.plane_sensitivity, 0.f, 1.f);
    s.min_hit_weight = read("min_hit_weight", s.min_hit_weight, 0.f, 1.f);
    s.stabilization = read("stabilization", s.stabilization, 0.f, 1.f);
    s.antilag_sigma = read("antilag_sigma", s.antilag_sigma, 0.f, 10.f);
    s.antilag_sensitivity = read("antilag_sensitivity", s.antilag_sensitivity, 0.f, 10.f);
    if (data.contains("anti_firefly") && data["anti_firefly"].is_boolean())
        s.anti_firefly = data["anti_firefly"].get<bool>();
    s.reconstruction = static_cast<HitDistanceReconstructionMode>(
        static_cast<uint>(read("reconstruction", static_cast<float>(s.reconstruction), 0.f, 2.f)));
    return s;
}
}
ReBLUR::ReBLUR(const DenoiserDesc &desc) : Denoiser(desc), scene_settings_(desc.parameter_set().data()) {
    apply_settings(DataWrap::object());
}
void ReBLUR::apply_settings(const DataWrap &overrides) {
    auto configure = [&](Settings defaults, const char *channel = nullptr) {
        auto apply = [&](const DataWrap &data, Settings base) {
            if (!channel || !data.contains(channel) || !data[channel].is_object())
                return read_settings(data, base);
            auto merged = data;
            merged.update(data[channel]);
            return read_settings(merged, base);
        };
        return apply(overrides, apply(scene_settings_, defaults));
    };
    filter_->settings = configure({});
    // A direct sample has a much tighter footprint than a reused GI path.
    // Apply the scene and live overrides last, including explicit zero radii.
    Settings gi;
    gi.diffuse_prepass = 5.f; gi.specular_prepass = 10.f;
    gi.min_radius = .6f; gi.max_radius = 12.f;
    gi.plane_sensitivity = .006f; gi.min_hit_weight = .05f;
    gi.fast_history = 8.f; gi.max_history = 46.f;
    gi.moving_fast_history = 6.f;
    // Let stabilization reject stale luminance outside the local one-sigma
    // band without shortening history on surfaces that still agree.
    gi.antilag_sigma = 1.f; gi.antilag_sensitivity = 1.f;
    // Retain temporal clamping but avoid clipping isolated highlights a
    // second time against the wide HistoryFix neighborhood.
    gi.anti_firefly = 0u;
    indirect_settings_ = configure(gi, "indirect");
    Settings di;
    di.diffuse_prepass = 2.f; di.specular_prepass = 4.f;
    di.min_radius = .5f; di.max_radius = 7.f;
    di.plane_sensitivity = .004f; di.min_hit_weight = .03f;
    di.fast_history = 5.f; di.max_history = 28.f;
    di.antilag_sigma = 1.f; di.antilag_sensitivity = 1.f;
    di.anti_firefly = 0u;
    direct_settings_ = configure(di, "direct");
}
bool ReBLUR::set_reblur_settings(const DataWrap& data) noexcept {
    if (settings_override_ == data) return false;
    if (!data.is_object()) return false;
    apply_settings(data);
    settings_override_ = data;
    filter_->reset();
    frame_ = InvalidUI32;
    return true;
}
static DataWrap settings_data(const Settings &s) {
    return DataWrap{{"max_history", s.max_history}, {"fast_history", s.fast_history},
        {"moving_max_history", s.moving_max_history}, {"moving_fast_history", s.moving_fast_history},
        {"history_fix_frames", s.history_fix_frames}, {"history_fix_stride", s.history_fix_stride},
        {"diffuse_prepass", s.diffuse_prepass}, {"specular_prepass", s.specular_prepass},
        {"min_radius", s.min_radius}, {"max_radius", s.max_radius},
        {"lobe_fraction", s.lobe_fraction}, {"roughness_fraction", s.roughness_fraction},
        {"plane_sensitivity", s.plane_sensitivity}, {"min_hit_weight", s.min_hit_weight},
        {"stabilization", s.stabilization}, {"antilag_sigma", s.antilag_sigma},
        {"antilag_sensitivity", s.antilag_sensitivity}, {"anti_firefly", bool(s.anti_firefly)},
        {"reconstruction", static_cast<uint>(s.reconstruction)}};
}
DataWrap ReBLUR::reblur_settings() const {
    if (!restir_layers_) return settings_data(filter_->settings);
    auto settings = settings_data(indirect_settings_);
    if (restir_layers_ > StablePlaneCount) settings["direct"] = settings_data(direct_settings_);
    return settings;
}
void ReBLUR::prepare() noexcept {
    update_resolution(frame_buffer().raytracing_resolution());
}
void ReBLUR::update_resolution(uint2 resolution) noexcept {
#ifdef VISION_REBLUR_EDSL
    // The standalone EDSL path does not use the fallback filter's histories
    // or scratch buffers, including during the initial prepare.
    // Initial prepare precedes compile: derive the same layout before allocating
    // so fused EDSL never transiently allocates the unused 80-byte guide cache.
    const bool compact = dispatcher_
        ? compact_guides_
        : reblur_option_enabled("REBLUR_FUSE_GUIDES") &&
            reblur_option_enabled("REBLUR_COMPACT_GUIDE_CACHE");
    // ReSTIR supplies scratch at dispatch. Defer the allocation decision until
    // we know whether this frame actually uses the shared plane path.
    const bool defer_guide = compact && pipeline()->renderer().integrator()->impl_type() == "rt";
    filter_->prepare_native(device(), resolution, compact, defer_guide);
#else
    filter_->prepare(device(), resolution, pipeline()->renderer().integrator()->stable_planes_enabled() ? 3u : 1u);
#endif
    filter_->reset(); frame_ = InvalidUI32;
}
void ReBLUR::set_enabled(bool enabled) noexcept {
    if (enabled_ != enabled) { filter_->reset(); frame_ = InvalidUI32; }
    enabled_ = enabled;
}
void ReBLUR::set_stable_planes_enabled(bool enabled) noexcept {
#ifndef VISION_REBLUR_EDSL
    if (has_prepared_resources()) filter_->prepare(device(), frame_buffer().raytracing_resolution(), enabled ? 3u : 1u);
#endif
    filter_->reset(); frame_ = InvalidUI32;
}
template<typename Param, bool compact>
Shader<void(Param)> ReBLUR::compile_guides(bool prefix_only) noexcept {
    Global::SceneGpuContextScope scene_gpu_context{scene().geometry().bindless_array(), device()};
    auto &camera = scene().sensor(); auto &sampler = renderer().sampler();
    Kernel guides = [&](Var<Param> parameters) {
        auto &p = [&]() -> auto & {
            if constexpr (std::is_same_v<Param, GuideParam>) return parameters;
#ifdef VISION_REBLUR_EDSL
            else return parameters.guide;
#endif
        }();
        Uint i = dispatch_id();
        Float2 repaired_hits = make_float2(-1.f);
        auto publish_guide = [&](const Var<Guide> &guide) {
            if constexpr (compact) {
                $if(parameters.pack.defer_unpack == 0u) {
                    auto output = p.output.template soa_view_var<CompactGuide>();
                    Float z = guide.position.w;
                    Bool valid = (guide.identity.w & 1u) != 0u && !ocarina::isnan(z) && !ocarina::isinf(z) &&
                        z > 0.f && z < parameters.pack.constants.gDenoisingRange;
                    if (prefix_only) {
                        // An absent plane alone is insufficient: if the previous plane was
                        // valid here, neighboring taps still need freshly cleared inputs.
                        $if(parameters.pack.reuse_invalid_inputs != 0u && !valid) {
                            $if(output.diffuse_depth.read(i).w == 0.f) { $return(); };
                        };
#ifdef VISION_REBLUR_EDSL
                        // Use this guide while it is still in registers. Direct
                        // repairs non-primary receivers in its own Pack.
                        $if(parameters.pack.paired_direct != 0u && p.prepared_plane == 0u) {
                            Int2 pos = make_int2(dispatch_idx().xy());
                            $if(valid) {
                                Uint direct = i + StablePlaneCount * p.size.x * p.size.y;
                                edsl::emit_pack_radiance(parameters.pack, pos, make_float4(guide.diffuse_factor.xyz(), z),
                                    make_float4(guide.specular_factor.xyz(), guide.normal_roughness.w),
                                    p.diffuse.read(direct), p.specular.read(direct), true);
                            } $else {
                                edsl::Image<float4, edsl::Format::RGBA16Float>{parameters.pack.outputs.t6}.write_in_bounds(pos, make_float4(0.f));
                                edsl::Image<float4, edsl::Format::RGBA16Float>{parameters.pack.outputs.t7}.write_in_bounds(pos, make_float4(0.f));
                            };
                        };
#endif
                    }
                    // Both Unpack variants test diffuse_depth.w before reading specular_roughness.
                    output.diffuse_depth.write(i, make_float4(guide.diffuse_factor.xyz(), select(valid, z, 0.f)));
                    $if(valid) {
                        output.specular_roughness.write(i, make_float4(guide.specular_factor.xyz(), guide.normal_roughness.w));
                    };
                };
            } else {
                guide_view(p.output).write(i, guide);
            }
#ifdef VISION_REBLUR_EDSL
            if constexpr (!std::is_same_v<Param, GuideParam>) edsl::emit_pack_pixel(parameters.pack, guide, repaired_hits);
#endif
        };
        auto publish_prefix = [&](const auto &planes) {
            Uint selected = p.prepared_plane;
#ifdef VISION_REBLUR_EDSL
            if constexpr (compact) {
                $if(parameters.pack.sparse_secondary != 0u) {
                    // Both composing Unpacks skip this pair. Publish geometry only;
                    // the depth sentinel masks stale radiance at neighborhood reads.
                    Uint4 header = restir_gi::unpack_prefix_header(p.prepared_headers.read(i));
                    $if(header.y == restir_gi::PrefixInvalid && header.z == restir_gi::PrefixInvalid) {
                        $if(parameters.pack.reuse_invalid_inputs == 0u) {
                            edsl::clear_pack_geometry(parameters.pack, make_int2(dispatch_idx().xy()));
                        };
                        $return();
                    };
                };
            }
#endif
            Bool absent = false;
            // The DI signal owns a history, but follows Build's dominant receiver.
            // The low bits of header.w survive packing in the second word.
            $if(selected == StablePlaneCount) {
                Uint receiver = p.prepared_headers.read(i).y & 3u;
#ifdef VISION_REBLUR_EDSL
                if constexpr (compact) {
                    // A valid primary receiver uses the same normal, depth, motion
                    // and disocclusion inputs. Only the two radiance images change.
                    $if(parameters.pack.reuse_primary_guide != 0u && receiver == 0u) {
                        $if(parameters.pack.paired_direct != 0u) { $return(); };
                        auto cached = p.output.template soa_view_var<CompactGuide>();
                        Float4 diffuse_depth = cached.diffuse_depth.read(i);
                        $if(diffuse_depth.w > 0.f) {
                            edsl::emit_pack_radiance(parameters.pack, make_int2(dispatch_idx().xy()), diffuse_depth,
                                cached.specular_roughness.read(i), p.diffuse.read(i), p.specular.read(i));
                            $return();
                        };
                    };
                }
#endif
                absent = receiver == 3u;
                selected = select(absent, 0u, receiver);
            };
            auto guide = restir_gi::load_pt_reblur_guide(planes,
                restir_gi::PrefixHeaders{p.prepared_headers}, p.prepared_motion_y,
                Uint2{dispatch_idx().xy()}, Uint2{p.size}, selected, [&](const Uint &instance) -> Uint {
                    // Only the full diagnostic guide stores material identity.
                    if constexpr (compact) return Uint{0u};
                    else return pipeline()->geometry().data()->instances().read(instance).mat_id;
                });
            $if(absent) { guide.identity.w = 0u; };
            publish_guide(guide);
        };
        // Select the fused GI kernel on the host so it contains no material
        // evaluator or guide ray queries. Standalone preparation handles all inputs.
        if (prefix_only) {
            if constexpr (compact) {
                $if(p.prepared == PreparedCompactPrefix) {
                    publish_prefix(restir_gi::CompactTerminals{p.compact_prefix});
                    $return();
                };
            }
            publish_prefix(p.prepared_prefix);
            return;
        }
        if constexpr (std::is_same_v<Param, GuideParam>) {
            $if(p.prepared == PreparedPrefix) { publish_prefix(p.prepared_prefix); $return(); };
        }
        $if(p.prepared != 0u) {
            publish_guide(p.prepared_guides.read(i));
            $return();
        };
        $if(p.layered != 0u) {
            // Test the small validity field before loading the surface, camera
            // and sampler state for mostly empty secondary stable planes.
            $if(p.planes.read(i)->valid() == 0u) {
                Var<Guide> empty;
                empty.position = make_float4(0.f); empty.normal_roughness = make_float4(0.f, 0.f, 1.f, 1.f);
                empty.diffuse_factor = make_float4(1.f, 1.f, 1.f, 0.f); empty.specular_factor = empty.diffuse_factor;
                empty.identity = make_uint4(0u);
                publish_guide(empty);
                $return();
            };
        };
        camera->load_data(); sampler->load_data();
        sampler->set_seed(dispatch_idx().xy(), p.frame, 1024u);
        Var<Guide> g;
        g.position = make_float4(0.f); g.normal_roughness = make_float4(0.f, 0.f, 1.f, 1.f);
        g.diffuse_factor = make_float4(1.f, 1.f, 1.f, 0.f); g.specular_factor = g.diffuse_factor;
        g.identity = make_uint4(0u); Float2 motion = p.motion.read(i);
        TriangleHitVar hit = p.visibility.read(i);
        Float3 eye = camera->device_position(), prefix = make_float3(1.f);
        Bool valid = hit->is_hit();
        SurfaceDataVar surface;
        Uint branch = 1u, instance_hash = hit.inst_id;
        $if(p.layered != 0u) {
            auto plane = p.planes.read(i);
            surface = plane.surface; hit = surface.hit;
            eye = plane.extension.view_pos.as_vec3(); prefix = plane.extension.throughput.as_vec3();
            valid = plane->valid() != 0u && hit->is_hit();
            branch = plane.branch_sequence; instance_hash = guide_instance(hit.inst_id, plane.instance_hash);
            motion = plane->motion();
#ifdef VISION_REBLUR_EDSL
            if (dispatcher_) {
                // The filter relaxes disocclusion and roughness where extended
                // stable paths diverge. Store its R8 mix in spare validity bits.
                $if(plane.depth > 0u && valid) {
                    Float divergence = 0.f;
                    Float3 direction = normalize(plane.extension.final_direction.as_vec3());
                    Int2 pixel = make_int2(i % p.size.x, i / p.size.x);
                    for (const int2 offset : {make_int2(-1, 0), make_int2(1, 0),
                                               make_int2(0, -1), make_int2(0, 1)}) {
                        Int2 neighbor_pixel = clamp(pixel + offset, make_int2(0), make_int2(p.size) - 1);
                        Uint neighbor_index = cast<uint>(neighbor_pixel.y) * p.size.x + cast<uint>(neighbor_pixel.x);
                        auto neighbor = p.planes.read(neighbor_index);
                        $if(neighbor->valid() == 0u || neighbor.branch_sequence == InvalidUI32) {
                            divergence += .02f;
                        } $else {
                            divergence += 1.f - dot(direction, normalize(neighbor.extension.final_direction.as_vec3()));
                        };
                    }
                    Float mix = saturate((divergence - .00002f) * 25.f);
                    g.identity.w = 1u | (cast<uint>(mix * 255.f + .5f) << 8u);
                };
            }
#endif
        } $else {
            $if(p.stable != 0u) {
                surface = p.surfaces.read(i); hit = surface.hit;
                valid = hit->is_hit(); branch = surface.stable_branch;
                $if(surface.is_replaced != 0u) {
                    auto extension = p.extensions.read(i);
                    eye = extension.view_pos.as_vec3(); prefix = extension.throughput.as_vec3();
                };
            };
        };
        $if(valid) {
            auto it = pipeline()->geometry().compute_surface_interaction(hit, eye);
            g.position = make_float4(it.pos, camera->linear_depth(it.pos));
            g.identity = make_uint4(instance_hash, it.material_id(), branch, g.identity.w | 1u);
            $if(p.has_motion_depth != 0u && p.layered == 0u && p.stable == 0u) {
                // Reuse the guide's explicit depth-motion encoding consumed by ReBLUR.
                g.identity.w |= 2u | (ocarina::f32tof16(Float{p.motion_depth.read(i)}) << 16u);
            };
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
                    Float3 diffuse_factor = safe_rgb(spectrum()->linear_srgb(d, swl) * prefix);
                    Float3 specular_factor = safe_rgb(spectrum()->linear_srgb(s, swl) * prefix);
                    for (uint c = 0; c < 3u; ++c) { g.diffuse_factor[c] = diffuse_factor[c]; g.specular_factor[c] = specular_factor[c]; }
                    // Independent lobe guide rays preserve valid black samples without changing estimator RNG.
                    for (bool spec : {false, true}) {
                        Float4 signal = spec ? p.specular.read(i) : p.diffuse.read(i);
                        Float3 factor = spec ? g.specular_factor.xyz() : g.diffuse_factor.xyz();
                        $if(signal.w == 0.f && any(factor > 0.f)) {
                            auto sample = bsdf.sample_lobe(it.wo, sampler, spec);
                            $if(sample.valid()) {
                                auto ray = it.spawn_ray(sample.wi);
                                auto h = pipeline()->geometry().trace_closest(ray);
                                Float distance = scene().device_world_diameter();
                                $if(h->is_hit()) {
                                    auto next = pipeline()->geometry().compute_surface_interaction(h, false);
                                    distance = length(next.pos - it.pos);
                                };
                                signal.w = max(distance, 1e-5f);
                            };
                            if (spec) p.specular.write(i, signal); else p.diffuse.write(i, signal);
#ifdef VISION_REBLUR_EDSL
                            if constexpr (!std::is_same_v<Param, GuideParam>) {
                                if (spec) repaired_hits.y = signal.w; else repaired_hits.x = signal.w;
                            }
#endif
                        };
                    }
                });
            };
            $if(p.stable != 0u) {
                g.position = make_float4(surface.virtual_position.as_vec3(), camera->linear_depth(surface.virtual_position.as_vec3()));
                g.normal_roughness = make_float4(normalize(surface.virtual_normal.as_vec3()), g.normal_roughness.w);
            };
            // Producer motion is a displacement between projections of the
            // same film sample. Keep it unchanged: a static camera has zero
            // motion even when the subpixel sample moves within the pixel.
        };
        g.diffuse_factor.w = motion.x; g.specular_factor.w = motion.y;
        publish_guide(g);
    };
    guides.function()->set_block_dim(8u, 8u, 1u);
    if (const char *block = std::getenv("REBLUR_GUIDE_BLOCK")) {
        if (std::strcmp(block, "16x8") == 0) guides.function()->set_block_dim(16u, 8u, 1u);
        else if (std::strcmp(block, "64x1") == 0) guides.function()->set_block_dim(64u, 1u, 1u);
    }
    return device().compile(guides, std::is_same_v<Param, GuideParam> ? "REBLUR-PrepareGuides" : "REBLUR-EDSL-Pack");
}

void ReBLUR::compile() noexcept {
    // Both material-evaluating variants must recapture the current scene on first use.
    prepare_guides_ = {};
#ifdef VISION_REBLUR_EDSL
    prepare_and_pack_ = {};
    fuse_guides_ = reblur_option_enabled("REBLUR_FUSE_GUIDES");
    compact_guides_ = fuse_guides_ && reblur_option_enabled("REBLUR_COMPACT_GUIDE_CACHE");
    const bool reuse_programs = dispatcher_ && dispatcher_->matches(device(), compact_guides_);
    // Only the compact prefix kernel gets every resource from its dispatch arguments.
    // The full guide also reads material IDs from the scene's instance buffer.
    if (!reuse_programs || !compact_guides_) pack_prefix_ = {};
    if (reuse_programs) dispatcher_->reset_history();
    else dispatcher_ = make_shared<ReblurDispatcher>(device(), compact_guides_);
#else
    constexpr bool reuse_programs = false;
#endif
    if (!reuse_programs) {
        Kernel publish = [](Var<PublishParam> p) {
            Uint i = dispatch_id();
            p.direct.write(i, make_RadType4(p.diffuse.read(i).xyz() + p.bypass.read(i).xyz(), 1.f));
            p.indirect.write(i, make_RadType4(p.specular.read(i).xyz(), 1.f));
        };
        publish_ = device().compile(publish, "REBLUR-PublishPT");
    }
#ifdef VISION_REBLUR_EDSL
    if (!dispatcher_)
#endif
        filter_->compile(device());
    frame_ = InvalidUI32;
}

CommandBatch ReBLUR::dispatch(RealTimeDenoiseInput &input) noexcept {
    CommandBatch ret;
    input.composed_lobe_output = false;
    if (!enabled_) return ret;
    if (!input.has_lobe_signals) {
        OC_ERROR("REBLUR requires explicit diffuse/specular radiance and world-space hit distances");
        return ret;
    }
#ifdef VISION_REBLUR_EDSL
    const bool borrow_guide = dispatcher_ && compact_guides_ &&
        input.reblur_guide_scratch.size() == size_t(input.resolution.x) * input.resolution.y * sizeof(CompactGuide);
    if (dispatcher_) filter_->prepare_native(device(), input.resolution, compact_guides_, borrow_guide);
    else
#else
    constexpr bool borrow_guide = false;
#endif
        filter_->prepare(device(), input.resolution, input.layer_count);
    const auto &camera = scene().sensor();
    if (frame_ != input.frame_index || camera_revision_ != camera->external_camera_revision()) {
        const bool restart = frame_ == InvalidUI32 || frame_ + 1u != input.frame_index || fov_ != camera->fov_y() ||
                             projection_revision_ != camera->external_projection_revision();
        if (restart) filter_->reset();
        previous_raster_ = current_raster_; current_raster_ = camera->host_world_to_raster();
#ifdef VISION_REBLUR_EDSL
        if (dispatcher_) {
            update_native_camera(native_camera_, current_raster_, camera->host_c2w(),
                                 input.resolution, restart, pipeline()->frame_delta_ms());
            const bool jittered = frame_buffer().impl_type() == "normal" &&
                                  pipeline()->renderer().integrator()->jitter_primary_samples();
            const auto phase = jittered ? primary_jitter(input.frame_index) : make_float2(0.f);
            native_camera_.jitter_prev = native_camera_.jitter;
            native_camera_.jitter = {phase.x, phase.y};
            if (restart) native_camera_.jitter_prev = native_camera_.jitter;
        }
#endif
        frame_ = input.frame_index; fov_ = camera->fov_y();
        camera_revision_ = camera->external_camera_revision();
        projection_revision_ = camera->external_projection_revision();
    }
    GuideParam gp;
    gp.visibility = input.visibility.descriptor(); gp.motion = input.motion_vec.descriptor();
    gp.motion_depth = input.motion_depth.descriptor();
    gp.has_motion_depth = input.motion_depth.size() != 0u;
    gp.planes = input.stable_planes.descriptor(); gp.surfaces = input.stable_surfaces.descriptor();
    gp.extensions = input.surface_extensions.descriptor();
    gp.size = input.resolution;
    gp.layered = input.layer_count > 1u; gp.stable = input.use_stable_planes; gp.frame = input.frame_index;
    gp.output = borrow_guide ? input.reblur_guide_scratch : filter_->guides().descriptor();
    gp.diffuse = input.lobe_signals.diffuse_radiance_hitdist.descriptor();
    gp.specular = input.lobe_signals.specular_radiance_hitdist.descriptor();
    const auto &prefix = input.prepared_reblur_prefix;
    gp.prepared = uint(input.prepared_reblur_guides.size() != 0u);
    if (prefix.size() != 0u) {
        if (prefix.size() == size_t(gp.size.x) * gp.size.y * StablePlaneCount * sizeof(ReSTIRGICompactPrefix)) {
            gp.prepared = PreparedCompactPrefix;
            gp.compact_prefix = prefix.view_as<ReSTIRGICompactPrefix>().descriptor();
        } else {
            gp.prepared = PreparedPrefix;
            gp.prepared_prefix = prefix.view_as<ReSTIRGIPrefixPlane>().descriptor();
        }
    }
    gp.prepared_headers = input.prepared_reblur_headers.descriptor();
    gp.prepared_motion_y = input.prepared_reblur_motion_y.descriptor();
    gp.prepared_plane = input.layer_index;
    gp.prepared_guides = input.prepared_reblur_guides.view_as<Guide>().descriptor();
#ifdef VISION_REBLUR_EDSL
    if (!dispatcher_ || !fuse_guides_)
#endif
    {
        if (!prepare_guides_) prepare_guides_ = compile_guides<GuideParam>(false);
        ret << prepare_guides_(gp).dispatch(input.resolution);
    }
#ifdef VISION_REBLUR_EDSL
    const auto guide_debug_directory = evaluation_debug::directory(input.frame_index);
    if (!fuse_guides_ && !guide_debug_directory.empty()) {
        std::filesystem::create_directories(guide_debug_directory);
        auto guides = std::make_shared<std::vector<std::byte>>(filter_->guides().size());
        auto diffuse = std::make_shared<std::vector<float4>>(gp.size.x * gp.size.y);
        auto specular = std::make_shared<std::vector<float4>>(gp.size.x * gp.size.y);
        ret << filter_->guides().download(guides->data())
            << input.lobe_signals.diffuse_radiance_hitdist.download(diffuse->data())
            << input.lobe_signals.specular_radiance_hitdist.download(specular->data()) << synchronize();
        ret << [guide_debug_directory, layer = input.layer_index, guides, diffuse, specular] {
            auto write = [&](const char *field, const auto &data) {
                std::ofstream file(guide_debug_directory / ("guide_layer_" + std::to_string(layer) + "_" + field + ".bin"), std::ios::binary);
                file.write(reinterpret_cast<const char *>(data.data()), data.size() * sizeof(data[0]));
            };
            write("guides", *guides); write("raw_diffuse", *diffuse); write("raw_specular", *specular);
        };
    }
#endif
    FilterParam p;
    p.frame = input.frame_index; p.history_valid = input.frame_index != 0u;
    p.raw_diffuse = gp.diffuse; p.raw_specular = gp.specular;
    p.output_diffuse = input.lobe_signals.output_diffuse.descriptor();
    p.output_specular = input.lobe_signals.output_specular.descriptor();
    p.camera = input.camera_pos; p.prev_camera = input.prev_camera_pos;
    p.world_to_raster = current_raster_; p.prev_world_to_raster = previous_raster_;
    p.unproject = 2.f * std::tan(radians(camera->fov_y()) * .5f) / static_cast<float>(input.resolution.y);
    const auto frame_delta_ms = pipeline()->frame_delta_ms();
    p.frame_rate_scale = frame_delta_ms > 0.0 ? std::max(33.333f / static_cast<float>(frame_delta_ms), 1.f) : 1.f;
#ifdef VISION_REBLUR_EDSL
    if (dispatcher_) {
        p.guide = gp.output;
        p = filter_->native_parameters(p, input.layer_index);
        ReblurDispatcher::PackCommand prepare_and_pack;
        if (fuse_guides_) prepare_and_pack = [this, gp](const edsl::Dispatch &parameters) {
            GuidePackParam fused; fused.guide = gp; fused.pack = parameters;
            const bool prefix = gp.prepared >= PreparedPrefix;
            auto &pack = prefix ? pack_prefix_ : prepare_and_pack_;
            if (!pack) {
                pack = compact_guides_ ? compile_guides<GuidePackParam, true>(prefix)
                                       : compile_guides<GuidePackParam>(prefix);
            }
            return pack(fused).dispatch(gp.size);
        };
        edsl::ComposeParam composition;
        const edsl::ComposeParam *compose = nullptr;
        auto matches = [](const auto &a, const auto &b) {
            return a.native() == b.native() && a.offset_in_byte() == b.offset_in_byte() && a.size() == b.size();
        };
        const bool defer_unpack = input.compose_only &&
            matches(input.lobe_signals.diffuse_radiance_hitdist, input.lobe_signals.output_diffuse) &&
            matches(input.lobe_signals.specular_radiance_hitdist, input.lobe_signals.output_specular);
        const uint pixels = input.resolution.x * input.resolution.y;
        const bool can_compose = input.allow_fused_composition && fuse_guides_ && compact_guides_ &&
            reblur_option_enabled("REBLUR_COMPOSE_IN_UNPACK") &&
            input.channel_kind == RealTimeDenoiseInput::ChannelKind::DirectIndirect;
        edsl::RestirComposeParam plane;
        const bool restir = can_compose && gp.prepared >= PreparedPrefix &&
            (input.layer_count == StablePlaneCount || input.layer_count == StablePlaneCount + 1u) &&
            input.prepared_reblur_bypass.size() == pixels;
        if (restir) {
            plane.bypass = input.prepared_reblur_bypass.descriptor();
            plane.headers = input.prepared_reblur_headers.descriptor();
            plane.output = frame_buffer().rt_buffer().view().descriptor();
            plane.layer = input.layer_index;
            plane.cache_primary = uint(borrow_guide && input.layer_count == StablePlaneCount + 1u);
            plane.stacked_lobes = uint(input.lobe_signals.diffuse_radiance_hitdist.size() == pixels * (StablePlaneCount + 1u) &&
                                        input.lobe_signals.specular_radiance_hitdist.size() == pixels * (StablePlaneCount + 1u));
        }
        if (can_compose && !restir && (input.layer_count == 1u || input.layer_count == StablePlaneCount) &&
            (defer_unpack || input.layer_index + 1u == input.layer_count)) {
            auto &fb = frame_buffer();
            // External-buffer standalone callers retain their original path.
            if (fb.denoiser_diffuse_size() >= size_t(pixels) * input.layer_count &&
                matches(input.lobe_signals.output_diffuse, fb.denoiser_layer_view(fb.denoiser_diffuse(), input.layer_index)) &&
                matches(input.lobe_signals.output_specular, fb.denoiser_layer_view(fb.denoiser_specular(), input.layer_index))) {
                composition.diffuse = fb.denoiser_diffuse().view().descriptor();
                composition.specular = fb.denoiser_specular().view().descriptor();
                composition.bypass = fb.denoiser_bypass().view().descriptor();
                composition.stable_radiance = fb.stable_radiance().view().descriptor();
                composition.output = fb.rt_buffer().view().descriptor();
                composition.layer_count = input.layer_count; composition.layer_index = input.layer_index;
                composition.layered = uint(input.layer_count > 1u);
                composition.direct_factor = input.stable_radiance_factor;
                compose = &composition;
            }
        }
        restir_layers_ = prefix.size() ? input.layer_count : 0u;
        const auto &base = !restir_layers_ ? filter_->settings :
            input.layer_index == StablePlaneCount ? direct_settings_ : indirect_settings_;
        const auto settings = frame_settings(base, p, prefix.size() != 0u,
                                             input.layer_index > 0u && input.layer_index < StablePlaneCount);
        ret << dispatcher_->dispatch(p, native_camera_, input.layer_index, settings, p.history_valid == 0u,
                               prepare_and_pack, compose, compose && defer_unpack, restir ? &plane : nullptr, input.layer_count);
        input.composed_lobe_output = (restir || compose) && input.layer_index + 1u == input.layer_count;
    } else
#endif
    ret << filter_->dispatch(p, input.layer_index);
    if (input.channel_kind == RealTimeDenoiseInput::ChannelKind::DiffuseSpecular) {
        PublishParam pp;
        pp.diffuse = p.output_diffuse; pp.specular = p.output_specular;
        pp.bypass = frame_buffer().denoiser_layer_view(frame_buffer().denoiser_bypass(), input.layer_index).descriptor();
        pp.direct = input.direct.descriptor(); pp.indirect = input.indirect.descriptor();
        ret << publish_(pp).dispatch(input.resolution);
    }
    return ret;
}
}

VS_MAKE_CLASS_CREATOR(vision::reblur::ReBLUR)
