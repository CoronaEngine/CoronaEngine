#include "filter.h"
#include "utils.h"

namespace vision::relax {
struct Reprojected {
    float4 diffuse{}, specular{}, diffuse_fast{}, specular_fast{}, normal_roughness{};
    float length{}, hit{}, footprint{}, bilinear_valid{}, bicubic{};
};
}
OC_STRUCT(vision::relax, Reprojected, diffuse, specular, diffuse_fast, specular_fast,
          normal_roughness, length, hit, footprint, bilinear_valid, bicubic) {};

namespace vision::relax {
namespace {
// Half-rate GI uses the unused diffuse distance to mark an unsupported
// specular lobe (-1) or both lobes (-2). A valid black sample has no tag.
// Even on a matching receiver a refracted path can change behind the glass.
Float gi_history_weight(const Bool &valid, const Float &tag, const Uint &flags) {
    Float weight = select((flags & Transmission) != 0u, .25f, 1.f);
    return select(valid && tag < 0.f, weight, 0.f);
}

Var<Reprojected> reproject(FilterView &p, const Var<Guide> &center, const Float2 &position,
                          const Float &expected_z, const Float &threshold, bool virtual_motion, bool shared, bool compact,
                          bool linear_fast = false) {
    // Repeated bilinear reprojection erodes detail on a moving surface.
    // Require the complete Catmull-Rom footprint before using negative weights.
    const bool bicubic = !shared || (compact && !virtual_motion);
    Var<Reprojected> result;
    $if(p.history_valid != 0u) {
        Int2 base = make_int2(floor(position - .5f));
        Float2 f = position - .5f - make_float2(base);
        Float4 wx, wy;
        if (bicubic) { wx = catrom_weights(f.x); wy = catrom_weights(f.y); }
        Var<Reprojected> linear, cubic;
        Float linear_sum = 0.f, cubic_sum = 0.f;
        Bool all_valid = bicubic;
        Float3 plane;
        Float plane_origin;
        if (compact && virtual_motion) {
            // Evaluate dot(Xprev - X, N) directly in the previous frustum.
            // Only depth and two pixel offsets change across the four taps.
            Float3 normal = center.normal_roughness.xyz();
            Float3 axis = make_float3(dot(normal, p.prev_ray_to_world[0].xyz()),
                                      -dot(normal, p.prev_ray_to_world[1].xyz()),
                                      dot(normal, p.prev_ray_to_world[2].xyz()));
            Float2 slope = axis.xy() * p.unproject;
            plane = make_float3(slope, dot(slope, make_float2(base) + .5f - .5f * make_float2(p.size)) + axis.z);
            plane_origin = dot(p.prev_camera.as_vec3() - center.position.xyz(), normal);
        }
        for (int y = -1; y <= 2; ++y) for (int x = -1; x <= 2; ++x) {
            if ((x == -1 || x == 2) && (y == -1 || y == 2)) continue;
            if (!bicubic && (x < 0 || x > 1 || y < 0 || y > 1)) continue;
            Int2 pixel = base + make_int2(x, y);
            Uint tap = pixel_index(pixel, p.size);
            Var<GeometryHistory> geometry;
            if (compact) {
                Uint4 a = field2d_view(p.prev_identity).read_at(tap);
                Float z = p.prev_spatial.read(pixel).depth();
                geometry.position = make_float4(z);
                geometry.normal_roughness = previous_normal_rgba(a.w);
                geometry.identity = unpack_identity(a);
            } else {
                auto prior = p.prev_guide.soa_view_var<GeometryHistory>();
                geometry = field2d_view(prior).read_at(tap);
            }
            // PrepareReSTIR writes zero depth for empty compact receivers.
            // Their identity and normal slots can still contain old data.
            Bool identity = (compact ? geometry.position.w > 0.f : geometry.identity.w == p.frame) &&
                            geometry.identity.x == center.identity.x &&
                            geometry.identity.y == center.identity.y && geometry.identity.z == center.identity.z;
            Float distance = abs(geometry.position.w - expected_z);
            if (virtual_motion) {
                distance = compact ? abs(geometry.position.w * (plane.z + plane.x * float(x) + plane.y * float(y)) + plane_origin)
                                   : abs(dot(geometry.position.xyz() - center.position.xyz(), center.normal_roughness.xyz()));
            }
            Bool valid = inside(pixel, p.size) && identity && distance <= threshold && dot(geometry.normal_roughness.xyz(), center.normal_roughness.xyz()) >= 0.f;
            Float b = (x == 0 ? 1.f - f.x : f.x) * (y == 0 ? 1.f - f.y : f.y);
            const bool central = x >= 0 && x <= 1 && y >= 0 && y <= 1;
            if (compact) {
                // Footprint validity includes zero-weight corners. Only fetch
                // their radiance when they actually contribute to interpolation.
                if (central) result.bilinear_valid += cast<float>(valid);
                if (bicubic) {
                    all_valid &= valid;
                    valid &= wx[x + 1] * wy[y + 1] != 0.f;
                } else valid &= b > 0.f;
            }
            $if(valid) {
                Var<PersistentHistory> history;
                if (shared) {
                    auto packed = p.prev_history.soa_view_var<PackedHistory>();
                    if (!virtual_motion) {
                        history.diffuse = decode_fp16(field2d_view(packed.diffuse).read_at(tap));
                        if (!linear_fast || central) history.diffuse_fast = decode_fp16(field2d_view(packed.diffuse_fast).read_at(tap));
                    }
                    history.specular = decode_fp16(field2d_view(packed.specular).read_at(tap));
                    if (!linear_fast || central) history.specular_fast = decode_fp16(field2d_view(packed.specular_fast).read_at(tap));
                    if (compact) history.length_hit = decode_history_meta(field2d_view(p.prev_meta).read_at(tap)).xz();
                    else history.length_hit = field2d_view(packed.length_hit).read_at(tap);
                } else {
                    auto storage = p.prev_history.aos_view_var<PersistentHistory>();
                    history = field2d_view(storage).read_at(tap);
                }
                if (bicubic) {
                    Float w = wx[x + 1] * wy[y + 1];
                    cubic.diffuse += history.diffuse * w; cubic.specular += history.specular * w;
                    if (!linear_fast) {
                        cubic.diffuse_fast += history.diffuse_fast * w;
                        cubic.specular_fast += history.specular_fast * w;
                    }
                    cubic_sum += w;
                }
                if (central) {
                    linear.diffuse += history.diffuse * b; linear.specular += history.specular * b;
                    linear.diffuse_fast += history.diffuse_fast * b; linear.specular_fast += history.specular_fast * b;
                    linear.normal_roughness += geometry.normal_roughness * b;
                    linear.length += history.length_hit.x * b; linear.hit += history.length_hit.y * b;
                    linear_sum += b;
                    if (!compact) result.bilinear_valid += 1.f;
                }
            };
            if (!compact) all_valid &= valid;
        }
        $if(linear_sum > .0001f) {
            result.bicubic = cast<float>(all_valid);
            result.footprint = select(all_valid, 1.f, linear_sum);
            Float denominator = max(select(all_valid, cubic_sum, linear_sum), .0001f);
            result.diffuse = max(select(all_valid, cubic.diffuse, linear.diffuse) / denominator, make_float4(0.f));
            result.specular = max(select(all_valid, cubic.specular, linear.specular) / denominator, make_float4(0.f));
            if (linear_fast) {
                result.diffuse_fast = max(linear.diffuse_fast / linear_sum, make_float4(0.f));
                result.specular_fast = max(linear.specular_fast / linear_sum, make_float4(0.f));
            } else {
                result.diffuse_fast = max(select(all_valid, cubic.diffuse_fast, linear.diffuse_fast) / denominator, make_float4(0.f));
                result.specular_fast = max(select(all_valid, cubic.specular_fast, linear.specular_fast) / denominator, make_float4(0.f));
            }
            result.normal_roughness = linear.normal_roughness / linear_sum;
            result.normal_roughness.xyz() = safe_normalize(result.normal_roughness.xyz());
            result.length = linear.length / linear_sum;
            result.hit = max(.001f, linear.hit / linear_sum);
        };
    };
    return result;
}

Float4 previous_normal(FilterView &p, const Float2 &position, bool compact) {
    Int2 base = make_int2(floor(position - .5f));
    Float2 f = position - .5f - make_float2(base);
    Float4 result = make_float4(0.f);
    $if(p.history_valid != 0u) {
        for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
            Float w = (x == 0 ? 1.f - f.x : f.x) * (y == 0 ? 1.f - f.y : f.y);
            Uint i = pixel_index(base + make_int2(x, y), p.size);
            if (compact) {
                Uint4 a = field2d_view(p.prev_identity).read_at(i);
                result += select(p.prev_spatial.read(base + make_int2(x, y)).has_depth(), previous_normal_rgba(a.w) * w, make_float4(0.f));
            } else {
                auto previous = p.prev_guide.soa_view_var<GeometryHistory>();
                Uint4 a = field2d_view(previous.identity).read_at(i);
                result += select(a.w == p.frame, field2d_view(previous.normal_roughness).read_at(i) * w, make_float4(0.f));
            }
        }
    };
    result.xyz() = safe_normalize(result.xyz());
    return result;
}

Float3 virtual_position_v2(const Var<Guide> &g, const Float &hit, const Float &curvature, const Float3 &view, const Float3 &camera, const Float3 &previous) {
    Float4 d = dominant_direction(g.normal_roughness.xyz(), view, g.normal_roughness.w);
    Float z = -dot(d.xyz(), g.normal_roughness.xyz()) * hit;
    Float denominator = 2.f * curvature * z - 1.f;
    denominator = select(abs(denominator) < 1e-6f, -1e-6f, denominator);
    Float magnification = abs(1.f / denominator);
    Float silhouette = length(g.position.xyz() - camera) * (1.f - abs(dot(g.normal_roughness.xyz(), view))) * max(curvature, 0.f);
    Float distance = hit * magnification / (1.f + silhouette);
    Float3 origin = lerp(saturate(distance / (hit + 1e-6f)) * d.w, previous, g.position.xyz());
    return origin - view * (distance * d.w);
}
}

static Shader<void(FilterParam)> compile_temporal_pass(Device &device, bool shared, bool compact = false, bool fixed_eye = false) {
    Kernel temporal = [shared, compact, fixed_eye](Var<FilterParam> args) {
        FilterView p{std::move(args)};
        ocarina::configure_block(32u, 2u);
        Uint idx = dispatch_id(); Int2 pixel = make_int2(dispatch_idx().xy());
        skip_empty_group(p);
        Bool missing = compact ? p.spatial.read(pixel).missing() : empty_plane(p, idx);
        $if(missing) { $return(); };
        auto g = load_geometry(p, idx, compact, pixel);
        Uint n = p.size.x * p.size.y;
        if (!shared) {
            g.depth_position = field2d_view(p.guide).read_at(n + idx);
            g.motion = field2d_view(p.guide).read_at(5u * n + idx).xy();
        } else {
            if (compact) {
                Uint mv = field2d_view(p.factors).read_at(3u * n + idx);
                g.motion = make_float2(f16tof32(mv & 65535u), f16tof32(mv >> 16u));
            } else g.motion = make_float2(field2d_view(p.guide).read_at(3u * n + idx).w, field2d_view(p.guide).read_at(4u * n + idx).w);
        }
        Var<TemporalData> data;
        Float4 out_d = make_float4(0.f), out_s = make_float4(0.f);
        Bool stationary = false;
        if (fixed_eye) {
            // A translation smaller than half a hardware bilinear phase maps to
            // the same texel. Check the receiver even when the camera is fixed.
            stationary = p.history_valid != 0u &&
                         all(abs(g.motion) < 1.f / 512.f) && abs(f16tof32(g.identity.w >> 16u)) <= 1e-6f * g.position.w;
            $if(stationary) {
                Uint4 a = field2d_view(p.prev_identity).read_at(idx);
                Float z = p.prev_spatial.read(pixel).depth();
                stationary = all(unpack_identity(a).xyz() == g.identity.xyz()) && z == g.position.w &&
                             dot(previous_normal_rgba(a.w).xyz(), g.normal_roughness.xyz()) >= 0.f;
                $if(stationary) {
                    auto h = p.prev_history.soa_view_var<PackedHistory>();
                    Float2 meta = decode_history_meta(field2d_view(p.prev_meta).read_at(idx)).xz();
                    Float age = min(min(meta.x + 1.f, 255.f), 1.f + max(p.settings.diffuse_history, p.settings.specular_history));
                    Float4 d = decode_fp16(field2d_view(p.noisy_d).read_at(idx)), s = decode_fp16(field2d_view(p.noisy_s).read_at(idx));
                    Float keep_s = gi_history_weight(p.half_resolution_gi != 0u, d.w, g.identity.w);
                    Float keep_d = select(d.w == -2.f, keep_s, 0.f);
                    Float ld = luminance(d.xyz()), ls = luminance(s.xyz());
                    Float ad = 1.f / min(age, 1.f + p.settings.diffuse_history);
                    Float af = 1.f / min(age, 1.f + p.settings.diffuse_fast_history);
                    Float aslow = 1.f / (1.f + min(age, p.settings.specular_history));
                    Float afast = max(aslow, 1.f / (1.f + min(age, p.settings.specular_fast_history)));
                    ad *= 1.f - keep_d;
                    af *= 1.f - keep_d;
                    aslow *= 1.f - keep_s;
                    out_d = lerp(ad, decode_fp16(field2d_view(h.diffuse).read_at(idx)), make_float4(d.xyz(), ld * ld));
                    out_s = lerp(aslow, decode_fp16(field2d_view(h.specular).read_at(idx)), make_float4(s.xyz(), ls * ls));
                    data.diffuse_fast = make_float4(lerp(af, decode_fp16(field2d_view(h.diffuse_fast).read_at(idx)).xyz(), d.xyz()), 0.f);
                    Float hit = 1e10f;
                    for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
                        Uint tap = pixel_index(pixel + make_int2(x, y), p.size);
                        Float distance = f16tof32(field2d_view(p.noisy_s).read_at(tap).y >> 16u);
                        hit = min(hit, select(distance > 0.f && p.spatial.read(pixel + make_int2(x, y)).has_depth(), distance, 1e10f));
                    }
                    // With coincident projections the slow colors are identical.
                    // A changed hit distance still shortens the responsive history.
                    Float roughness = g.normal_roughness.w;
                    Float smc = spec_magic(roughness);
                    Float prior = max(.001f, meta.y);
                    Float3 normal = g.normal_roughness.xyz();
                    Float3 edge = make_float3(0.f), neighbor_normal = make_float3(0.f);
                    Float3 incident = g.position.xyz() - p.camera.as_vec3();
                    for (int axis = 0; axis < 2; ++axis) {
                        Int2 pos = min(pixel + (axis == 0 ? make_int2(1, 0) : make_int2(0, 1)), make_int2(p.size) - 1);
                        auto neighbor = p.spatial.read(pos);
                        Float3 ray = ray_position(p, pos, 1.f).xyz() - p.camera.as_vec3();
                        Float denom = dot(normal, ray);
                        Float3 adjacent = neighbor.normal_roughness().xyz();
                        neighbor_normal += select(neighbor.has_depth(), adjacent, normal);
                        edge += select(abs(denom) > 1e-6f, ray * (dot(incident, normal) / denom), incident);
                    }
                    edge = .5f * edge - incident;
                    Float curvature = dot(safe_normalize(neighbor_normal) - normal, edge) / max(dot(edge, edge), 1e-10f);
                    Float h1 = thin_lens(lerp(smc, s.w, prior), curvature);
                    Float h2 = thin_lens(prior, curvature);
                    Float reset = (1.f - smc) * saturate(20.f * (1.f - smc) * abs(h1 - h2) /
                                                       max(g.position.w + max(h1, h2), 1e-6f));
                    Float responsive = (1.f - keep_s) * max(afast, reset);
                    data.specular_fast = make_float4(lerp(responsive, decode_fp16(field2d_view(h.specular_fast).read_at(idx)).xyz(), s.xyz()),
                                                     select(hit == 1e10f, 0.f, hit));
                    data.meta = make_float4(age, 1.f, lerp(select(keep_s > 0.f, 0.f, max(max(aslow, reset), .1f)), prior, s.w), 0.f);
                };
            };
        }
        $if(!stationary && valid_guide(g)) {
            Float3 camera = p.camera.as_vec3(), previous_camera = p.prev_camera.as_vec3();
            Float3 view = safe_normalize(camera - g.position.xyz());

            Float3 normal = g.normal_roughness.xyz();
            Float nov = abs(dot(normal, view));
            Float2 current_pixel = make_float2(pixel) + .5f, previous_pixel = current_pixel - g.motion;
            Float3 delta = camera - previous_camera;
            // The receiver can slide behind glass independently of the camera.
            // Recover its previous anchor from the full screen-space motion.
            Float expected_z = !shared ? abs((p.prev_world_to_view * make_float4(g.depth_position.xyz(), 1.f)).z)
                                       : g.position.w + ocarina::f16tof32(g.identity.w >> 16u);
            Float3 previous = g.position.xyz();
            if (compact) {
                Float2 ray = (previous_pixel - .5f * make_float2(p.size)) * p.unproject;
                previous = previous_camera + (p.prev_ray_to_world * make_float4(ray.x, -ray.y, 1.f, 0.f)).xyz() * expected_z;
            }
            Float3 previous_view = safe_normalize(previous_camera - previous);
            Float2 translation_motion = previous_pixel - project_pixel(p.prev_world_to_raster, previous - delta);
            Float parallax1 = length(translation_motion);
            Float parallax2 = length(project_pixel(p.world_to_raster, previous + delta) - current_pixel);
            Float parallax = max(parallax1, parallax2);
            Float min_parallax = min(parallax1, parallax2);
            Float pixel_size = p.unproject * g.position.w;
            Float slope = 1.f / lerp(saturate(parallax / 30.f), lerp(nov, .05f, 1.f), 1.f);
            Float threshold = saturate(p.disocclusion_threshold * slope) * pixel_size * cast<float>(min(p.size.x, p.size.y));
            // Keep the full footprint for the displayed signal. On translation,
            // the responsive estimate used for clamping only needs the four
            // depth-validated central taps.
            auto surface = reproject(p, g, previous_pixel, expected_z, max(threshold - 1e-6f, 0.f),
                                     false, shared, compact, compact && !fixed_eye);

            Float3 averaged_normal = make_float3(0.f);
            Float min_hit = 1e10f;
            for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
                Uint tap = pixel_index(pixel + make_int2(x, y), p.size);
                SpatialSample guide;
                if (compact) guide = p.spatial.read(pixel + make_int2(x, y));
                Bool valid = compact ? guide.has_depth() : !empty_plane(p, tap);
                Float4 nr = compact ? guide.normal_roughness() : field2d_view(p.normals).read_at(tap);
                averaged_normal += select(valid, nr.xyz(), normal) / 9.f;
                Float h = (compact ? decode_fp16(field2d_view(p.noisy_s).read_at(tap)) : field2d_view(p.prepass_specular).read_at(tap)).w;
                min_hit = min(min_hit, select(valid && h > 0.f, h, 1e10f));
            }
            Float hit = select(min_hit == 1e10f, 0.f, min_hit);
            Float roughness = saturate(g.normal_roughness.w);
            Float norm2 = saturate(dot(averaged_normal, averaged_normal));
            Float variance = (1.f - norm2) / max(1e-6f, sqrt(norm2) * (3.f - norm2));
            Float modified_roughness = sqrt(saturate(roughness * roughness + variance));

            Float footprint = surface.footprint;
            Float size_quality = (abs(dot(normal, previous_view)) + .001f) / (nov + .001f);
            size_quality *= size_quality; size_quality *= size_quality;
            footprint *= lerp(saturate(size_quality), .1f, 1.f);
            Float history_length = min(surface.length + 1.f, 255.f);
            Float specular_limit = history_length;
            Float age_support = footprint;
            if (compact) {
                // A sparse continuation has no stable receiver beyond the last
                // interface. Keep its age with one quarter of a bilinear footprint
                // on the same branch. Never restore a rejected history tap.
                constexpr uint suffix = Transmission | TruncatedSuffix;
                age_support = select((g.identity.w & suffix) == suffix, saturate(4.f * footprint), footprint);
            }
            history_length = max(1.f, history_length * sqrt(age_support));
            history_length = min(history_length, 1.f + max(p.settings.diffuse_history, p.settings.specular_history));
            history_length = select(p.history_valid == 0u, 1.f, history_length);
            if (compact) {
                // A matching plane can still carry different radiance as the
                // eye translates. Fade to a short history over one pixel of
                // parallax. Do not trigger HistoryFix just because we moved.
                Float responsive = max(p.settings.diffuse_fast_history, p.settings.specular_fast_history);
                Float limit = max(p.settings.history_fix_frames + 2.f, .5f * responsive + 1.f);
                // Give a nearby transmitted receiver up to one additional
                // fast-history interval, fading it out as parallax grows.
                limit = select((g.identity.w & Transmission) != 0u && g.identity.z != 1u,
                               limit + responsive * saturate(1.f - parallax / 5.f), limit);
                // Half-rate GI shares one draw across a 2x2 footprint. Preserve
                // accumulated observations on a continuous primary surface only
                // when the whole Catmull-Rom footprint passed reprojection.
                // Glossy reflections still need the original parallax response.
                specular_limit = lerp(saturate(1.f - parallax), limit, history_length);
                Bool opaque = (g.identity.w & (Transmission | SplitResidual | TruncatedSuffix)) == 0u && g.identity.z == 1u;
                Bool reliable = p.half_resolution_gi != 0u && opaque && surface.bicubic != 0.f &&
                                dot(normal, surface.normal_roughness.xyz()) > .98f;
                specular_limit = select(reliable && roughness > .65f, history_length, specular_limit);
                limit = select(reliable, history_length, limit);
                history_length = min(history_length, lerp(saturate(1.f - parallax), limit, history_length));
            }

            Float4 noisy_d = compact ? decode_fp16(field2d_view(p.noisy_d).read_at(idx)) : field2d_view(p.prepass_diffuse).read_at(idx);
            Float4 noisy_s = compact ? decode_fp16(field2d_view(p.noisy_s).read_at(idx)) : field2d_view(p.prepass_specular).read_at(idx);
            if (shared && !compact) {
                // Gather sparse residuals before updating moments. Keep center hit
                // distances for virtual reprojection and never cross a split boundary.
                constexpr uint gather_flags = SplitResidual | TruncatedSuffix | Transmission;
                Uint residual = g.identity.w & gather_flags;
                $if(residual != 0u) {
                    // Use short taps for refracted detail, wider support only for
                    // the sparse remainder of a split or glossy primary.
                    Bool deep = (residual & TruncatedSuffix) != 0u;
                    Bool split = (residual & SplitResidual) != 0u;
                    Bool glossy = !split && g.identity.z == 1u;
                    // A broad fixed kernel softens edges visible through rough
                    // glass. Drive the footprint from the reprojected second moment.
                    Float mean = luminance(surface.specular.xyz());
                    Float variance = max(0.f, surface.specular.w - mean * mean);
                    Float noise = saturate(.25f * variance / max(mean * mean, 1e-5f));
                    Float radius = select(split, 1.5f, 1.f);
                    // Stagger adjacent footprints by half a sector.
                    Float2 axis = p.rotator.xz();
                    $if(((pixel.x ^ pixel.y) & 1) != 0) {
                        axis = axis * .92387953f + make_float2(-axis.y, axis.x) * .38268343f;
                    };
                    Float2 perpendicular = make_float2(-axis.y, axis.x);
                    Float weights = 1.f;
                    Float3 d = noisy_d.xyz(), s = noisy_s.xyz();
                    Int extent = select(deep, 1, 2);
                    $if(glossy) {
                        extent = select(history_length < 4.f, 2, 1 + cast<int>(round(3.f * noise)));
                    };
                    // A rotated cross at the outside of the footprint and
                    // four inner diagonal taps. Keep the center weight fixed.
                    $for(Int k = 0; k < 8; ++k) {
                        Int j = k + cast<int>(k >= 4);
                        Float2 offset = axis * cast<float>(j % 3 - 1) + perpendicular * cast<float>(j / 3 - 1);
                        Int ring = select((j & 1) != 0, extent, 1);
                        offset *= radius * cast<float>(ring);
                        Int2 pos = pixel + make_int2(round(offset));
                        $if(!inside(pos, p.size)) { $continue; };
                        Uint tap = pixel_index(pos, p.size);
                        auto neighbor = load_geometry(p, tap, compact);
                        $if(spatial_compatible(g, neighbor) && neighbor.identity.x == g.identity.x &&
                            (neighbor.identity.w & gather_flags) == residual) {
                            Float w = plane_weight(g, neighbor, p.settings.depth_threshold) *
                                      saturate(20.f * (dot(normal, neighbor.normal_roughness.xyz()) - .95f));
                            // Curved interfaces may have no coplanar neighbors.
                            // Keep a weak contribution from adjacent faces only.
                            Float similarity = saturate(dot(normal, neighbor.normal_roughness.xyz()));
                            $if(deep) {
                                w = max(w, .4f * similarity);
                            } $else {
                                // Avoid unfiltered singletons along curved glass.
                                $if(ring == 1 && (residual & Transmission) != 0u) {
                                    w = max(w, .65f * saturate((similarity - .65f) / .35f));
                                };
                            };
                            $if(glossy && history_length > 4.f && length(g.motion) < .25f) {
                                // Previous illumination distinguishes features behind
                                // a continuous front surface even on zero-energy draws.
                                auto storage = p.prev_guide.soa_view_var<GeometryHistory>();
                                auto previous = field2d_view(storage).read_at(tap);
                                if (compact) previous.identity = unpack_identity(previous.identity);
                                $if((compact ? previous.position.w > 0.f : previous.identity.w == p.frame) && previous.identity.x == g.identity.x &&
                                    previous.identity.y == g.identity.y && previous.identity.z == g.identity.z) {
                                    auto old = p.prev_history.soa_view_var<PackedHistory>();
                                    Float other = luminance(decode_fp16(field2d_view(old.specular).read_at(tap)).xyz());
                                    w *= nonexp_weight(4.f * (other - mean) / max(.01f, other + mean));
                                };
                            };
                            d += (compact ? decode_fp16(field2d_view(p.noisy_d).read_at(tap)) : field2d_view(p.prepass_diffuse).read_at(tap)).xyz() * w;
                            s += (compact ? decode_fp16(field2d_view(p.noisy_s).read_at(tap)) : field2d_view(p.prepass_specular).read_at(tap)).xyz() * w;
                            weights += w;
                        };
                    };
                    // Longer histories can resolve the transmitted image at
                    // the center instead of repeatedly blurring the same edges.
                    Float detail = select(deep, .15f * saturate((history_length - 4.f) / 20.f), 0.f);
                    $if(p.settings.diffuse_prepass == 0.f) { noisy_d.xyz() = lerp(detail, d / weights, noisy_d.xyz()); };
                    $if(p.settings.specular_prepass == 0.f) { noisy_s.xyz() = lerp(detail, s / weights, noisy_s.xyz()); };
                };
                // A single outlying path must not seed a persistent highlight.
                // Only trust mature, fully reprojected history on stable glass.
                $if((g.identity.w & Transmission) != 0u && history_length > 8.f &&
                    (g.identity.z != 1u || (g.identity.w & SplitResidual) != 0u) &&
                    footprint > .99f && length(g.motion) < .25f && (g.identity.w & TruncatedSuffix) == 0u) {
                    auto limit_peak = [](Float4 &sample, const Float4 &history) {
                        Float mean = luminance(history.xyz());
                        Float l = luminance(sample.xyz());
                        Float bound = 8.f * mean + 2.f * sqrt(max(0.f, history.w - mean * mean));
                        $if(mean > .01f && l > bound) { sample.xyz() *= bound / l; };
                    };
                    limit_peak(noisy_d, surface.diffuse);
                    limit_peak(noisy_s, surface.specular);
                };
            }
            if (compact) {
                // A new caustic path should not dominate the first two moments
                // after reprojection. Leave established bright paths headroom.
                $if((g.identity.w & Transmission) != 0u) {
                    Bool truncated = (g.identity.w & TruncatedSuffix) != 0u;
                    auto limit_peak = [&](Float4 &sample, const Float4 &history) {
                        // At the last ideal interface the remaining path is a
                        // sparse PT sample. Limit impulses over a dark history,
                        // leaving the original range for persistent highlights.
                        Float mean = luminance(history.xyz());
                        Float cap = select(truncated, min(12.f, 2.f + 128.f * mean), 12.f);
                        Float bound = max(cap, 2.f * mean);
                        sample.xyz() *= bound / max(bound, luminance(sample.xyz()));
                    };
                    limit_peak(noisy_d, surface.diffuse);
                    limit_peak(noisy_s, surface.specular);
                };
                Bool valid = p.half_resolution_gi != 0u && p.history_valid != 0u && surface.footprint > .25f;
                Float keep_s = gi_history_weight(valid, noisy_d.w, g.identity.w);
                Float keep_d = select(noisy_d.w == -2.f, keep_s, 0.f);
                noisy_d.xyz() = lerp(keep_d, noisy_d.xyz(), surface.diffuse.xyz());
                noisy_s = lerp(keep_s, noisy_s, make_float4(surface.specular.xyz(), surface.hit));
            }
            Float ld = luminance(noisy_d.xyz()), ls = luminance(noisy_s.xyz());
            Float alpha_d = max(1.f / (1.f + p.settings.diffuse_history), 1.f / history_length);
            Float alpha_df = max(1.f / (1.f + p.settings.diffuse_fast_history), 1.f / history_length);
            alpha_d = select(surface.footprint > 0.f, alpha_d, 1.f);
            alpha_df = select(surface.footprint > 0.f, alpha_df, 1.f);
            out_d = lerp(alpha_d, surface.diffuse, make_float4(noisy_d.xyz(), ld * ld));
            data.diffuse_fast = make_float4(lerp(alpha_df, surface.diffuse_fast.xyz(), noisy_d.xyz()), 0.f);

            Float4 dominant = dominant_direction(normal, view, modified_roughness);
            Var<Reprojected> virtual_history;
            Float curvature = 0.f, amount = 0.f, confidence_v = 0.f, hit_confidence = 0.f;
            Float lobe_angle = max(atan(legacy_lobe_tan(modified_roughness, .75f)), 1.5f / 255.f);
            Bool use_virtual = dominant.w > 0.f;
            // The prefix already unfolded the transmitted path. A second
            // reflection-only projection tracks a different receiver.
            if (compact) use_virtual &= (g.identity.w & Transmission) == 0u;
            $if(use_virtual) {
                // Curvature along camera-translation parallax; tangent-plane intersections
                // avoid turning depth discontinuities into curvature.
                Float2 motion_direction = translation_motion / max(parallax1, 1.f / 256.f);
                Float2 axis_weights = abs(motion_direction) + 1.f / 256.f;
                axis_weights /= axis_weights.x + axis_weights.y;
                Float3 x_edge = make_float3(0.f), n_edge = make_float3(0.f);
                for (int axis = 0; axis < 2; ++axis) {
                    Int2 pos = min(pixel + (axis == 0 ? make_int2(1, 0) : make_int2(0, 1)), make_int2(p.size) - 1);
                    auto neighbor = load_geometry(p, pixel_index(pos, p.size), compact, pos);
                    $if(!valid_guide(neighbor)) {
                        neighbor.position = g.position;
                        neighbor.normal_roughness = g.normal_roughness;
                    };
                    Float3 ray = safe_normalize(neighbor.position.xyz() - camera);
                    Float denominator = dot(normal, ray);
                    Float3 tangent = g.position.xyz();
                    $if(abs(denominator) > 1e-6f) {
                        tangent = camera + ray * (dot(g.position.xyz() - camera, normal) / denominator);
                    };
                    Float w = axis == 0 ? axis_weights.x : axis_weights.y;
                    x_edge += tangent * w; n_edge += neighbor.normal_roughness.xyz() * w;
                }
                // Same high-parallax flattening rule, using current cached world guides.
                Float phase = denoiser::dither_phase(make_uint2(pixel), p.frame);
                Float high_length = min_parallax * (1.f + p.framerate_scale * phase);
                Int2 high_pixel = make_int2(floor(current_pixel + high_length * motion_direction));
                $if(high_length > 1.f && inside(high_pixel, p.size)) {
                    auto high = load_geometry(p, pixel_index(high_pixel, p.size), compact, high_pixel);
                    $if(spatial_compatible(g, high) && abs(high.position.w - g.position.w) / max(high.position.w, g.position.w) < .1f) {
                        n_edge = high.normal_roughness.xyz(); x_edge = high.position.xyz();
                    };
                };
                Float3 edge = x_edge - g.position.xyz();
                curvature = dot(safe_normalize(n_edge) - normal, edge) / max(dot(edge, edge), 1e-10f);
                Float focused = thin_lens(hit, curvature);
                Float2 virtual_pixel = project_pixel(p.prev_world_to_raster, previous - view * focused);
                Float2 uv_delta = virtual_pixel - previous_pixel;
                Float uv_length = length(uv_delta);
                // Below 1/256 pixel, reuse a fully validated surface footprint.
                // Retain the separate virtual search at disocclusions.
                constexpr float coincident_motion = 1.f / 256.f;
                auto gather = [&] {
                    virtual_history = reproject(p, g, virtual_pixel, expected_z,
                        max(p.disocclusion_threshold * g.position.w - 1e-6f, 0.f), true, shared, compact);
                };
                if (compact) {
                    $if(uv_length < coincident_motion && surface.bilinear_valid == 4.f) {
                        virtual_history = surface;
                    } $else { gather(); };
                } else gather();
                amount = select(virtual_history.bilinear_valid == 4.f, dominant.w, 0.f);
                amount *= cast<float>(dot(virtual_history.normal_roughness.xyz(), averaged_normal) > 0.f);
                Float curvature_angle = atan(abs(curvature * pixel_size) * max(uv_length / max(nov, .01f), 1.f));
                Float normal_weight = encoding_normal_weight(normal, virtual_history.normal_roughness.xyz(), lobe_angle,
                                                              curvature_angle, 1.5f / 255.f, true);
                amount *= lerp(normal_weight, 1.f - saturate(uv_length), 1.f);
                Float m = roughness * roughness;
                Float rough_norm = lerp(lerp(p.settings.roughness_fraction, m * m, m), .01f, 1.f);
                Float rough_weight = nonexp_weight((virtual_history.normal_roughness.w * virtual_history.normal_roughness.w - m) / rough_norm);
                rough_weight = lerp(rough_weight, 1.f - saturate(uv_length), 1.f);
                amount *= rough_weight;
                confidence_v = .9f * rough_weight + .1f;
                Float2 back_step = uv_delta / max(uv_length, 1e-6f) * (saturate(uv_length / .1f) + uv_length * .5f);
                Float back_normals = 1.f, back_roughness = 1.f;
                $if(amount > 0.f && uv_length > (compact ? coincident_motion : -1.f)) {
                    for (int back = 1; back <= 2; ++back) {
                        Float2 back_pixel = virtual_pixel + back_step * float(back);
                        Float4 bn = previous_normal(p, back_pixel, compact);
                        Float w = encoding_normal_weight(virtual_history.normal_roughness.xyz(), bn.xyz(), lobe_angle,
                                                         curvature_angle * float(back + 1), 1.5f / 255.f, true);
                        back_normals *= select(inside(make_int2(floor(back_pixel)), p.size), w, 1.f);
                        back_roughness *= nonexp_weight((bn.w * bn.w - m) / rough_norm);
                    }
                };
                amount *= .33f + .67f * back_normals;
                confidence_v *= .33f + .67f * back_normals;
                amount *= .9f * back_roughness + .1f;

                Float smc = spec_magic(modified_roughness);
                Float reference_hit = lerp(smc, noisy_s.w, surface.hit);
                Float hit1 = thin_lens(reference_hit, curvature), hit2 = thin_lens(virtual_history.hit, curvature);
                hit_confidence = 1.f - saturate(lerp(smc, 20.f, 0.f) * abs(hit1 - hit2) /
                                                     max(g.position.w + max(hit1, hit2), 1e-6f));
                hit_confidence = lerp(smc, hit_confidence, 1.f);
                Float3 virtual_world = virtual_position_v2(g, hit, curvature, view, camera, previous);
                Float previous_tracking = virtual_history.specular_fast.w;
                Float3 test_world = virtual_position_v2(g, previous_tracking, curvature, view, camera, previous);
                Float lobe_radius = max(legacy_lobe_tan(roughness, .6f), .5f / cast<float>(p.size.x));
                lobe_radius *= min(hit, previous_tracking) /
                               max(p.unproject * max(length(virtual_world - camera), length(test_world - camera)), 1e-6f);
                Float delta_parallax = length(project_pixel(p.prev_world_to_raster, test_world) - virtual_pixel);
                hit_confidence *= smooth01(1.f - delta_parallax / (lobe_radius + .25f));
            };
            Float confidence_s = cast<float>(surface.footprint > 0.f) *
                                 encoding_normal_weight(view, previous_view, lobe_angle * nov / p.framerate_scale, 0.f, 0.f, false);
            Float frames = min(p.settings.specular_history, min(history_length, specular_limit));
            Float fast_frames = min(p.settings.specular_fast_history, min(history_length, specular_limit));
            Float alpha_s = max(1.f - confidence_s, 1.f / (1.f + frames));
            Float alpha_sf = max(alpha_s, 1.f / (1.f + fast_frames));
            Float alpha_v = max(1.f - confidence_v, 1.f / (1.f + frames));
            Float alpha_vf = max(1.f - confidence_v * hit_confidence, 1.f / (1.f + fast_frames));
            Float alpha_vh = max(1.f - confidence_v * hit_confidence, 1.f / (1.f + frames));
            amount *= saturate(confidence_v / (confidence_s + 1e-6f));
            Float4 noisy_moment = make_float4(noisy_s.xyz(), ls * ls);
            Float4 accumulated_s = lerp(alpha_s, surface.specular, noisy_moment);
            Float4 accumulated_v = lerp(alpha_v, virtual_history.specular, noisy_moment);
            out_s = lerp(amount, accumulated_s, accumulated_v);
            Float3 fast_s = lerp(alpha_sf, surface.specular_fast.xyz(), noisy_s.xyz());
            Float3 fast_v = lerp(alpha_vf, virtual_history.specular_fast.xyz(), noisy_s.xyz());
            data.specular_fast = make_float4(lerp(amount, fast_s, fast_v), hit);
            Float tracking_s = lerp(max(alpha_s, .1f), surface.hit, noisy_s.w);
            Float tracking_v = lerp(max(alpha_vh, .1f), virtual_history.hit, noisy_s.w);
            Float confidence = lerp(amount, confidence_s, confidence_v);
            $if(out_s.w == 0.f) { out_s.w = p.settings.specular_variance_boost * (1.f - confidence); };
            if (shared) {
                history_length = round(history_length);
                confidence = round(saturate(confidence) * 255.f) / 255.f;
            }
            data.meta = make_float4(history_length, confidence, lerp(amount, tracking_s, tracking_v), curvature);
        };
        if (compact) {
            // The upper half of the prepass allocation holds the slow signal.
            field2d_view(p.noisy_d).write_at(n + idx, encode_fp16(clamp(out_d, 0.f, 65504.f)));
            field2d_view(p.noisy_s).write_at(n + idx, encode_fp16(clamp(out_s, 0.f, 65504.f)));
        } else {
            field2d_view(p.dst_diffuse).write_at(idx, out_d); field2d_view(p.dst_specular).write_at(idx, out_s);
        }
        if (!shared) {
            field2d_view(p.history).write_at(idx, data);
        } else {
            if (compact) {
                field2d_view(p.fast_d).write_at(idx, encode_fp16(clamp(data.diffuse_fast, 0.f, 65504.f)));
                field2d_view(p.fast_s).write_at(idx, encode_fp16(clamp(data.specular_fast, 0.f, 65504.f)));
            } else {
                field2d_view(p.src_diffuse).write_at(idx, data.diffuse_fast);
                field2d_view(p.src_specular).write_at(idx, data.specular_fast);
            }
            // The shared path has no separate depth anchor. Reuse that column after reprojection.
            if (compact) {
                // Match NRD's R8 history and confidence and R16F tracking distance.
                Uint bits = cast<uint>(data.meta.x) | (cast<uint>(round(data.meta.y * 255.f)) << 8u);
                field2d_view(p.compact_meta).write_at(idx, bits | (f32tof16(clamp(data.meta.z, 0.f, 65504.f)) << 16u));
            } else field2d_view(p.guide).write_at(n + idx, data.meta);
        }
    };
    return device.compile(temporal, !shared ? "RELAX-TemporalAccumulation" : "RELAX-TemporalShared");
}

void Filter::compile_temporal(Device &device) {
    temporal_ = compile_temporal_pass(device, false);
    temporal_linear_ = compile_temporal_pass(device, true);
    temporal_compact_ = compile_temporal_pass(device, true, true, true);
    temporal_moving_ = compile_temporal_pass(device, true, true);
}
}
