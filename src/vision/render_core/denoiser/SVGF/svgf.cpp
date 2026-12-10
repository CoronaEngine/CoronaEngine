#include "svgf.h"
#include "svgf_config.h"
#include "variance_estimator.h"
#include "prefilter.h"
#include <cstdlib>

namespace vision::svgf {

using Cfg = SVGFConfig;
namespace {
[[nodiscard]] bool env_flag(const char *name) noexcept {
    const char *value = std::getenv(name);
    return value != nullptr && value[0] != '\0' && value[0] != '0';
}

// Extract geometry once before the repeated neighbourhood/history queries.
// Hit barycentrics are deliberately absent: cached consumers use only inst_id.
struct CachedCoverageGuide {
    TriangleHitVar hit;
    Float3 position, normal, depth_position;
    Float2 motion;
    Uint branch;
    Bool valid, ambiguous;
    CachedCoverageGuide(const Var<ResolveParam> &param, Uint index, bool previous = false) {
        auto p = previous ? param.prev_guide_position.read(index) : param.guide_position.read(index);
        auto n = previous ? param.prev_guide_normal.read(index) : param.guide_normal.read(index);
        auto m = previous ? param.prev_guide_meta.read(index) : param.guide_meta.read(index);
        position = p.xyz(); normal = n.xyz(); motion = make_float2(p.w, n.w);
        depth_position = (previous ? param.prev_guide_depth.read(index) : param.guide_depth.read(index)).xyz();
        branch = m.x; ambiguous = m.y != 0u; hit.inst_id = m.z; valid = m.w != 0u;
    }
    void apply(Interaction &it) const { it.pos = position; it.ng = normal; }
    [[nodiscard]] Float3 depth_point(const Float3 &) const { return depth_position; }
};

// One compact plane at a time. Its storage aliases the finished Poisson
// scratch, and only the per-pixel OR of all layer edges survives this pass.
template<bool spatial>
[[nodiscard]] Bool cached_coverage_plane_edge(const Var<ResolveParam> &param, Uint center, Uint neighbor) {
    auto a = param.edge_identity.read(center), b = param.edge_identity.read(neighbor);
    Bool edge = (a.x != 0u) != (b.x != 0u);
    $if(a.x != 0u && b.x != 0u) {
        auto sa = param.edge_surface.read(center), sb = param.edge_surface.read(neighbor);
        if constexpr (spatial) {
            // Spatial scratch also retains valid sky endpoints (identity.x == 2).
            a = make_uint4(a.x, a.z, a.w, sa.x); b = make_uint4(b.x, b.z, b.w, sb.x);
            sa = make_uint4(sa.y, sa.z, 0u, 0u); sb = make_uint4(sb.y, sb.z, 0u, 0u);
        }
        edge |= a.y != b.y || a.z != b.z || a.w != b.w || sa.x != sb.x || sa.y != sb.y;
        $if(sa.y != InvalidUI32 && sb.y != InvalidUI32) {
            auto pa = param.edge_position.read(center), pb = param.edge_position.read(neighbor);
            auto na = param.edge_normal.read(center), nb = param.edge_normal.read(neighbor);
            Float depth = max(pa.w, 0.1f);
            edge |= dot(na.xyz(), nb.xyz()) < Cfg::Resolve::kNormalThreshold ||
                abs(dot(pb.xyz() - pa.xyz(), na.xyz())) > Cfg::Resolve::kPlaneThreshold * depth ||
                abs(pb.w - depth) > Cfg::Temporal::kDepthThreshold * depth;
        };
    };
    return edge;
}

template<bool cached>
[[nodiscard]] auto load_coverage_guide(const Var<ResolveParam> &param, Uint idx, bool previous = false) {
    if constexpr (cached) return CachedCoverageGuide(param, idx, previous);
    else return CoverageGeometryGuide(param, idx, previous ? param.prev_visibility.read(idx) : param.visibility.read(idx), previous);
}
template<bool cached>
[[nodiscard]] Bool load_coverage_edge(const Var<ResolveParam> &param, Uint center, Uint neighbor) {
    if constexpr (cached) return param.composed_coverage != 0u && param.edge_flags.read(center) != 0u;
    else return coverage_layer_edge(param, center, neighbor);
}

}

void SVGF::prepare_buffers() {
    uint pixel_num = pipeline()->pixel_num();
    auto rt_res = pipeline()->frame_buffer()->raytracing_resolution();
    OC_INFO_FORMAT("SVGF::prepare_buffers pipeline_pixel_num={}, framebuffer=({}, {}), raytracing=({}, {})",
                   pixel_num,
                   pipeline()->frame_buffer()->resolution().x, pipeline()->frame_buffer()->resolution().y,
                   rt_res.x, rt_res.y);
    init_buffer_zero(device(), svgf_data, pixel_num, "SVGF::svgf_data");
    svgf_data.register_self(0, pixel_num);
    init_buffer_zero(device(), svgf_data2, pixel_num, "SVGF::svgf_data2");
    svgf_data2.register_self(0, pixel_num);
    prepare_resolve(pixel_num);
}

void SVGF::prepare_resolve(uint pixel_num) {
    init_buffer_zero(device(), resolve_direct_[0], pixel_num, "SVGF::resolve_direct");
    init_buffer_zero(device(), resolve_direct2_[0], pixel_num, "SVGF::resolve_direct2");
    if (params_.coverage_only_) {
        // ReSTIR's total-radiance coverage uses only direct. PT requests the
        // second channel lazily in resolve(), after its input contract is known.
        resolve_indirect_[0] = {}; resolve_indirect2_[0] = {};
    } else {
        init_buffer_zero(device(), resolve_indirect_[0], pixel_num, "SVGF::resolve_indirect");
        init_buffer_zero(device(), resolve_indirect2_[0], pixel_num, "SVGF::resolve_indirect2");
    }
    layer_state_ = {};
    edge_frame_ = InvalidUI32; edge_mask_ = 0u;
}

void SVGF::prepare_stable_resources(uint2 resolution, bool layered, bool guided) {
    uint pixel_num = resolution.x * resolution.y;
    uint tile_num = layered && !params_.coverage_only_ ? ((resolution.x + 15u) / 16u) * ((resolution.y + 15u) / 16u) : 0u;
    uint layer_pixels = layered && !params_.coverage_only_ ? pixel_num : 0u;
    uint guide_pixels = guided ? pixel_num : 0u;
    if (active_tiles_.size() == tile_num && layer_data_[0].size() == layer_pixels && coverage_position_.size() == guide_pixels &&
        poisson_->guides_ready(guide_pixels, params_.coverage_only_)) { return; }
    // Callers may already have queued work using the old descriptors.
    pipeline()->stream() << synchronize() << commit();
    auto resize = [&]<typename T>(Buffer<T> &buffer, uint size, const char *name) {
        if (buffer.size() == size) { return; }
        if (size == 0u) { buffer = {}; }
        else { init_buffer_zero(device(), buffer, size, name); }
    };
    resize(active_tiles_, tile_num, "SVGF::active_tiles");
    resize(edge_flags_, guide_pixels, "SVGF::edge_flags");
    resize(coverage_position_, guide_pixels, "SVGF::coverage_position");
    resize(coverage_normal_, guide_pixels, "SVGF::coverage_normal");
    resize(coverage_depth_, guide_pixels, "SVGF::coverage_depth");
    resize(coverage_meta_, guide_pixels, "SVGF::coverage_meta");
    poisson_->prepare_guides(guide_pixels, params_.coverage_only_);
    for (uint layer = 0u; layer < StablePlaneCount - 1u; ++layer) {
        resize(layer_data_[layer], layer_pixels, "SVGF::layer_data");
        resize(layer_data2_[layer], layer_pixels, "SVGF::layer_data2");
    }
    layer_state_ = {};
    edge_frame_ = InvalidUI32; edge_mask_ = 0u;
}

void SVGF::set_stable_planes_enabled(bool enabled) noexcept {
    if (has_prepared_resources()) {
        prepare_stable_resources(pipeline()->resolution(), enabled, enabled);
    }
}

void SVGF::compile_resolve() {
    Pipeline *pipeline_ref = pipeline();
    // One warp handles a 16x16 tile (eight pixels per lane). Padding stays in
    // the vote, so partial tiles need neither unsafe reads nor block barriers.
    Kernel prepare_layer = [](Var<PrepareLayerParam> param) {
        configure_block(32u);
        Uint tile = dispatch_id() / 32u, lane = dispatch_id() % 32u;
        Uint tiles_x = (param.width + 15u) / 16u;
        Uint x = (tile % tiles_x) * 16u + lane % 16u;
        Uint y0 = (tile / tiles_x) * 16u + lane / 16u;
        Bool active = false;
        for (uint row = 0u; row < 8u; ++row) {
            Uint y = y0 + row * 2u;
            $if(x < param.width && y < param.height) {
                Uint idx = y * param.width + x;
                auto plane = param.planes.read(idx);
                Bool valid = plane->valid() != 0u && plane.surface.hit->is_hit() && plane.surface.hit.inst_id != InvalidUI32;
                active |= valid;
                $if(!valid) {
                    SVGFDataDualVar empty;
                    param.history.write(idx, empty);
                    param.direct.write(idx, make_RadType4(0.f));
                    param.indirect.write(idx, make_RadType4(0.f));
                    param.temp_direct.write(idx, make_RadType4(0.f));
                    param.temp_indirect.write(idx, make_RadType4(0.f));
                    param.guide_position.write(idx, make_float4(0.f));
                    param.guide_normal.write(idx, make_float4(0.f));
                    param.guide_identity.write(idx, make_uint4(0u));
                    param.guide_surface.write(idx, make_uint4(0u, InvalidUI32, InvalidUI32, 1u));
                };
            };
        }
        Uint valid_lanes = warp_active_count_bits(active);
        $if(lane == 0u) { param.active_tiles.write(tile, valid_lanes); };
    };
    prepare_layer_shader_ = device().compile(prepare_layer, "SVGF-PrepareLayerTiles");
    auto compile_guides = [&]<bool previous_only>() {
    Kernel prepare_guide = [pipeline_ref](Var<ResolveParam> param) {
        Uint idx = dispatch_id();
        for (bool previous : {false, true}) {
            if constexpr (previous_only) { if (!previous) continue; }
            $if(!previous || (param.history_valid != 0u && param.alpha == 1.f)) {
                auto primary = previous ? param.prev_visibility.read(idx) : param.visibility.read(idx);
                CoverageGeometryGuide guide(param, idx, primary, previous);
                Float3 position = make_float3(0.f), normal = make_float3(0.f);
                $if(!PixelStateUtils::is_sky(guide.hit)) {
                    $if(guide.replaced) {
                        position = guide.position; normal = guide.normal;
                    } $else {
                        Interaction it = pipeline_ref->geometry().compute_surface_interaction(guide.hit, false);
                        position = it.pos; normal = it.ng;
                    };
                };
                (previous ? param.prev_guide_position : param.guide_position).write(idx, make_float4(position, guide.motion.x));
                (previous ? param.prev_guide_normal : param.guide_normal).write(idx, make_float4(normal, guide.motion.y));
                (previous ? param.prev_guide_depth : param.guide_depth).write(idx, make_float4(guide.depth_point(position), 0.f));
                (previous ? param.prev_guide_meta : param.guide_meta).write(idx, make_uint4(guide.branch, cast<uint>(guide.ambiguous), guide.hit.inst_id, cast<uint>(guide.valid)));
            };
        }
    };
    return device().compile(prepare_guide, previous_only ? "SVGF-PreviousCoverageGuide" : "SVGF-CoverageGuide");
    };
    coverage_guide_shader_ = compile_guides.operator()<false>();
    if (params_.coverage_only_) previous_coverage_guide_shader_ = compile_guides.operator()<true>();
    Kernel prepare_edge = [](Var<ResolveParam> param) {
        Uint idx = dispatch_id();
        Uint plane_idx = param.edge_layer * dispatch_dim().x * dispatch_dim().y + idx;
        $if(param.coverage_planes.read(plane_idx)->valid() == 0u) {
            // Invalid planes participate only through their validity bit.
            // Their stale geometry is never read by the edge classifier.
            param.edge_identity.write(idx, make_uint4(0u));
            $return();
        };
        auto plane = param.coverage_planes.read(plane_idx);
        param.edge_identity.write(idx, make_uint4(plane->valid(), plane.branch_sequence, plane.instance_hash, plane.depth));
        param.edge_surface.write(idx, make_uint4(plane.material_id, plane.surface.hit.inst_id, 0u, 0u));
        param.edge_position.write(idx, make_float4(plane.surface.virtual_position.as_vec3(), length(plane.depth_position.as_vec3() - param.camera_pos.as_vec3())));
        param.edge_normal.write(idx, make_float4(plane.surface.virtual_geometric_normal.as_vec3(), 0.f));
    };
    edge_guide_shader_ = device().compile(prepare_edge, "SVGF-CoverageEdgeGuide");
    auto compile_edges = [&]<bool spatial>() {
    Kernel classify_edge = [&](Var<ResolveParam> param) {
        Uint idx = dispatch_id();
        Int2 pixel = make_int2(dispatch_idx().xy()), size = make_int2(dispatch_dim().xy());
        Bool edge = false;
        $if(param.edge_layer != 0u) { edge = param.edge_flags.read(idx) != 0u; };
        $for(y, -1, 2) {
            $for(x, -1, 2) {
                Int2 tap = pixel + make_int2(x, y);
                $if(!edge && (x != 0 || y != 0) && all(tap >= 0) && all(tap < size)) {
                    edge = cached_coverage_plane_edge<spatial>(param, idx, cast<uint>(tap.y * size.x + tap.x));
                };
            };
        };
        param.edge_flags.write(idx, cast<uint>(edge));
    };
    return device().compile(classify_edge, spatial ? "SVGF-SpatialClassifyEdge" : "SVGF-CoverageClassifyEdge");
    };
    edge_classify_shader_ = compile_edges.operator()<false>();
    spatial_edge_classify_shader_ = compile_edges.operator()<true>();
    if (params_.coverage_only_) {
        // Each 16x8 block decodes one 18x10 halo per layer, then reuses the
        // compact geometry for all eight comparisons. Keep every padded lane
        // in both barriers before the shared storage serves the next layer.
        Kernel tiled_edges = [pipeline_ref](Var<ResolveParam> param) {
            configure_block(128u);
            SharedArray<float4, 180> positions, normals;
            SharedArray<uint4, 180> identities;
            SharedArray<uint2, 180> surfaces;
            SharedArray<uint4, 180> coverage;
            Uint tile = dispatch_id() / 128u, lane = dispatch_id() % 128u;
            Uint tiles_x = (param.edge_resolution.x + 15u) / 16u;
            Int2 size = make_int2(param.edge_resolution);
            Int2 origin = make_int2(make_uint2(tile % tiles_x, tile / tiles_x) * make_uint2(16u, 8u)) - 1;
            Int2 pixel = origin + 1 + make_int2(lane % 16u, lane / 16u);
            Uint center = (lane / 16u + 1u) * 18u + lane % 16u + 1u;
            Bool edge = false;
            Bool ambiguous = false, base_valid = false;
            Float3 base_position = make_float3(0.f), base_normal = make_float3(0.f);
            Uint base_instance = InvalidUI32, base_branch = 0u, base_motion = 0u;
            $for(layer, StablePlaneCount) {
                $for(entry, lane, 180u, 128u) {
                    Int2 q = origin + make_int2(entry % 18u, entry / 18u);
                    Uint4 identity = make_uint4(0u);
                    $if(all(q >= 0) && all(q < size)) {
                        Uint index = layer * param.edge_resolution.x * param.edge_resolution.y +
                            cast<uint>(q.y * size.x + q.x);
                        $if(param.coverage_planes.read(index)->valid() != 0u) {
                            auto plane = param.coverage_planes.read(index);
                            identity = make_uint4(plane->valid(), plane.branch_sequence, plane.instance_hash, plane.depth);
                            surfaces.write(entry, make_uint2(plane.material_id, plane.surface.hit.inst_id));
                            positions.write(entry, make_float4(plane.surface.virtual_position.as_vec3(),
                                length(plane.depth_position.as_vec3() - param.camera_pos.as_vec3())));
                            normals.write(entry, make_float4(plane.surface.virtual_geometric_normal.as_vec3(), 0.f));
                            $if(layer == 0u) {
                                coverage.write(entry, make_uint4(plane.surface.stable_branch, plane.motion_storage,
                                    cast<uint>(plane.surface.approximate != 0u || PixelStateUtils::is_sky(plane.surface.hit)), 0u));
                            };
                        };
                    };
                    // Invalid geometry remains unread, just as in the original
                    // guide pass. The validity word is initialized for the halo.
                    identities.write(entry, identity);
                };
                synchronize_block();
                $if(all(pixel < size)) {
                    auto a = identities.read(center);
                    $if(layer == 0u) {
                        base_valid = a.x != 0u;
                        $if(base_valid) {
                            auto metadata = coverage.read(center);
                            base_position = positions.read(center).xyz(); base_normal = normals.read(center).xyz();
                            base_instance = surfaces.read(center).y; base_branch = metadata.x; base_motion = metadata.y;
                            ambiguous = metadata.z != 0u;
                        };
                    } $else {
                        ambiguous |= a.x != 0u;
                    };
                    $for(y, -1, 2) {
                        $for(x, -1, 2) {
                            Int2 tap = pixel + make_int2(x, y);
                            $if(!edge && (x != 0 || y != 0) && all(tap >= 0) && all(tap < size)) {
                                Uint neighbor = cast<uint>(cast<int>(center) + y * 18 + x);
                                auto b = identities.read(neighbor);
                                edge = (a.x != 0u) != (b.x != 0u);
                                $if(a.x != 0u && b.x != 0u) {
                                    auto sa = surfaces.read(center), sb = surfaces.read(neighbor);
                                    edge |= a.y != b.y || a.z != b.z || a.w != b.w || sa.x != sb.x || sa.y != sb.y;
                                    $if(sa.y != InvalidUI32 && sb.y != InvalidUI32) {
                                        auto pa = positions.read(center), pb = positions.read(neighbor);
                                        auto na = normals.read(center), nb = normals.read(neighbor);
                                        Float depth = max(pa.w, 0.1f);
                                        edge |= dot(na.xyz(), nb.xyz()) < Cfg::Resolve::kNormalThreshold ||
                                            abs(dot(pb.xyz() - pa.xyz(), na.xyz())) > Cfg::Resolve::kPlaneThreshold * depth ||
                                            abs(pb.w - depth) > Cfg::Temporal::kDepthThreshold * depth;
                                    };
                                };
                            };
                        };
                    };
                };
                synchronize_block();
            };
            $if(all(pixel < size)) {
                Uint index = cast<uint>(pixel.y * size.x + pixel.x);
                param.edge_flags.write(index, cast<uint>(edge));
                Float3 position = make_float3(0.f), normal = make_float3(0.f);
                Float2 motion = stable_motion(param, index);
                Uint branch = 0u, instance = InvalidUI32;
                $if(!ambiguous && base_valid) {
                    position = base_position; normal = base_normal;
                    motion = unpack_storage_half2(base_motion); branch = base_branch; instance = base_instance;
                } $else {
                    auto primary = param.visibility.read(index);
                    instance = primary.inst_id;
                    $if(!PixelStateUtils::is_sky(primary)) {
                        Interaction it = pipeline_ref->geometry().compute_surface_interaction(primary, false);
                        position = it.pos; normal = it.ng;
                    };
                };
                // Composed coverage explicitly resets approximate=false. Its
                // depth guide therefore uses this same virtual/primary position.
                param.guide_position.write(index, make_float4(position, motion.x));
                param.guide_normal.write(index, make_float4(normal, motion.y));
                param.guide_depth.write(index, make_float4(position, 0.f));
                param.guide_meta.write(index, make_uint4(branch, cast<uint>(ambiguous), instance, 1u));
            };
        };
        tiled_edge_classify_shader_ = device().compile(tiled_edges, "SVGF-CoverageEdgeAndGuide-Tiled");
    }
    // Specialize on the host so the ordinary path retains its original work.
    auto compile_filter = [&]<bool cached, bool total_radiance>() {
    Kernel kernel = [pipeline_ref](Var<ResolveParam> param) {
        pipeline_ref->scene().sensor()->load_data();
        pipeline_ref->renderer().sampler()->load_data();
        Float2 film_offset = pixel_filter_offset(pipeline_ref, dispatch_idx().xy(), param.frame_index);
        Int2 filter_radius = make_int2(ceil(pipeline_ref->scene().sensor()->filter()->radius()));
        Uint idx = dispatch_id();
        Int2 pixel = make_int2(dispatch_idx().xy());
        Int2 size = make_int2(dispatch_dim().xy());
        auto center_guide = load_coverage_guide<cached>(param, idx);
        $if(!center_guide.valid) {
            param.output_direct.write(idx, make_float4(0.f));
            if constexpr (total_radiance) {
                $if(param.alpha < 1.f) { param.direct.write(idx, make_RadType4(make_float3(0.f), param.direct.read(idx).w)); };
            }
            if constexpr (!total_radiance) param.output_indirect.write(idx, make_float4(0.f));
        } $else {
        TriangleHitVar hit = center_guide.hit;
        Bool sky = PixelStateUtils::is_sky(hit);
        Float3 center_pos = make_float3(0.f);
        Float3 center_normal = make_float3(0.f);
        Float depth = 0.1f;
        $if(!sky) {
            Interaction center{false};
            if constexpr (!cached) center = pipeline_ref->geometry().compute_surface_interaction(hit, false);
            center_guide.apply(center);
            center_pos = center.pos;
            center_normal = center.ng;
            depth = max(length(center_guide.depth_point(center_pos) - param.camera_pos.as_vec3()), 0.1f);
        };
        Float edge_history = 0.f;
        $if(param.alpha < 1.f) {
            // The footprint itself jitters. Retain coverage classification until
            // invalidation so it cannot toggle the temporal weight every frame.
            edge_history = param.history_direct.read(idx).w;
        };
        Bool edge = edge_history > 0.f;
        // Moving views also need coverage reconstruction at subpixel edges.
        $if(!edge) {
            for (int y = -1; y <= 1; ++y) {
                for (int x = -1; x <= 1; ++x) {
                    if (x == 0 && y == 0) { continue; }
                    Int2 tap_pixel = pixel + make_int2(x, y);
                    $if(!edge && all(tap_pixel >= 0) && all(tap_pixel < size)) {
                        Uint tap_idx = cast<uint>(tap_pixel.y * size.x + tap_pixel.x);
                        auto tap_guide = load_coverage_guide<cached>(param, tap_idx);
                        TriangleHitVar tap = tap_guide.hit;
                        Bool tap_sky = PixelStateUtils::is_sky(tap);
                        edge = (center_guide.branch != tap_guide.branch) || (hit.inst_id != tap.inst_id) || (sky != tap_sky) ||
                               load_coverage_edge<cached>(param, idx, tap_idx);
                        $if(!edge && !sky && !tap_sky) {
                            Interaction neighbor{false};
                            if constexpr (!cached) neighbor = pipeline_ref->geometry().compute_surface_interaction(tap, false);
                            tap_guide.apply(neighbor);
                            edge = dot(center_normal, neighbor.ng) < Cfg::Resolve::kNormalThreshold ||
                                   abs(dot(neighbor.pos - center_pos, center_normal)) >
                                       Cfg::Resolve::kPlaneThreshold * depth;
                        };
                    };
                }
            }
        };
        // A boundary first seen late must not inherit the camera's entire age:
        // its previous estimate was only an EMA. Seed it with that weight, then
        // count real local observations. Zero metadata means surface interior.
        Float edge_count = ocarina::select(edge_history > 0.f,
            min(edge_history + 1.f, float(Cfg::Resolve::kHistoryPrecisionLimit)),
            1.f / param.interior_alpha);
        Float alpha = ocarina::select(edge, 1.f / edge_count, param.interior_alpha);
        Float3 reprojected_direct = make_float3(0.f);
        Float3 reprojected_indirect = make_float3(0.f);
        Float reprojection_weight = 0.f;
        Float supported_weight = 0.f;
        Float moving_alpha = 1.f;
        Bool moving_edge = edge && !sky && !center_guide.ambiguous && param.alpha == 1.f && param.history_valid != 0u &&
                           param.channel_kind == uint(RealTimeDenoiseInput::ChannelKind::DirectIndirect);
        $if(moving_edge) {
            Float2 motion = center_guide.motion;
            moving_alpha = max(Cfg::Resolve::kMovingAlpha,
                               saturate(length(motion) / Cfg::Resolve::kMotionRejectPixels));
            Float2 previous_pixel = make_float2(pixel) - motion;
            Int2 base = make_int2(floor(previous_pixel));
            Float2 fraction = previous_pixel - floor(previous_pixel);
            // Resolved colour stays on the pixel-centre grid. Each raw guide
            // has its own jitter; validate the actual previous sample positions.
            Float2 guide_pixel = previous_pixel + film_offset;
            Int2 guide_base = make_int2(floor(guide_pixel));
            Float guide_weight_sum = 0.f;
            Float expected_depth = max(length(center_guide.depth_point(center_pos) - param.prev_camera_pos.as_vec3()), 0.1f);
            $for(y, -filter_radius.y, filter_radius.y + 2) {
                $for(x, -filter_radius.x, filter_radius.x + 2) {
                    Int2 guide_p = guide_base + make_int2(x, y);
                    $if(all(guide_p >= 0) && all(guide_p < size)) {
                        Float2 guide_offset = pixel_filter_offset(pipeline_ref, make_uint2(guide_p),
                                                                  max(param.frame_index, 1u) - 1u);
                        Float guide_weight = film_tent_weight(make_float2(guide_p) + guide_offset - guide_pixel);
                        guide_weight_sum += guide_weight;
                        $if(guide_weight > 0.f) {
                            Uint tap_idx = cast<uint>(guide_p.y * size.x + guide_p.x);
                            auto tap_guide = load_coverage_guide<cached>(param, tap_idx, true);
                            TriangleHitVar tap = tap_guide.hit;
                            $if(!PixelStateUtils::is_sky(tap)) {
                                Interaction previous{false};
                                if constexpr (!cached) previous = pipeline_ref->geometry().compute_surface_interaction(tap, false);
                                tap_guide.apply(previous);
                                Float previous_depth = length(tap_guide.depth_point(previous.pos) - param.prev_camera_pos.as_vec3());
                                // Coverage may cross adjacent facets of the same
                                // object (e.g. a cabinet bevel). Requiring matching
                                // normals here would preserve its aliased black edge.
                                // Reject opposite-facing sides of a thin shell.
                                // Depth/plane support and the current colour box
                                // still bound reuse; illumination uses its own normals.
                                Bool consistent = !tap_guide.ambiguous && (center_guide.branch == tap_guide.branch) && tap.inst_id == hit.inst_id &&
                                    dot(center_normal, previous.ng) >= -0.1f &&
                                    abs(previous_depth - expected_depth) < Cfg::Temporal::kDepthThreshold * expected_depth &&
                                    abs(dot(previous.pos - center_pos, center_normal)) < Cfg::Resolve::kPlaneThreshold * expected_depth;
                                // Resolved history represents a pixel footprint, not
                                // just its current jittered hit. A subpixel grille
                                // alternates between shell and holes; either surface
                                // can support coverage when it is still present in
                                // the current reconstruction neighbourhood. Validate
                                // that surface's geometry instead of accepting an
                                // unrelated previous hit or opposite-facing shell.
                                $if(!consistent) {
                                    $for(cy, -1, 2) {
                                        $for(cx, -1, 2) {
                                            Int2 q = pixel + make_int2(cx, cy);
                                            $if(!consistent && all(q >= 0) && all(q < size)) {
                                                Uint neighbor_idx = cast<uint>(q.y * size.x + q.x);
                                                auto neighbor_guide = load_coverage_guide<cached>(param, neighbor_idx);
                                                TriangleHitVar neighbor_hit = neighbor_guide.hit;
                                                $if(neighbor_hit.inst_id == tap.inst_id) {
                                                    Interaction neighbor{false};
                                                    if constexpr (!cached) neighbor = pipeline_ref->geometry().compute_surface_interaction(neighbor_hit, false);
                                                    neighbor_guide.apply(neighbor);
                                                    Float neighbor_depth = max(length(neighbor_guide.depth_point(neighbor.pos) - param.prev_camera_pos.as_vec3()), 0.1f);
                                                    consistent = !tap_guide.ambiguous && !neighbor_guide.ambiguous &&
                                                        (center_guide.branch == neighbor_guide.branch) && (neighbor_guide.branch == tap_guide.branch) && dot(neighbor.ng, previous.ng) >= -0.1f &&
                                                        abs(previous_depth - neighbor_depth) < Cfg::Temporal::kDepthThreshold * neighbor_depth &&
                                                        abs(dot(previous.pos - neighbor.pos, neighbor.ng)) < Cfg::Resolve::kPlaneThreshold * neighbor_depth;
                                                };
                                            };
                                        };
                                    };
                                };
                                supported_weight += ocarina::select(consistent, guide_weight, 0.f);
                            };
                        };
                    };
                };
            };
            // Irregular samples do not have a partition-of-unity weight sum.
            supported_weight /= max(guide_weight_sum, 1e-6f);
            for (int y = 0; y < 2; ++y) {
                for (int x = 0; x < 2; ++x) {
                    Float weight = (x ? fraction.x : 1.f - fraction.x) *
                                   (y ? fraction.y : 1.f - fraction.y);
                    Int2 p = base + make_int2(x, y);
                    $if(weight > 0.f && all(p >= 0) && all(p < size)) {
                        Uint tap_idx = cast<uint>(p.y * size.x + p.x);
                        // Reconstruct coverage with the full bilinear footprint,
                        // only when it includes this surface. Renormalizing just
                        // same-surface taps would preserve the aliased silhouette.
                        auto history_guide = load_coverage_guide<cached>(param, tap_idx, true);
                        $if(!history_guide.ambiguous) {
                        reprojected_direct += param.history_direct.read(tap_idx).xyz() * weight;
                        if constexpr (!total_radiance) reprojected_indirect += param.history_indirect.read(tap_idx).xyz() * weight;
                        reprojection_weight += weight;
                        };
                    };
                }
            }
        };
        Bool reuse_coverage = moving_edge && moving_alpha < 1.f && reprojection_weight > 0.99f &&
                              supported_weight > Cfg::Resolve::kMinReprojectionSupport;
        auto resolve_channel = [&](auto &radiance, auto &history, auto &output, Float3 reprojected) {
            RadType4Var current = radiance.read(idx);
            // Never persist non-finite samples. The presentation/debug checks
            // are too late for history and may be disabled in release builds.
            Float3 color = ocarina::zero_if_nan_inf(make_float3(current.xyz()));
            $if(edge && param.alpha == 1.f &&
                param.channel_kind == uint(RealTimeDenoiseInput::ChannelKind::DirectIndirect)) {
                // Reconstruct the jittered radiance samples at the pixel centre.
                // Coverage includes BOTH sides of a silhouette. Requiring equal
                // instance/normal here preserves black subpixel holes forever.
                // A positive one-pixel tent footprint preserves complementary
                // dark/bright edges; it does not feed illumination history.
                Float3 sum = make_float3(0.f);
                Float weight_sum = 0.f;
                $for(y, -filter_radius.y, filter_radius.y + 1) {
                    $for(x, -filter_radius.x, filter_radius.x + 1) {
                        Int2 p = pixel + make_int2(x, y);
                        $if(all(p >= 0) && all(p < size)) {
                            Float2 offset = pixel_filter_offset(pipeline_ref, make_uint2(p), param.frame_index);
                            Float weight = film_tent_weight(make_float2(x, y) + offset);
                            Uint tap_idx = cast<uint>(p.y * size.x + p.x);
                            sum += ocarina::zero_if_nan_inf(make_float3(radiance.read(tap_idx).xyz())) * weight;
                            weight_sum += weight;
                        };
                    };
                };
                color = ocarina::select(weight_sum > 0.f, sum / max(weight_sum, 1e-6f), color);
            };
            $if(alpha < 1.f) {
                Float3 previous = history.read(idx).xyz();
                color = previous + alpha * (color - previous);
            };
            $if(reuse_coverage) {
                // Clamp the already-denoised, remodulated history, never the
                // sparse Monte Carlo samples used for illumination accumulation.
                Float3 lower = color;
                Float3 upper = color;
                for (int y = -1; y <= 1; ++y) {
                    for (int x = -1; x <= 1; ++x) {
                        Int2 p = clamp(pixel + make_int2(x, y), make_int2(0), size - 1);
                        Float3 neighbor = ocarina::zero_if_nan_inf(make_float3(radiance.read(cast<uint>(p.y * size.x + p.x)).xyz()));
                        lower = min(lower, neighbor); upper = max(upper, neighbor);
                    }
                }
                Float3 previous = clamp(ocarina::zero_if_nan_inf(reprojected), lower, upper);
                color = previous + moving_alpha * (color - previous);
            };
            // FP32 history avoids stagnation at small alpha on dark FP16 colours.
            Float count = ocarina::select(edge, edge_count, 0.f);
            $if(!center_guide.valid) { color = make_float3(0.f); count = 0.f; };
            output.write(idx, make_float4(color, count));
            if constexpr (total_radiance) {
                // Stationary coverage reads only its own raw radiance. The tent
                // and moving-history colour box both require alpha==1, so this
                // write cannot race a neighbour's current-image reads.
                $if(param.alpha < 1.f) { radiance.write(idx, make_RadType4(color, current.w)); };
            }
        };
        resolve_channel(param.direct, param.history_direct, param.output_direct, reprojected_direct);
        if constexpr (!total_radiance) resolve_channel(param.indirect, param.history_indirect, param.output_indirect, reprojected_indirect);
        };
    };
    const char *name = total_radiance
        ? (cached ? "SVGF-CoverageResolve-Total-Cached" : "SVGF-CoverageResolve-Total")
        : (cached ? "SVGF-CoverageResolve-Cached" : "SVGF-CoverageResolve");
    return device().compile(kernel, name);
    };
    resolve_shader_ = compile_filter.operator()<true, false>();
    legacy_resolve_shader_ = compile_filter.operator()<false, false>();
    if (params_.coverage_only_) {
        total_resolve_shader_ = compile_filter.operator()<true, true>();
        total_legacy_resolve_shader_ = compile_filter.operator()<false, true>();
    }
    // Neighbourhood reads above must see one immutable current image. Publish
    // in a separate dispatch, avoiding an in-place read/write race at edges.
    auto compile_publish = [&]<bool total_radiance>() {
    Kernel publish = [](Var<ResolveParam> param) {
        Uint idx = dispatch_id();
        param.direct.write(idx, make_RadType4(param.output_direct.read(idx).xyz(), param.direct.read(idx).w));
        if constexpr (!total_radiance) param.indirect.write(idx, make_RadType4(param.output_indirect.read(idx).xyz(), param.indirect.read(idx).w));
    };
    return device().compile(publish, total_radiance ? "SVGF-PublishResolve-Total" : "SVGF-PublishResolve");
    };
    publish_resolve_shader_ = compile_publish.operator()<false>();
    if (params_.coverage_only_) total_publish_resolve_shader_ = compile_publish.operator()<true>();
    layer_state_ = {};
    edge_frame_ = InvalidUI32; edge_mask_ = 0u;
}

CommandBatch SVGF::resolve(RealTimeDenoiseInput &input) {
    const bool total_radiance = params_.coverage_only_ && input.total_radiance_coverage &&
        input.channel_kind == RealTimeDenoiseInput::ChannelKind::DirectIndirect;
    const uint indirect_pixels = total_radiance ? 0u : input.resolution.x * input.resolution.y;
    if (resolve_indirect_[0].size() != indirect_pixels) {
        // A channel-layout switch may replace descriptors already queued by a
        // prior frame. This wait occurs only on PT/ReSTIR contract transitions.
        pipeline()->stream() << synchronize() << commit();
        if (total_radiance) {
            resolve_indirect_[0] = {}; resolve_indirect2_[0] = {};
        } else {
            init_buffer_zero(device(), resolve_indirect_[0], indirect_pixels, "SVGF::resolve_indirect");
            init_buffer_zero(device(), resolve_indirect2_[0], indirect_pixels, "SVGF::resolve_indirect2");
        }
        layer_state_ = {};
        edge_frame_ = InvalidUI32; edge_mask_ = 0u;
    }
    auto &state = layer_state_[input.layer_index];
    const auto &camera = scene().sensor();
    const float4x4 transform = camera->host_c2w();
    bool history_valid = state.history > 0u && input.frame_index > 0u &&
                      state.frame != InvalidUI32 && state.frame + 1u == input.frame_index &&
                      camera->fov_y() == state.fov;
    const auto geometry_revision = pipeline()->geometry().gpu_resource()->visibility_revision();
    // Fixed-pixel coverage averaging requires both the camera and geometry to
    // remain still. Animated surfaces use the moving/reprojected resolve path.
    bool stationary = history_valid && state.geometry_revision == geometry_revision;
    for (uint i = 0u; i < 4u; ++i) {
        stationary = stationary && all(transform[i] == state.camera[i]);
    }
    state.history = stationary
                           ? std::min(state.history + 1u, Cfg::Resolve::kHistoryPrecisionLimit)
                           : 1u;
    state.camera = transform;
    state.fov = camera->fov_y();
    state.frame = input.frame_index;
    state.geometry_revision = geometry_revision;

    ResolveParam param;
    param.prev_guide_position = coverage_position_.descriptor();
    param.prev_guide_normal = coverage_normal_.descriptor();
    param.prev_guide_depth = coverage_depth_.descriptor();
    param.prev_guide_meta = coverage_meta_.descriptor();
    param.edge_position = poisson_->guide_position().descriptor();
    param.edge_normal = poisson_->guide_normal().descriptor();
    param.edge_identity = poisson_->guide_identity().descriptor();
    param.edge_surface = poisson_->guide_surface().descriptor();

    bind_stable_planes(param, input);
    // The compact edge pass finishes before these same images become the
    // current coverage guide. Float4 and uint4 have identical storage extents.
    param.guide_position = poisson_->guide_position().descriptor();
    param.guide_normal = poisson_->guide_normal().descriptor();
    param.guide_meta = poisson_->guide_identity().descriptor();
    auto scratch_surface = poisson_->guide_surface();
    param.guide_depth = BufferView<float4>{scratch_surface.handle(), scratch_surface.size()}.descriptor();
    param.edge_flags = edge_flags_.descriptor();
    param.edge_resolution = input.resolution;
    param.composed_coverage = input.composed_coverage;
    if (input.composed_coverage) {
        param.coverage_planes = input.coverage_planes.descriptor();
        param.prev_coverage_planes = input.prev_coverage_planes.descriptor();
        param.compact_coverage_history = input.prev_coverage_history.size() != 0u;
        if (param.compact_coverage_history != 0u) param.prev_coverage_history = input.prev_coverage_history.descriptor();
    }
    param.direct = input.direct.descriptor();
    param.indirect = input.indirect.descriptor();
    const bool even = (input.frame_index & 1u) == 0u;
    param.history_direct = (even ? resolve_direct_[input.layer_index] : resolve_direct2_[input.layer_index]).view().descriptor();
    param.output_direct = (even ? resolve_direct2_[input.layer_index] : resolve_direct_[input.layer_index]).view().descriptor();
    if (!total_radiance) {
        param.history_indirect = (even ? resolve_indirect_[input.layer_index] : resolve_indirect2_[input.layer_index]).view().descriptor();
        param.output_indirect = (even ? resolve_indirect2_[input.layer_index] : resolve_indirect_[input.layer_index]).view().descriptor();
    }
    param.visibility = input.visibility.descriptor();
    param.prev_visibility = input.prev_visibility.descriptor();
    param.motion_vectors = input.motion_vec.descriptor();
    param.camera_pos = input.camera_pos;
    param.prev_camera_pos = input.prev_camera_pos;
    param.history_valid = history_valid;
    param.channel_kind = static_cast<uint>(input.channel_kind);
    param.frame_index = input.frame_index;
    param.alpha = 1.f / static_cast<float>(state.history);
    param.interior_alpha = 1.f / static_cast<float>(std::min(state.history, Cfg::Resolve::kInteriorHistory));
    CommandBatch ret;
    bool current_guide_ready = false;
    if (input.use_stable_planes || input.composed_coverage) {
        if (input.composed_coverage && (edge_frame_ != input.frame_index || edge_mask_ != (1u << StablePlaneCount) - 1u)) {
            if (total_radiance) {
                const uint tiles = ((input.resolution.x + 15u) / 16u) * ((input.resolution.y + 7u) / 8u);
                ret << tiled_edge_classify_shader_(param).dispatch(tiles * 128u);
                current_guide_ready = true;
            } else {
                for (uint layer = 0u; layer < StablePlaneCount; ++layer) {
                    param.edge_layer = layer;
                    ret << edge_guide_shader_(param).dispatch(input.resolution);
                    ret << edge_classify_shader_(param).dispatch(input.resolution);
                }
            }
        }
        if (current_guide_ready) {
            if (history_valid && param.alpha == 1.f) ret << previous_coverage_guide_shader_(param).dispatch(input.resolution);
        } else {
            ret << coverage_guide_shader_(param).dispatch(input.resolution);
        }
        const auto &filter = total_radiance ? total_resolve_shader_ : resolve_shader_;
        ret << filter(param).dispatch(input.resolution);
    } else {
        const auto &filter = total_radiance ? total_legacy_resolve_shader_ : legacy_resolve_shader_;
        ret << filter(param).dispatch(input.resolution);
    }
    edge_mask_ = 0u;
    const auto &publish = total_radiance ? total_publish_resolve_shader_ : publish_resolve_shader_;
    if (!(total_radiance && param.alpha < 1.f)) ret << publish(param).dispatch(input.resolution);
    return ret;
}

void SVGF::compute_GBuffer(const vision::RayState &rs, const vision::Interaction &it) noexcept {
}

void SVGF::initialize_(const vision::NodeDesc &node_desc) noexcept {
    poisson_ = make_shared<PoissonFilter>(this);
    modulator_ = make_shared<Modulator>(this);
    variance_estimator_ = make_shared<VarianceEstimator>(this);
    prefilter_ = make_shared<Prefilter>(this);
}

void SVGF::render_sub_UI(Widgets *widgets) noexcept {
    bool enabled = params_.switch_;
    if (widgets->check_box("turn on", &enabled)) {
        changed_ = true;
        set_enabled(enabled);
    }
    changed_ |= widgets->input_float_limit("sigma_rt", &params_.sigma_rt_,
                                           0.01, 1e10, 1, 3);
    changed_ |= widgets->input_float_limit("sigma_normal", &params_.sigma_normal_,
                                           0.01, 1e10, 1, 3);
    changed_ |= widgets->input_float_limit("sigma_depth", &params_.sigma_depth_,
                                           0.01, 10.0, 0.1, 0.5);
}

bool SVGF::history_valid(const RealTimeDenoiseInput &input) const noexcept {
    return input.frame_index > 0u && (input.layer_count == 1u ||
        (layer_state_[input.layer_index].temporal_frame != InvalidUI32 &&
         layer_state_[input.layer_index].temporal_frame + 1u == input.frame_index));
}

bool SVGF::needs_stable_plane_history(uint frame) const noexcept {
    if (!params_.coverage_only_) return true;
    const auto &state = layer_state_[0];
    const auto &camera = scene().sensor();
    if (state.history == 0u || frame == 0u || state.frame == InvalidUI32 ||
        state.frame + 1u != frame || camera->fov_y() != state.fov) return false;
    const auto transform = camera->host_c2w();
    for (uint i = 0u; i < 4u; ++i) {
        if (any(transform[i] != state.camera[i])) return true;
    }
    return false;
}

void SVGF::prepare() noexcept {
    if (params_.coverage_only_) {
        prepare_resolve(pipeline()->pixel_num());
        set_stable_planes_enabled(pipeline()->renderer().integrator()->stable_planes_enabled());
        return;
    }
    prepare_buffers();
    frame_buffer().register_callback(shared_from_this());
    poisson_->prepare();
    modulator_->prepare();
    variance_estimator_->prepare();
    prefilter_->prepare();
    set_stable_planes_enabled(pipeline()->renderer().integrator()->stable_planes_enabled());
}

void SVGF::compile() noexcept {
    if (params_.coverage_only_) { compile_resolve(); return; }
    poisson_->compile();
    modulator_->compile();
    variance_estimator_->compile();
    prefilter_->compile();
    compile_resolve();
}

CommandBatch SVGF::dispatch(vision::RealTimeDenoiseInput &input) noexcept {
    CommandBatch ret;
    if (params_.switch_) {
        prepare_stable_resources(input.resolution,
            input.layer_count > 1u || input.composed_coverage, input.use_stable_planes || input.composed_coverage);
        if (input.composed_coverage || params_.coverage_only_) {
            if (!env_flag("VISION_SVGF_SKIP_RESOLVE")) ret << resolve(input);
            else layer_state_[0].history = 0u;
            return ret;
        }
        const bool radiance_domain = env_flag("VISION_SVGF_RADIANCE_DOMAIN");
        const bool skip_variance = env_flag("VISION_SVGF_SKIP_VARIANCE");
        const bool skip_prefilter = env_flag("VISION_SVGF_SKIP_PREFILTER") || !params_.spatial_filter_;
        const bool skip_poisson = env_flag("VISION_SVGF_SKIP_POISSON") || !params_.spatial_filter_;

        // Repeated or bypassed layer dispatches cannot reuse earlier edge votes.
        if (edge_frame_ != input.frame_index || (edge_mask_ & (1u << input.layer_index)) != 0u) {
            edge_frame_ = input.frame_index; edge_mask_ = 0u;
        }
        const bool fused_modulation = !radiance_domain && !skip_poisson && input.use_stable_planes &&
            input.layer_count > 1u && input.channel_kind == RealTimeDenoiseInput::ChannelKind::DirectIndirect;
        if (input.use_stable_planes && input.layer_count > 1u && !fused_modulation) {
            PrepareLayerParam prepare;
            prepare.planes = input.stable_planes.descriptor();
            prepare.history = svgf_buffer_cur(input.frame_index, input.layer_index).descriptor();
            prepare.direct = input.direct.descriptor();
            prepare.indirect = input.indirect.descriptor();
            prepare.temp_direct = poisson_->temp_buffer_direct().descriptor();
            prepare.temp_indirect = poisson_->temp_buffer_indirect().descriptor();
            poisson_->bind_guides(prepare);
            bind_tiles(prepare);
            prepare.width = input.resolution.x; prepare.height = input.resolution.y;
            const uint tiles = ((prepare.width + 15u) / 16u) * ((prepare.height + 15u) / 16u);
            ret << prepare_layer_shader_(prepare).dispatch(tiles * 32u);
        }
        if (fused_modulation) {
            ret << poisson_->dispatch_guide(input, true);
        } else if (!radiance_domain) {
            ret << modulator_->demodulate(input);
        }
        if (!skip_variance) {
            ret << variance_estimator_->dispatch_variance(input);
        }
        if (input.use_stable_planes && !fused_modulation && (!skip_prefilter || !skip_poisson)) {
            ret << poisson_->dispatch_guide(input);
        }
        if (!skip_prefilter) {
            // The temporal bypass does not produce current shading guides.
            // Preserve geometry-guided spatial filtering for this ablation.
            ret << prefilter_->dispatch(input, !skip_variance);
        }
        
        if (!skip_poisson) {
            for (uint i = 0; i < Cfg::Poisson::kIterationCount; ++i) {
                ret << poisson_->dispatch_combined(input, Cfg::Poisson::kStepSizes[i], i, !skip_variance, fused_modulation);
            }
        }
        if (!radiance_domain && !fused_modulation) {
            ret << modulator_->modulate(input);
        }
        if (fused_modulation && !env_flag("VISION_SVGF_SKIP_RESOLVE")) {
            // Consume each layer's prepared geometry before the next layer
            // reuses scratch. Resolve falls back if any layer was not prepared.
            ResolveParam edge;
            edge.edge_position = poisson_->guide_position().descriptor();
            edge.edge_normal = poisson_->guide_normal().descriptor();
            edge.edge_identity = poisson_->guide_identity().descriptor();
            edge.edge_surface = poisson_->guide_surface().descriptor();
            edge.edge_flags = edge_flags_.descriptor();
            edge.edge_layer = edge_mask_ == 0u ? 0u : 1u;
            ret << spatial_edge_classify_shader_(edge).dispatch(input.resolution);
            edge_mask_ |= 1u << input.layer_index;
        }
        // Illumination history rejects cross-surface taps correctly, but cannot
        // integrate jittered edge coverage or the albedo restored above. Average
        // stationary boundary radiance with decaying 1/N weights,
        // separately from (and without feeding back into) illumination history.
        // Motion uses bounded, validated coverage history at geometric edges;
        // explicit scene invalidation discards both kinds of history.
        if (input.layer_count == 1u) {
            if (!env_flag("VISION_SVGF_SKIP_RESOLVE")) ret << resolve(input);
            else layer_state_[0].history = 0u;
        }
    }
    layer_state_[input.layer_index].temporal_frame = params_.switch_ ? input.frame_index : InvalidUI32;
    return ret;
}

void SVGF::set_enabled(bool enabled) noexcept {
    if (params_.switch_ != enabled) {
        layer_state_ = {};
        edge_frame_ = InvalidUI32; edge_mask_ = 0u;
    }
    params_.switch_ = enabled;
}

bool SVGF::enabled() noexcept {
    return params_.switch_;
}

void SVGF::update_resolution(uint2 resolution) noexcept {
    if (params_.coverage_only_) {
        prepare_resolve(resolution.x * resolution.y);
        set_stable_planes_enabled(pipeline()->renderer().integrator()->stable_planes_enabled());
        return;
    }
    uint pixel_num = resolution.x * resolution.y;
    OC_INFO_FORMAT("SVGF::update_resolution input=({}, {}), pixel_num={}, framebuffer=({}, {}), pipeline_pixel_num={}, raytracing=({}, {})",
                   resolution.x, resolution.y, pixel_num,
                   frame_buffer().resolution().x, frame_buffer().resolution().y,
                   pipeline()->pixel_num(),
                   frame_buffer().raytracing_resolution().x, frame_buffer().raytracing_resolution().y);
    init_buffer_zero(device(), svgf_data.super(), pixel_num, "SVGF::svgf_data");
    svgf_data.register_self(0, pixel_num);
    init_buffer_zero(device(), svgf_data2.super(), pixel_num, "SVGF::svgf_data2");
    svgf_data2.register_self(0, pixel_num);
    poisson_->update_resolution(resolution);
    variance_estimator_->update_resolution(resolution);
    prepare_resolve(pixel_num);
    set_stable_planes_enabled(pipeline()->renderer().integrator()->stable_planes_enabled());
}

}// namespace vision::svgf

VS_MAKE_CLASS_CREATOR_HOTFIX_DIRECTORY(vision::svgf, SVGF, 1)
