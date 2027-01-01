#include "filter.h"
#include "utils.h"

namespace vision::relax {
static Shader<void(FilterParam)> compile_fix(Device &device, bool compact) {
    Kernel fix = [compact](Var<FilterParam> args) {
        FilterView p{std::move(args)};
        ocarina::configure_block(16u, 4u);
        Uint idx = dispatch_id(); Int2 pixel = make_int2(dispatch_idx().xy());
        skip_empty_group(p);
        Float4 meta = compact ? compact_history_meta(p, idx) : history_meta(p, idx);
        Float4 d, s;
        $if(p.shared_planes != 0u) {
            $if(p.settings.history_fix_frames <= 0.f || meta.x > p.settings.history_fix_frames + 1.f) { $return(); };
        } $else {
            if (!compact) {
                auto data = field2d_view(p.history).read_at(idx);
                d = data.diffuse_fast; s = data.specular_fast;
            }
        };
        Bool missing = compact ? p.spatial.read(pixel).missing() : empty_plane(p, idx);
        $if(missing) { $return(); };
        auto geometry_at = [&](const Uint &i, const Int2 &pos) {
            return compact ? spatial_guide(p, pos) : load_geometry(p, i);
        };
        auto read = [&](bool spec, const Uint &i) {
            if (compact) return decode_fp16(field2d_view(spec ? p.noisy_s : p.noisy_d).read_at(p.size.x * p.size.y + i));
            return field2d_view(spec ? p.src_specular : p.src_diffuse).read_at(i);
        };
        auto center = geometry_at(idx, pixel);
        $if(valid_guide(center) && p.settings.history_fix_frames > 0.f && meta.x <= p.settings.history_fix_frames + 1.f) {
            d = read(false, idx); s = read(true, idx);
            Float wd = 1.f, ws = 1.f;
            Float3 eye = compact ? make_float3(0.f) : p.camera.as_vec3();
            Float3 plane_normal = center.normal_roughness.xyz();
            if (compact) { plane_normal = (p.world_to_ray * make_float4(plane_normal, 0.f)).xyz(); };
            Float3 view = safe_normalize(eye - center.position.xyz());
            Float2 normal_params = atrous_normal_params(center.normal_roughness.w, 5.f, 1.f, 0.f,
                                                       p.settings.lobe_fraction, p.settings.specular_lobe_slack);
            constexpr int radius = 2;
            Int stride = cast<int>(floor(p.settings.history_fix_stride / (1.f + meta.x) + .5f));
            if (compact) {
                // New screen borders lack reprojected history. Space the same taps in
                // GI cells there, keeping the finer footprint at interior silhouettes.
                Int2 edge = min(pixel, make_int2(p.size) - 1 - pixel);
                Int reach = cast<int>(2.f * radius * p.settings.history_fix_stride);
                Bool half_rate_matte = p.half_resolution_gi != 0u && center.normal_roughness.w > .98f;
                stride = select(half_rate_matte && min(edge.x, edge.y) < reach, 2 * stride, stride);
            }
            $for(Int y = -radius; y <= radius; ++y) {
                $for(Int x = -radius; x <= radius; ++x) {
                    Int2 pixel_tap = pixel + make_int2(x, y) * stride;
                    $if((x != 0 || y != 0) && inside(pixel_tap, p.size)) {
                        Uint tap = pixel_index(pixel_tap, p.size); auto g = geometry_at(tap, pixel_tap);
                        Bool valid = compact ? g.position.w > 0.f : (spatial_compatible(center, g) || (p.shared_planes != 0u && g.position.w > 0.f));
                        $if(valid) {
                            Float distance = abs(dot(g.position.xyz() - center.position.xyz(), plane_normal));
                            Float geometry = cast<float>(distance < p.settings.depth_threshold * center.position.w);
                            Float w = geometry * pow(max(.01f, dot(center.normal_roughness.xyz(), g.normal_roughness.xyz())),
                                                     max(p.settings.history_fix_normal_power, .01f));
                            Float3 sample_view = safe_normalize(eye - g.position.xyz() +
                                                               p.settings.roughness_relaxation * (eye - center.position.xyz()));
                            Float v = geometry * atrous_specular_normal(normal_params, center.normal_roughness.xyz(),
                                                                        g.normal_roughness.xyz(), view, sample_view);
                            $if(w > 1e-4f) { d += read(false, tap) * w; wd += w; };
                            $if(v > 1e-4f) { s += read(true, tap) * v; ws += v; };
                        };
                    };
                };
            };
            d /= wd; s /= ws;
        };
        write_signal(compact, p.dst_diffuse, p.fast_d, idx, d);
        write_signal(compact, p.dst_specular, p.fast_s, idx, s);
    };
    return device.compile(fix, "RELAX-HistoryFix");
}

void Filter::compile_history_fix(Device &device) {
    fix_ = compile_fix(device, false);
    compact_fix_ = compile_fix(device, true);
}
}
