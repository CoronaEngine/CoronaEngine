#pragma once

#include "brdf.h"
#include "base/sensor/primary_jitter.h"
#include "reservoir.h"

namespace vision::restir_di {

// Bitterli et al. 2020, doi:10.1145/3386569.3392481.
// Lin et al. 2022 GRIS supplemental, section S.1.2 (generalized pairwise MIS).
struct HistoryInput {
    Surface surface;
    ReservoirVar reservoir;
    Uint pixel_index{0u};
};

struct ReceiverTargets {
    Float temporal{0.f};
    Float spatial{0.f};
    Float current_at_temporal{-1.f}; // Zero is a valid target.
};

[[nodiscard]] inline Bool reuse_similar(const Surface &receiver, const Surface &history) {
    return valid_surface(history) && receiver.plane_hash == history.plane_hash &&
           dot(receiver.normal, history.normal) >= 0.8191520442889918f &&
           abs(receiver.depth - history.depth) <= 0.1f * max(receiver.depth, 1e-6f);
}

[[nodiscard]] inline Bool same_shadow_receiver(const Surface &receiver, const Surface &history) {
    return all(as<uint3>(receiver.position) == as<uint3>(history.position)) &&
           all(as<uint3>(receiver.geometric_normal) == as<uint3>(history.geometric_normal));
}

[[nodiscard]] inline Bool same_material_receiver(const Surface &receiver, const Surface &history,
                                                 const Uint4 &hit, const Uint4 &view,
                                                 const Uint4 &previous_hit, const Uint4 &previous_view) {
    return same_shadow_receiver(receiver, history) && all(hit == previous_hit) && all(view == previous_view);
}

// Narrow glossy lobes move across the light faster than the underlying
// surface. Limit the confidence of both previous-frame proposals together.
[[nodiscard]] inline Float glossy_history_limit(Float limit, Float roughness, Bool low_diffuse) {
    Float blend = saturate((roughness - .04f) / .08f);
    // On glossy conductors a single retained light can dominate the whole
    // signal. Restore full confidence gradually as the lobe broadens.
    Float wide = saturate((roughness - .32f) / .18f);
    Float cap = select(low_diffuse, min(limit, 2.f + (limit - 2.f) * wide), limit);
    return min(cap, 1.f + (cap - 1.f) * blend);
}

[[nodiscard]] inline TriangleSample sample_history(const Context &ctx, const HistoryInput &history,
                                                   const Surface &receiver) {
    TriangleSample sample;
    $if(valid_reservoir(history.reservoir)) {
        sample = sample_light(ctx, history.reservoir.light_index, receiver, history.reservoir->uv());
    };
    return sample;
}

[[nodiscard]] inline Float target_at(const TriangleSample &sample, const MaterialEvaluator &bsdf, const Float3 &wo, const Bool &base_only) {
    Float target = 0.f;
    $if(sample.pdf > 0.f) {
        target = reflection_target_weight(bsdf, wo, sample, base_only);
    };
    return target;
}

[[nodiscard]] inline Float history_target(const Context &ctx, const ResolvedLight &light,
                                          const Uint &light_index, const HistoryInput &history,
                                          const SampledWavelengths &swl, const Bool &trace) {
    return outline("ReSTIR DI history target", [&] {
        const TriangleSample sample = evaluate_light_point(ctx, light_index, light.emission, light.point, history.surface);
        Float target = 0.f;
        Bool supported = sample.pdf > 0.f;
        $if(supported && trace) { supported = visible(history.surface, sample); };
        $if(supported) {
            const auto evaluate = [&](const Interaction &it) {
                Toolkit::scene().materials().dispatch(it.material_id(), [&](const Material *material) {
                    const auto bsdf = material->create_evaluator(it, swl);
                    target = reflection_target_weight(bsdf, it.wo, sample, diffuse_proposal(ctx, history.surface, bsdf));
                });
            };
            if (ctx.spatial_pass) {
                evaluate(load_receiver(ctx, history.pixel_index).interaction());
            } else if (ctx.shared_gi) {
                Receiver previous;
                previous.set_hit(ctx.previous_hits.read(history.pixel_index, false));
                previous.wo = as<float3>(Uint3{ctx.previous_views.read(history.pixel_index, false).xyz()});
                evaluate(previous.interaction());
            } else {
                const auto hit = Toolkit::frame_buffer().prev_visibility_buffer_var(ctx.frame).read(history.pixel_index);
                $if(hit->is_hit()) {
                    auto &camera = Toolkit::scene().sensor();
                    camera->load_data();
                    evaluate(Toolkit::geometry().compute_surface_interaction(hit, camera->prev_device_position()));
                };
            }
        };
        return target;
    });
}

[[nodiscard]] inline Bool stream_history(ReservoirVar &output, const ReservoirVar &candidate,
                                         const Float &target, const Float &u) {
    Bool selected = false;
    $if(!(candidate.count <= 0.f)) {
        const Float weight = select(target > 0.f, target * candidate.weight * candidate.count, 0.f);
        selected = stream_reservoir(output, candidate.light_index, candidate.packed_uv, target, weight, candidate.count, u);
    };
    return selected;
}

[[nodiscard]] inline ReservoirVar reuse_talbot(const Context &ctx, const ReservoirVar &current,
                                            const HistoryInput &temporal, const HistoryInput &spatial,
                                            const ReceiverTargets &targets, const SampledWavelengths &swl,
                                            bool trace, TSampler &sampler) {
    ReservoirVar output;
    const Float current_weight = select(valid_reservoir(current), current.target * current.weight * current.count, 0.f);
    stream_reservoir(output, current.light_index, current.packed_uv, current.target, current_weight, current.count, 0.f);

    Uint selected_source = 0u;
    const Float temporal_random = sampler->next_1d();
    $if(stream_history(output, temporal.reservoir, targets.temporal, temporal_random)) {
        selected_source = 1u;
    };
    const Float spatial_random = sampler->next_1d();
    $if(stream_history(output, spatial.reservoir, targets.spatial, spatial_random)) {
        selected_source = 2u;
    };

    $if(valid_reservoir(output)) {
        // Re-evaluate the winner on each admitted history receiver to normalize against its support.
        const auto light = resolve_light(ctx, output.light_index, output->uv());
        Float numerator = output.target;
        Float denominator = current.count * output.target;
        $if(temporal.reservoir.count > 0.f) {
            const Float target = history_target(ctx, light, output.light_index, temporal, swl, Bool{trace});
            numerator = select(selected_source == 1u, target, numerator);
            denominator += temporal.reservoir.count * target;
        };
        $if(spatial.reservoir.count > 0.f) {
            const Float target = history_target(ctx, light, output.light_index, spatial, swl, Bool{trace});
            numerator = select(selected_source == 2u, target, numerator);
            denominator += spatial.reservoir.count * target;
        };
        finalize_reservoir(output, numerator, denominator);
    };
    return output;
}

[[nodiscard]] inline Float pair_balance(const Float &own, const Float &other) {
    const Float total = own + other;
    return select(total > 0.f, own / total, 0.f);
}

inline void stream_pair(const Context &ctx, ReservoirVar &output, Float &canonical_mis, const ReservoirVar &canonical,
                        const Surface &receiver, const ResolvedLight &light, const HistoryInput &history,
                        const Float &target_neighbor_at_current,
                        const Float &pair_count, const Float &u, const SampledWavelengths &swl,
                        const Float &cached_target = -1.f) {
    const ReservoirVar &neighbor = history.reservoir;
    $if(!(neighbor.count <= 0.f)) {
        Float target_current_at_neighbor = 0.f;
        $if(cached_target >= 0.f) {
            target_current_at_neighbor = cached_target;
        } $else $if(valid_reservoir(canonical)) {
            // The visibility pass already resolved this exact UV16 sample.
            target_current_at_neighbor = history_target(
                ctx, light, canonical.light_index, history, swl, !same_shadow_receiver(receiver, history.surface));
        };
        const Float neighbor_confidence = pair_count * neighbor.count;
        const Float neighbor_mis = pair_balance(neighbor_confidence * neighbor.target,
                                                canonical.count * target_neighbor_at_current) / pair_count;
        canonical_mis += pair_balance(canonical.count * canonical.target,
                                      neighbor_confidence * target_current_at_neighbor) / pair_count;

        const Float weight = select(target_neighbor_at_current > 0.f,
                                    target_neighbor_at_current * neighbor.weight * neighbor_mis, 0.f);
        stream_reservoir(output, neighbor.light_index, neighbor.packed_uv, target_neighbor_at_current, weight, neighbor.count, u);
    };
}

[[nodiscard]] inline ReservoirVar reuse_pairwise(const Context &ctx, const ReservoirVar &current,
                                              const ResolvedLight &light,
                                              const Surface &receiver, const HistoryInput &temporal, const HistoryInput &spatial,
                                              const ReceiverTargets &targets, const SampledWavelengths &swl,
                                              TSampler &sampler) {
    const Float pair_count = cast<float>(temporal.reservoir.count > 0.f) + cast<float>(spatial.reservoir.count > 0.f);
    ReservoirVar output;
    $if(pair_count == 0.f) {
        output = current;
    } $else {
        Float canonical_mis = 0.f;
        const Float temporal_random = sampler->next_1d();
        stream_pair(ctx, output, canonical_mis, current, receiver, light, temporal, targets.temporal, pair_count,
                    temporal_random, swl, targets.current_at_temporal);
        const Float spatial_random = sampler->next_1d();
        stream_pair(ctx, output, canonical_mis, current, receiver, light, spatial, targets.spatial, pair_count, spatial_random, swl);
        const Float current_random = sampler->next_1d();
        const Float weight = select(valid_reservoir(current), current.target * current.weight * canonical_mis, 0.f);
        stream_reservoir(output, current.light_index, current.packed_uv, current.target, weight, current.count, current_random);
        // The balance shares already partition unity across the pairs.
        finalize_reservoir(output, 1.f, 1.f);
    };
    return output;
}

[[nodiscard]] inline ReservoirVar reuse_direct(const Context &ctx, const Uint2 &pixel, const Surface &receiver,
                                            const ReservoirVar &current, const ResolvedLight &canonical, const Uint &history_slice,
                                            const SampledWavelengths &swl, uint bias_mode, TSampler &sampler,
                                            bool use_temporal, bool use_spatial, float spatial_radius, uint history_multiplier,
                                            const Bool &same_geometry, const Bool &jittered) {
    ReservoirVar output = current;
    const bool current_neighbors = ctx.spatial_pass;
    if (!current_neighbors && (!use_temporal || history_multiplier == 0u)) return output;
    $if(current_neighbors ? Bool{true} : ctx.has_history) {
        if (!current_neighbors) sampler->set_seed(pixel, ctx.frame, Dimension::ReSTIRDI_reuse);
        const Uint index = pixel_index(pixel, ctx.extent);
        const auto endpoint = load_receiver(ctx, index);
        Surface expected = receiver;
        expected.plane_hash = endpoint.plane_hash;
        HistoryInput temporal, spatial;
        Int2 reprojected = make_int2(pixel), temporal_pixel = make_int2(-1);
        if (use_temporal) {
            const Float3 motion_vector = motion(ctx, index);
            expected.depth += motion_vector.z;
            const Float2 dither = sampler->next_2d() - 0.5f;
            const Float2 projected = cast<float2>(pixel) + motion_vector.xy() +
                                     reservoir_jitter_delta(ctx.frame, jittered) + dither;
            reprojected = cast<int2>(ocarina::round(projected));
            $for(Uint attempt = 0u; attempt < 9u; ++attempt) {
                Int2 offset = make_int2(0);
                $if(attempt != 0u) {
                    offset = cast<int2>(4.f * (sampler->next_2d() - 0.5f));
                };
                const Int2 previous_pixel = reprojected + offset;
                const Surface previous = load_surface(ctx, previous_pixel, true);
                $if(reuse_similar(expected, previous)) {
                    temporal_pixel = previous_pixel;
                    temporal.surface = previous;
                    temporal.pixel_index = pixel_index(make_uint2(previous_pixel), ctx.extent);
                    temporal.reservoir = load_reservoir(ctx, make_uint2(previous_pixel), history_slice);
                    $break;
                };
            };
        }
        if (use_spatial) {
            const Uint neighbor_index = cast<uint>(sampler->next_1d() * float(neighbor_count));
            const Int2 neighbor_pixel = reprojected + cast<int2>(spatial_radius * ctx.neighbors.read(neighbor_index, false));
            Surface neighbor = load_surface(ctx, neighbor_pixel, !current_neighbors);
            $if(valid_surface(neighbor) && any(neighbor_pixel != (current_neighbors ? make_int2(pixel) : temporal_pixel))) {
                const Uint address = pixel_index(make_uint2(neighbor_pixel), ctx.extent);
                if (current_neighbors && ctx.shared_gi) neighbor.plane_hash = load_receiver(ctx, address).plane_hash;
                $if(reuse_similar(expected, neighbor)) {
                    spatial.surface = neighbor;
                    spatial.pixel_index = address;
                    spatial.reservoir = load_reservoir(ctx, make_uint2(neighbor_pixel), history_slice);
                };
            };
        }

        ReceiverTargets targets;
        Bool base_only = false;
        const auto temporal_sample = sample_history(ctx, temporal, receiver);
        const auto spatial_sample = sample_history(ctx, spatial, receiver);
        $if(temporal_sample.pdf > 0.f || spatial_sample.pdf > 0.f) {
            auto it = endpoint.interaction();
            Toolkit::scene().materials().dispatch(it.material_id(), [&](const Material *material) {
                const auto bsdf = material->create_evaluator(it, swl);
                base_only = diffuse_proposal(ctx, expected, bsdf);
                targets.temporal = target_at(temporal_sample, bsdf, it.wo, base_only);
                targets.spatial = target_at(spatial_sample, bsdf, it.wo, base_only);
                if (ctx.shared_gi && use_temporal && bias_mode == 2u) {
                    // Both directions of pairwise MIS use the same BSDF on an unchanged
                    // stable plane. Re-evaluate the retained UV16 light, not the RIS UV.
                    $if(temporal.reservoir.count > 0.f && valid_reservoir(current) &&
                        same_material_receiver(receiver, temporal.surface, endpoint.hit_words(), endpoint.view_words(),
                            ctx.previous_hits.read(temporal.pixel_index, false),
                            ctx.previous_views.read(temporal.pixel_index, false))) {
                        const auto sample = evaluate_light_point(ctx, current.light_index, canonical.emission,
                                                                 canonical.point, receiver);
                        targets.current_at_temporal = target_at(sample, bsdf, it.wo, base_only);
                    };
                }
            });
        };

        if (use_temporal) {
            // Limit only previous-frame proposals. Current neighbors already
            // carry their temporal confidence, including on a disocclusion.
            const Float limit = static_cast<float>(history_multiplier);
            const Float cap = select(base_only, limit, glossy_history_limit(limit, endpoint.primary_roughness,
                                                                           endpoint.low_diffuse)) * current.count;
            temporal.reservoir.count = min(temporal.reservoir.count, cap);
            spatial.reservoir.count = min(spatial.reservoir.count, cap);
        }

        if (bias_mode == 2u) {
            // Pairwise cached self targets already exclude invisible samples. Cross targets must use the same support.
            const auto test_visibility = [&](const HistoryInput &history, const TriangleSample &sample, Float &target) {
                const Bool current_sample = valid_reservoir(current) && current.light_index == history.reservoir.light_index &&
                    current.packed_uv == history.reservoir.packed_uv;
                // A valid Pairwise winner was visible at its own receiver when stored.
                const Bool unchanged_ray = same_geometry && same_shadow_receiver(receiver, history.surface);
                $if(target > 0.f && !(current_sample || unchanged_ray)) {
                    target = select(visible(receiver, sample), target, 0.f);
                };
            };
            test_visibility(temporal, temporal_sample, targets.temporal);
            test_visibility(spatial, spatial_sample, targets.spatial);
            output = reuse_pairwise(ctx, current, canonical, receiver, temporal, spatial, targets, swl, sampler);
        } else {
            output = reuse_talbot(ctx, current, temporal, spatial, targets, swl, bias_mode == 3u, sampler);
        }
    };
    return output;
}

} // namespace vision::restir_di
