#pragma once

#include "gpu_runtime/material_compile_batch.h"
#include "di_radiance.h"
#include "di_settings.h"
#include "base/color/spectrum.h"
#include "common.h"
#include "candidates.h"
#include "reuse.h"
#include "denoiser_signals.h"
#include "base/alias_table.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>

namespace vision {

// Static RGB, pinhole ReSTIR DI using area lights, directional lights and sky.
class ReSTIRDI final : private Toolkit {
    static constexpr uint has_history_bit = 1u;
    static constexpr uint same_geometry_bit = 2u;
    static constexpr uint jitter_bit = 4u;
    ReservoirHistory sample_history_;
    uint2 extent_{};
    FrameBuffer *frame_buffer_{};
    uint light_count_{};
    uint area_light_count_{};
    bool has_two_sided_emitters_{};
    uint directional_light_count_{};
    uint environment_index_{InvalidUI32};
    uint previous_frame_{InvalidUI32};
    WP<const GeometryGpuResource> previous_geometry_;
    uint64_t previous_geometry_revision_{};
    std::string mode_;
    ReSTIRGI *shared_gi_{};
    bool publish_gi_proposal_{};
    bool lobe_signals_{};
    restir::ScreenField<float4> denoiser_diffuse_, denoiser_specular_, denoiser_bypass_;
    // Position history may straddle the shared DI/GI reservoir region.
    restir::ScreenField<uint4> surfaces0_;
    restir::ScreenField<uint2> surface_normals_;
    restir::ScreenField<uint4> previous_hits_, previous_views_;
    restir::ScreenField<restir_di::Reservoir> reservoirs_;
    GpuBuffer<uint2> ris_;
    GpuBuffer<float4> ris_points_;
    GpuBuffer<float2> neighbors_;
    GpuBuffer<uint4> light_primitives_;
    GpuBuffer<restir_di::LightTriangleGeometry> light_geometry_;
    GpuBuffer<float> probabilities_;
    GpuBuffer<uint> light_bases_;
    // DI indexes individual triangles and directionals, unlike LightSampler's
    // flat light list. The sky slot is also needed by GI's shared shade pass.
    GpuBuffer<uint> sky_slot_;
    GpuBuffer<uint2> light_alias_;
    // Keep unnormalized powers so editing the sun can update the distribution
    // without recreating the buffers captured by the compiled DI kernels.
    vector<float> emitter_powers_;
    bool environment_lit_{};
    float light_world_radius_{};
    Shader<void()> prepare_light_geometry_;
    Shader<void(uint)> shade_;
    restir_di::ReuseSchedule schedule_;
    Shader<void(uint, uint)> presample_, candidates_;
    Shader<void(uint, uint3, uint)> reuse_, spatial_;

    [[nodiscard]] bool shared_shading() const noexcept { return shared_gi_ && shared_gi_->native_reblur_enabled() && lobe_signals_; }

    template<typename T>
    [[nodiscard]] static GpuBuffer<T> uploaded(const vector<T> &values, const char *name) {
        auto result = device().create_buffer<T>(values.size(), name);
        result.upload_immediately(values.data());
        return result;
    }

    void upload_light_selection(bool lit) {
        light_world_radius_ = scene().world_radius();
        auto probabilities = restir_di::light_selection_probabilities(emitter_powers_, environment_index_ != InvalidUI32);
        if (environment_index_ == InvalidUI32) {
            stream() << probabilities_.upload(probabilities.data());
            return;
        }
        if (!lit && probabilities.back() < 1.f) {
            const float emitter_mass = 1.f - probabilities.back();
            probabilities.back() = 0.f;
            for (float &p : probabilities) p /= emitter_mass;
        }
        AliasTable alias(pipeline()->bindless_array());
        alias.build(probabilities);
        vector<uint2> entries;
        for (const auto &entry : alias.host_table())
            entries.push_back(make_uint2(bit_cast<uint>(entry.prob), entry.alias));
        stream() << probabilities_.upload(probabilities.data());
        stream() << light_alias_.upload(entries.data());
        environment_lit_ = lit;
    }

    void prepare_lights() {
        const auto &instances = scene().instances();
        vector<uint> bases(instances.size(), InvalidUI32);
        vector<uint4> primitives;
        auto &powers = emitter_powers_;
        const auto *environment = scene().light_manager().env_light();
        const bool eligible = environment && !environment->match(LightType::DeltaDirection);
        const bool lit = eligible && any(environment->average() != make_float3(0.f));
        for (uint i = 0; i < instances.size(); ++i) {
            const auto &shape = instances[i];
            if (!shape->has_emission()) continue;
            const auto *light = shape->emission().get();
            if (light->impl_type() != "area" || !light->color_)
                throw std::runtime_error("ReSTIR DI requires area lights with a color input");
            // Numeric and uniform graph radiance is spatially constant too.
            // The geometry pass refreshes the cached value every frame.
            const bool two_sided = light->two_sided();
            has_two_sided_emitters_ |= two_sided;
            const uint flags = restir_di::emitter_flags(light->color_->is_uniform(), two_sided);
            const auto areas = shape->surface_areas();
            const auto emission_luminance = luminance(light->average()) * (two_sided ? 2.f : 1.f);
            bases[i] = static_cast<uint>(powers.size());
            for (uint prim_id = 0; prim_id < areas.size(); ++prim_id) {
                primitives.push_back(make_uint4(i, prim_id, shape->handle().light_id, flags));
                powers.push_back(areas[prim_id] * emission_luminance);
            }
        }
        area_light_count_ = static_cast<uint>(primitives.size());
        // env_light() is only the selected background. Independent delta suns
        // remain in the full list even when that background is a black sky.
        for (const auto &light : scene().light_manager().lights()) {
            if (!light->match(LightType::DeltaDirection)) continue;
            primitives.push_back(make_uint4(InvalidUI32, 0u, light->index(), 0u));
            powers.push_back(luminance(light->power()));
            ++directional_light_count_;
        }
        // A textured sky can brighten again in the same binding. With all lights
        // off, sample the black environment alone to keep DI valid at zero radiance.
        const bool has_environment = eligible && (lit ||
            (environment->scale_.hv() > 0.f && !environment->color_->is_uniform()) ||
            std::none_of(powers.begin(), powers.end(), [](float power) { return power > 0.f; }));
        light_count_ = static_cast<uint>(powers.size()) + uint(has_environment);
        if (has_environment) {
            environment_index_ = static_cast<uint>(primitives.size());
            primitives.push_back(make_uint4(InvalidUI32));
        }
        // Keep bindings identical for a dark and a lit sky. InvalidUI32 cannot
        // match a dispatched primitive. The area-only CDF never reads the alias.
        sky_slot_ = uploaded<uint>({environment_index_}, "ReSTIR DI sky slot");
        light_alias_ = device().create_buffer<uint2>(has_environment ? light_count_ : 1u, "ReSTIR DI light selection alias");
        probabilities_ = device().create_buffer<float>(light_count_, "ReSTIR DI light probabilities");
        upload_light_selection(lit);
        light_primitives_ = uploaded(primitives, "ReSTIR DI emitter primitive IDs");
        light_geometry_ = device().create_buffer<restir_di::LightTriangleGeometry>(
            light_count_, "ReSTIR DI emitter geometry cache");
        light_bases_ = uploaded(bases, "ReSTIR DI emitter offsets");
    }

    void bind_screen_buffers(const DISettings &settings) {
        const auto bind = [&]<typename T>(restir::ScreenField<T> &view, const char *name, uint block_size, uint slices) {
            const auto storage = frame_buffer_->prepare_screen_storage(
                name, make_uint2(block_size), size_t(block_size) * block_size * slices * sizeof(T));
            view = Field2D<T>::from_buffer(extent_, storage.template view_as<T>());
        };
        if (shared_gi_ && shared_gi_->di_region_size()) {
            const size_t pixels = size_t(extent_.x) * extent_.y;
            const auto storage = shared_gi_->di_storage();
            const size_t positions = shared_gi_->di_position_count();
            // The two position arrays surround the original contiguous DI
            // reservoir slices. Omit any trailing alignment from the view.
            surfaces0_ = Field2D<uint4>::from_buffer(extent_, storage.view(0u, storage.size() - positions + pixels));
            reservoirs_ = Field2D<restir_di::Reservoir>::from_buffer(extent_,
                storage.view(positions, storage.size() - 2u * positions).view_as<restir_di::Reservoir>());
        } else if (!std::getenv("VISION_EVAL_DEBUG_DIR")) {
            // A denoiser switch must not leave standalone buffers in the
            // persistent screen-storage map when shared GI resumes.
            const size_t pixels = size_t(extent_.x) * extent_.y;
            const size_t tiled = restir_di::reservoir_slice_size(extent_);
            surfaces0_ = device().create_field2d<uint4>(extent_, Storage::Buffer,
                "ReSTIR DI surface position and depth", 2u * pixels);
            reservoirs_ = device().create_field2d<restir_di::Reservoir>(extent_, Storage::Buffer,
                "ReSTIR DI packed reservoir", restir_di::reservoir_slice_count * tiled);
        } else {
            // The debug readback expects both named screen buffers.
            bind(surfaces0_, "ReSTIR DI surface position and depth", 1u, 2u);
            bind(reservoirs_, "ReSTIR DI packed reservoir", restir_di::screen_tile_size, restir_di::reservoir_slice_count);
        }
        bind(surface_normals_, "ReSTIR DI surface normals", 1u, 2u);
        if (shared_gi_ && settings.temporal_enabled()) {
            // Final shading replaces these only after every reuse read.
            bind(previous_hits_, "ReSTIR DI stable receiver hits", 1u, 1u);
            bind(previous_views_, "ReSTIR DI stable receiver views and branches", 1u, 1u);
        }
        if (lobe_signals_ && !shared_shading()) {
            bind(denoiser_diffuse_, "ReSTIR DI denoiser diffuse", 1u, 1u);
            bind(denoiser_specular_, "ReSTIR DI denoiser specular", 1u, 1u);
            bind(denoiser_bypass_, "ReSTIR DI denoiser bypass", 1u, 1u);
        }
    }

    void prepare_sampling_buffers() {
        ris_ = device().create_buffer<uint2>(restir_di::tile_count * restir_di::tile_size, "ReSTIR DI RIS tiles");
        if (!shared_gi_) {
            const auto words = environment_index_ == InvalidUI32 ? 1u :
                restir_di::tile_count * restir_di::tile_size * restir_di::ris_point_words;
            ris_points_ = device().create_buffer<float4>(words, "ReSTIR DI RIS light points");
        }
        vector<float2> offsets;
        offsets.reserve(restir_di::neighbor_count);
        constexpr float step = 1.f / 1.3247179572447f;
        float u = 0.5f, v = 0.5f;
        while (offsets.size() < restir_di::neighbor_count) {
            u += step;
            v += step * step;
            if (u >= 1.f) u -= 1.f;
            if (v >= 1.f) v -= 1.f;
            const float x = u - 0.5f, y = v - 0.5f;
            if (x * x + y * y > 0.25f) continue;
            offsets.push_back(make_float2(float(int(x * 250.f)), float(int(y * 250.f))) / 127.f);
        }
        neighbors_ = uploaded(offsets, "ReSTIR DI neighbor offsets");
    }

    static Uint encode_normal(const Float3 &normal) {
        const Float3 n = normal / max(abs(normal.x) + abs(normal.y) + abs(normal.z), 1e-20f);
        const Float2 sign = make_float2(select(n.x < 0.f, -1.f, 1.f), select(n.y < 0.f, -1.f, 1.f));
        const Float2 oct = select(n.z < 0.f, (1.f - abs(n.yx())) * sign, n.xy());
        const Int2 snorm = cast<int2>(round(clamp(oct, -1.f, 1.f) * 32767.f));
        const Uint2 bits = as<uint2>(snorm);
        return (bits.x & 65535u) | (bits.y << 16u);
    }

    void compile(const DISettings &settings, const DIRadiance &radiance, uint bias_mode) {
        const uint pixels = extent_.x * extent_.y;
        auto &camera = scene().sensor();
        auto &geo = geometry();
        auto &sampler = renderer().sampler();
        auto &spec = spectrum();
        auto &fb = *frame_buffer_;
        auto &materials = scene().materials();
        auto &lights = renderer().light_sampler();
        const uint light_samples = settings.M_light(), bsdf_samples = settings.M_bsdf();
        Kernel prepare_light_geometry = [&] {
            const Uint index = dispatch_id();
            $if(index == sky_slot_.read(0u, false)) {
                light_geometry_.write(index, restir_di::LightTriangleGeometryVar{}, false);
                $return();
            };
            const Uint4 primitive = light_primitives_.read(index, false);
            $if(primitive.x == InvalidUI32) {
                restir_di::LightTriangleGeometryVar directional;
                const auto swl = spec->sample_wavelength(sampler);
                const auto [type_id, inst_id] = lights->extract_light_id(primitive.z);
                lights->dispatch_light(type_id, inst_id, [&](const Light *light) {
                    if (!light->match(LightType::DeltaDirection)) return;
                    LightSampleContext ref;
                    ref.pos = make_float3(0.f);
                    const auto sample = light->sample_wi(ref, make_float2(0.f), swl);
                    directional.p0_nx = make_float4(normalize(sample.p_light - ref.pos), 0.f);
                    directional.emission_pdf = make_float4(sample.eval.L.vec3(), -1.f);
                });
                light_geometry_.write(index, directional, false);
                $return();
            };
            const auto p0 = geo.compute_light_eval_context(primitive.x, primitive.y, make_float2(1.f, 0.f));
            const auto p1 = geo.compute_light_eval_context(primitive.x, primitive.y, make_float2(0.f, 1.f));
            const auto p2 = geo.compute_light_eval_context(primitive.x, primitive.y, make_float2(0.f));
            restir_di::LightTriangleGeometryVar triangle;
            triangle.p0_nx = make_float4(p0.pos, p0.ng.x);
            triangle.p1_ny = make_float4(p1.pos, p0.ng.y);
            triangle.p2_nz = make_float4(p2.pos, p0.ng.z);
            // The authored normal is interpolated by the framework. When the
            // corner hemispheres disagree, let it resolve the sampled point.
            const Bool uniform = (primitive.w & restir_di::uniform_emission) != 0u;
            const Bool cacheable = uniform && p0.PDF_pos > 0.f && restir_di::finite(p0.PDF_pos) &&
                                   all(p0.ng == p1.ng) && all(p0.ng == p2.ng);
            // Uniform emitters retain the cached fast path. Textured emitters
            // resolve the sampled barycentric point/UV in load_light_point.
            const auto swl = spec->sample_wavelength(sampler);
            Float3 emission = make_float3(0.f);
            lights->dispatch_light(primitive.z, [&](const Light *light) {
                if (!light->match(LightType::Area)) return;
                $if(uniform) {
                    emission = light->color_.eval_illumination_spectrum(p0.uv, swl).sample.vec3() * light->scale();
                };
            });
            triangle.emission_pdf = make_float4(emission, select(cacheable, p0.PDF_pos, 0.f));
            light_geometry_.write(index, triangle, false);
        };
        prepare_light_geometry.function()->set_block_dim(32u);
        prepare_light_geometry_ = device().compile(prepare_light_geometry, "ReSTIR DI light geometry preparation");

        const auto context = [&](const Uint &frame, const Bool &has_history) {
            const Uint sky = sky_slot_.read(0u, false);
            const Bool has_environment = sky != InvalidUI32;
            return restir_di::Context{extent_, frame, has_history, has_environment, sky, surfaces0_, surface_normals_,
                                     shared_gi_, previous_hits_, previous_views_,
                                     reservoirs_, neighbors_, light_primitives_, light_geometry_,
                                     probabilities_, light_bases_, ris_, light_alias_, ris_points_,
                                     has_two_sided_emitters_, !has_environment && directional_light_count_ == 0u};
        };
        Kernel presample = [&](Uint frame, Uint light_count) {
            sampler->load_data();
            restir_di::presample_light(context(frame, Bool{false}), dispatch_idx().xy(), sampler, light_count);
        };
        presample.function()->set_block_dim(256u, 1u);
        presample_ = device().compile(presample, "ReSTIR DI light presampling");

        Kernel candidates = [&](Uint frame, Uint slice) {
            Function::current()->require_ray_query_compute_workgroups();
            const auto ctx = context(frame, Bool{false});
            const Uint2 pixel = dispatch_idx().xy();
            const Uint index = dispatch_id();
            const Uint offset = (frame & 1u) * pixels + index;
            const auto receiver = restir_di::load_receiver(ctx, index);
            if (!shared_gi_) camera->load_data();
            sampler->load_data();
            sampler->set_seed(pixel, frame, Dimension::ReSTIR_RIS);
            const auto swl = spec->sample_wavelength(sampler);
            Float4 position_depth = make_float4(0.f, 0.f, 0.f, -1.f);
            Uint2 normals = make_uint2(0u);
            restir_di::ReservoirVar reservoir;
            HitBSDFVar gi_proposal;
            $if(receiver.hit->is_hit()) {
                auto it = receiver.interaction();
                materials.dispatch(it.material_id(), [&](const Material *material) {
                    const auto inputs = shared_shading() ? restir_gi::shared_material_inputs(material) :
                                                           restir_gi::SharedMaterialInputs{};
                    auto &env = ocarina::Env::instance();
                    if (inputs.base || inputs.specular) {
                        auto storage = shared_gi_->native_reblur_storage();
                        if (inputs.base) env.set(gi_principled::DirectBaseKey, storage.read_diffuse(index, Uint{0u}));
                        if (inputs.specular) env.set(gi_principled::DirectSpecularKey, storage.read_specular(index, Uint{0u}));
                    }
                    const auto bsdf = material->create_evaluator(it, swl);
                    if (inputs.base || inputs.specular) env.clear_global_vars();
                    position_depth = make_float4(it.pos, shared_gi_ ? receiver.depth : length(it.pos - camera->device_position()));
                    normals = make_uint2(encode_normal(bsdf.shading_frame().normal()), encode_normal(it.ng));
                    // RIS and later passes must use the same SNORM16 normals,
                    // including the geometric normal used to offset the ray.
                    const restir_di::Surface surface{position_depth.xyz(), restir_di::unpack_normal(normals.x),
                                                     restir_di::unpack_normal(normals.y), position_depth.w, receiver.plane_hash};
                    $if(restir_di::valid_surface(surface)) {
                        reservoir = restir_di::sample_initial(ctx, pixel, surface, bsdf, it.wo, sampler,
                                                              publish_gi_proposal_ ? addressof(gi_proposal) : nullptr,
                                                              light_samples, bsdf_samples);
                    };
                });
            };
            const uint position_stride = static_cast<uint>(surfaces0_.size()) - pixels;
            surfaces0_.write((frame & 1u) * position_stride + index, as<uint4>(position_depth));
            surface_normals_.write(offset, normals);
            restir_di::store_reservoir(ctx, pixel, slice, reservoir);
            if (publish_gi_proposal_) fb.hit_bsdfs().write(index, gi_proposal);
        };
        // Neighboring pixels draw from the same light tile. Keep a warp
        // local to that tile without changing pixel seeds or reservoir slots.
        candidates.function()->set_block_dim(8u, 4u);
        ocarina::gpu::MaterialCompileBatch::submit(device(), candidates_, std::move(candidates), "ReSTIR DI initial candidates", {.reuse_static_program = true});

        const bool use_temporal = settings.temporal_enabled();
        const bool use_spatial = settings.spatial_enabled();
        OC_INFO_FORMAT("ReSTIR DI reuse settings: temporal={}, spatial={}, history_limit={}, spatial_radius={}",
                       use_temporal, use_spatial, settings.history_limit(), settings.spatial_radius());
        schedule_ = {use_temporal, use_spatial, shared_gi_ && shared_gi_->open()};
        const auto compile_reuse = [&](bool spatial_pass, const char *name) {
            const bool temporal = use_temporal && !spatial_pass;
            const bool spatial = spatial_pass || (use_spatial && !schedule_.separate_spatial());
            Kernel reuse = [&](Uint frame, Uint3 slices, Uint history) {
                Function::current()->require_ray_query_compute_workgroups();
                sampler->load_data();
                auto ctx = context(frame, (history & has_history_bit) != 0u);
                ctx.spatial_pass = spatial_pass;
                const Uint2 pixel = dispatch_idx().xy();
                const auto surface = restir_di::load_surface(ctx, make_int2(pixel), false);
                restir_di::ReservoirVar reservoir;
                $if(restir_di::valid_surface(surface)) {
                    reservoir = restir_di::load_reservoir(ctx, pixel, slices.x);
                    const auto swl = spec->sample_wavelength(sampler);
                    if (spatial_pass) {
                        constexpr uint spatial_dimension = 1026u;
                        sampler->set_seed(pixel, frame, spatial_dimension);
                    }
                    const auto merge = [&] {
                        restir_di::ResolvedLight canonical;
                        $if(restir_di::valid_reservoir(reservoir)) {
                            canonical = restir_di::resolve_light(ctx, reservoir.light_index, reservoir->uv());
                            if (!spatial_pass) {
                                const auto sample = restir_di::evaluate_light_point(ctx, reservoir.light_index,
                                                                                    canonical.emission, canonical.point, surface);
                                $if(!restir_di::visible(surface, sample)) {
                                    // A blocked draw still counts towards the estimate.
                                    restir_di::ReservoirVar rejected;
                                    rejected.count = reservoir.count;
                                    reservoir = rejected;
                                };
                            }
                        };
                        reservoir = restir_di::reuse_direct(ctx, pixel, surface, reservoir, canonical, slices.y, swl, bias_mode,
                                                            sampler, temporal, spatial, settings.spatial_radius(), settings.history_limit(),
                                                            (history & same_geometry_bit) != 0u, (history & jitter_bit) != 0u);
                    };
                    if (spatial_pass && settings.spatial_samples() > 1u) {
                        // Only the local winner changes. Neighbors always come from the completed input slice.
                        $for(Uint i = 0u; i < settings.spatial_samples(); ++i) { merge(); };
                    } else {
                        merge();
                    }
                };
                restir_di::store_reservoir(ctx, pixel, slices.z, reservoir);
            };
            reuse.function()->set_block_dim(32u, 1u);
            auto &out = spatial_pass ? spatial_ : reuse_;
            ocarina::gpu::MaterialCompileBatch::submit(device(), out, std::move(reuse), name,
                                                       {.reuse_static_program = true});
        };
        compile_reuse(false, use_spatial && !schedule_.separate_spatial()
            ? "ReSTIR DI visibility and spatiotemporal reuse" : "ReSTIR DI visibility and temporal reuse");
        if (schedule_.separate_spatial()) compile_reuse(true, "ReSTIR DI spatial reuse");

        auto shade_pixel = [&](const Uint &frame, const Uint2 &pixel, const Uint &i) {
            const auto ctx = context(frame, Bool{false});
            const Uint slice = schedule_.final_slice(frame);
            const auto receiver = restir_di::load_receiver(ctx, i);
            // Only the camera's own emission and sky bypass the denoiser.
            // Emission behind delta events is already recorded by GI Build.
            const auto hit = shared_gi_ ? fb.cur_visibility_buffer_var(frame).read(i) : receiver.hit;
            Float3 value = make_float3(0.f);
            Float3 diffuse = make_float3(0.f), specular = make_float3(0.f), bypass = make_float3(0.f);
            Float hit_distance = 0.f;
            const auto swl = spec->sample_wavelength(sampler);
            $if(hit->is_hit()) {
                $if(geo.is_emissive(hit.inst_id)) {
                    auto primary = fb.rays().read(i)->to_ray_state().ray;
                    auto it = geo.compute_surface_interaction(hit, primary);
                    lights->dispatch_light(it.light_id(), [&](const Light *light) {
                        if (!light->match(LightType::Area)) return;
                        LightSampleContext ref;
                        ref.pos = primary.org_min.xyz();
                        value = light->evaluate_wi(ref, it, swl, LightEvalMode::L).L.vec3();
                        if (lobe_signals_) bypass = value;
                    });
                };
            } $else {
                if (lights->env_light()) {
                    $if(ctx.has_environment) {
                        const auto primary = fb.rays().read(i)->to_ray_state().ray;
                        LightSampleContext ref;
                        ref.pos = primary.org_min.xyz();
                        ref.ng = primary.dir_max.xyz();
                        value = lights->evaluate_miss_wi(ref, primary.dir_max.xyz(), swl, LightEvalMode::L).L.vec3();
                        if (lobe_signals_) bypass = value;
                    };
                }
            };
            $if(receiver.hit->is_hit()) {
                if (shared_gi_ && use_temporal) {
                    previous_hits_.write(i, receiver.hit_words(), false);
                    previous_views_.write(i, receiver.view_words(), false);
                }
                {
                    auto surface = restir_di::load_surface(ctx, make_int2(pixel), false);
                    surface.plane_hash = receiver.plane_hash;
                    const auto reservoir = restir_di::load_reservoir(ctx, pixel, slice);
                    $if(restir_di::valid_surface(surface) && restir_di::valid_reservoir(reservoir)) {
                        const auto sample = restir_di::sample_light(ctx, reservoir.light_index, surface, reservoir->uv());
                        const Float3 weighted_radiance = sample.radiance * reservoir.weight;
                        $if(sample.distance > 0.f && any(weighted_radiance > make_float3(0.f))) {
                            // Pairwise has already checked every contributing light at this receiver.
                            Bool visible = true;
                            if (bias_mode != 2u) visible = restir_di::visible(surface, sample);
                            $if(visible) {
                                auto it = receiver.interaction();
                                // ReSTIR targets live at the receiver. Transport its
                                // final estimate to the camera once, before splitting.
                                Float3 radiance_at_camera = weighted_radiance;
                                if (shared_gi_) {
                                    radiance_at_camera *= restir_gi::standard_unr11(shared_gi_->prefix_aux(i).di_throughput);
                                }
                                materials.dispatch(it.material_id(), [&](const Material *material) {
                                    auto bsdf = material->create_evaluator(it, swl);
                                    $if(restir_di::reflection_supported(bsdf, it.wo, sample.direction)) {
                                        const Float3 contribution = bsdf.evaluate(it.wo, sample.direction, MaterialEvalMode::F).f.vec3() * radiance_at_camera;
                                        value += contribution;
                                        if (lobe_signals_) {
                                            const auto split = restir_di::split_denoiser_contribution(
                                                contribution, bsdf.specular_fraction_rgb(it.wo, sample.direction));
                                            diffuse = split.diffuse;
                                            specular = split.specular;
                                            hit_distance = max(sample.distance, 1e-5f);
                                        } else {
                                            $if(restir_di::diffuse_proposal(ctx, surface, bsdf)) {
                                                specular = contribution * bsdf.specular_fraction_rgb(it.wo, sample.direction);
                                            };
                                        }
                                    };
                                });
                            };
                        };
                    };
                };
            };
            Float reflection_distance = hit_distance;
            // A narrow glossy peak and a diffuse base compete for the one reservoir
            // sample. Estimate just that peak with its own visible-normal draw.
            $if(ctx.split_glossy) {
                // The native prefix already carries the primary roughness. Reject
                // broad lobes before reconstructing their material a second time.
                const Bool possible = shared_shading() ? receiver.primary_roughness <= restir_di::split_roughness : Bool{true};
                $if(possible && receiver.hit->is_hit() && restir_di::primary_receiver(ctx, receiver.plane_hash)) {
                    auto it = receiver.interaction();
                    Float3 wi = make_float3(0.f), weight = make_float3(0.f);
                    Bool separate = false;
                    sampler->temporary([&](Sampler *rng) {
                        constexpr uint reflection_dimension = 1025u;
                        rng->set_seed(pixel, frame, reflection_dimension);
                        materials.dispatch(it.material_id(), [&](const Material *material) {
                            auto bsdf = material->create_evaluator(it, swl);
                            restir_di::with_narrow_glossy(bsdf, [&](const WeightedLobe &glossy) {
                                const auto &sf = MaterialRegistry::instance().individual_ns()
                                    ? glossy->shading_frame() : bsdf.shading_frame();
                                auto wo = sf.to_local(it.wo);
                                auto draw = glossy->sample_local(wo, BxDFFlag::All, sampler, TransportMode::Radiance);
                                wi = sf.to_world(draw.wi);
                                separate = true;
                                $if(draw.valid() && same_hemisphere(it.wo, wi, it.ng)) {
                                    weight = draw.eval.f.vec3() * (glossy.weight() * abs_cos_theta(draw.wi) / draw.eval.pdf());
                                };
                            });
                        });
                    });
                    // Replace the original specular term even on a miss. This
                    // estimate must also run when the RIS reservoir is empty.
                    $if(separate) {
                        value -= specular;
                        specular = make_float3(0.f);
                        reflection_distance = 0.f;
                        $if(any(weight > make_float3(0.f))) {
                            auto surface = restir_di::load_surface(ctx, make_int2(pixel), false);
                            auto origin = Interaction::custom_offset_ray_origin(surface.position, surface.geometric_normal, wi);
                            auto light = restir_di::trace_light(ctx, origin, wi, restir_di::ray_epsilon, restir_di::environment_ray_distance);
                            $if(light.x != InvalidUI32) {
                                auto sample = restir_di::sample_light(ctx, light.x, surface, make_float2(as<float>(light.z), as<float>(light.w)));
                                // sample_light returns L / p_light. This ray used the BSDF pdf.
                                specular = weight * (sample.radiance * sample.pdf);
                                reflection_distance = sample.distance;
                                value += specular;
                            };
                        };
                    };
                };
            };
            radiance.write_radiance(i, make_float4(value, 1.f));
            return ReSTIRGI::DirectSignals{make_float4(diffuse, hit_distance), make_float4(specular, reflection_distance),
                                          make_float4(bypass, 0.f)};
        };
        if (shared_shading()) {
            // GI supplies its original PT sample, not a quantized DI reservoir point.
            auto area_point = [&](const Uint &instance, const Uint &primitive, const Float2 &bary) {
                const Uint index = light_bases_.read(instance, false) + primitive;
                const auto triangle = light_geometry_.read(index, false);
                LightEvalContext point;
                $if(triangle.emission_pdf.w > 0.f) {
                    point = restir_di::cached_area_point(triangle, bary);
                } $else {
                    point = geometry().compute_light_eval_context(instance, primitive, bary);
                };
                return point;
            };
            shared_gi_->compile_initial_samples(area_point);
            shared_gi_->compile_spatial(shade_pixel);
            return;
        }
        Kernel shade = [&](Uint frame) {
            const Uint i = dispatch_id();
            const auto signals = shade_pixel(frame, dispatch_idx().xy(), i);
            if (lobe_signals_) {
                denoiser_diffuse_.write(i, signals.diffuse);
                denoiser_specular_.write(i, signals.specular);
                denoiser_bypass_.write(i, signals.bypass);
            }
        };
        shade.function()->set_block_dim(16u, 16u);
        shade_ = device().compile(shade, "ReSTIR DI final shading");
    }

public:
    ReSTIRDI(const DISettings &settings, const DIRadiance &radiance, std::string_view mode,
             ReSTIRGI *shared_gi, bool publish_gi_proposal, bool lobe_signals)
        : extent_{pipeline()->resolution()}, frame_buffer_{&frame_buffer()}, mode_{mode}, shared_gi_{shared_gi},
          publish_gi_proposal_{publish_gi_proposal}, lobe_signals_{lobe_signals} {
        uint bias_mode = 0u;
        if (mode == "basic") bias_mode = 1u;
        else if (mode == "pairwise") bias_mode = 2u;
        else if (mode == "raytraced") bias_mode = 3u;
        else throw std::runtime_error("VISION_RESTIR_DI_MODE must be basic, pairwise, or raytraced");
        prepare_lights();
        bind_screen_buffers(settings);
        prepare_sampling_buffers();
        ocarina::gpu::MaterialCompileBatch batch;
        compile(settings, radiance, bias_mode);
        batch.run();
        OC_INFO_FORMAT("ReSTIR DI receiver: {}", shared_gi_ ? "shared dominant stable plane" : "physical primary");
        if (lobe_signals_)
            OC_INFO("ReSTIR DI denoiser outputs active: original BSDF lobe split, camera emission/sky bypass");
        OC_INFO_FORMAT("ReSTIR DI native route active: mode={}, {} triangles, {}x{}, environment={}, DI_proposals={}+{}, env_pdf=hdr_importance, env_uv=world_equal_area16, actual_scene_radiance, directionals={}, delta_pdf=discrete, selection={}", mode,
                       area_light_count_, extent_.x, extent_.y, environment_index_ != InvalidUI32,
                       settings.M_light(), settings.M_bsdf(),
                       directional_light_count_,
                       environment_index_ != InvalidUI32 ? "framework alias, area/env mass .5/.5 (env-only1)" : "original area CDF");
    }

    [[nodiscard]] BufferView<float4> denoiser_diffuse() const { return denoiser_diffuse_.view(); }
    [[nodiscard]] BufferView<float4> denoiser_specular() const { return denoiser_specular_.view(); }
    [[nodiscard]] BufferView<float4> denoiser_bypass() const { return denoiser_bypass_.view(); }

    [[nodiscard]] bool matches(uint2 extent, std::string_view mode, const ReSTIRGI *shared_gi, bool publish_gi_proposal, bool lobe_signals) const noexcept {
        // A replacement FrameBuffer owns different storage even when the extent is unchanged.
        return frame_buffer_ == &frame_buffer() && extent.x == extent_.x && extent.y == extent_.y &&
               mode == mode_ && shared_gi == shared_gi_ &&
               publish_gi_proposal == publish_gi_proposal_ && lobe_signals == lobe_signals_;
    }

    [[nodiscard]] CommandBatch dispatch_initial(uint frame) {
        // Reprojection keeps frame nonzero across motion. A radius change
        // alters the relative power of directional and finite emitters.
        const bool mixed = directional_light_count_ && area_light_count_;
        if (frame == 0u || (mixed && scene().world_radius() != light_world_radius_)) {
            const auto &manager = scene().light_manager();
            const bool lit = environment_index_ != InvalidUI32 && any(manager.env_light()->average() != make_float3(0.f));
            bool changed = lit != environment_lit_;
            if (mixed || directional_light_count_ > 1u) {
                uint index = area_light_count_;
                for (const auto &light : manager.lights()) {
                    if (!light->match(LightType::DeltaDirection)) continue;
                    const float power = luminance(light->power());
                    auto &previous = emitter_powers_[index++];
                    if (power > 0.f && std::isfinite(power) && power != previous) {
                        previous = power;
                        changed = true;
                    }
                }
            }
            if (changed) upload_light_selection(lit);
        }
        CommandBatch batch;
        batch << prepare_light_geometry_().dispatch(light_count_);
        batch << presample_(frame, light_count_).dispatch(make_uint2(restir_di::tile_size, restir_di::tile_count));
        batch << candidates_(frame, schedule_.initial_slice(frame)).dispatch(extent_);
        return batch;
    }

    [[nodiscard]] CommandBatch dispatch(uint frame, bool jittered) {
        const uint current = schedule_.initial_slice(frame);
        const uint3 slices = make_uint3(current, current ^ 1u, current);
        const bool same_lattice = sample_history_.begin_frame(frame, uint(jittered));
        const bool has_history = same_lattice && previous_frame_ != InvalidUI32 && previous_frame_ + 1u == frame;
        uint history = has_history ? has_history_bit : 0u;
        if (jittered) history |= jitter_bit;
        if (mode_ == "pairwise") {
            const auto resource = geometry().gpu_resource();
            const uint64_t revision = resource->visibility_revision();
            if (has_history && previous_geometry_.lock() == resource && previous_geometry_revision_ == revision) {
                history |= same_geometry_bit;
            }
            previous_geometry_ = resource;
            previous_geometry_revision_ = revision;
        }
        previous_frame_ = frame;
        CommandBatch batch;
        batch << reuse_(frame, slices, history).dispatch(extent_);
        if (schedule_.separate_spatial()) {
            const uint3 spatial_slices = make_uint3(current, current, schedule_.final_slice(frame));
            batch << spatial_(frame, spatial_slices, same_geometry_bit).dispatch(extent_);
        }
        if (!shared_shading()) batch << shade_(frame).dispatch(extent_);
        return batch;
    }
};

} // namespace vision
