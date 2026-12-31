#include "filter.h"
#include "utils.h"

namespace vision::relax {
namespace {
Float2 offset_random(const Uint2 &pixel, const Uint &frame) {
    // Match MathLib Rng::Hash, including its Morton pixel order and
    // mantissa conversion, so the large strides visit the same neighbors.
    auto hash = [](const Uint &value) {
        Uint a = (value ^ (value >> 16u)) * 0x7feb352du;
        Uint b = (a ^ (a >> 15u)) * 0x846ca68bu;
        return b ^ (b >> 16u);
    };
    Uint2 v = pixel & 0xffffu;
    v = (v | (v << 8u)) & 0x00ff00ffu;
    v = (v | (v << 4u)) & 0x0f0f0f0fu;
    v = (v | (v << 2u)) & 0x33333333u;
    v = (v | (v << 1u)) & 0x55555555u;
    Uint seed = hash(frame + 0x035f9f29u);
    Uint state = seed ^ (hash(v.x | (v.y << 1u)) + 0x9e3779b9u + (seed << 6u) + (seed >> 2u));
    Uint x = hash(state), y = hash(x);
    return 2.f - as<float2>((make_uint2(x, y) >> 9u) | 0x3f800000u);
}
}

void Filter::compile_atrous(Device &device) {
    auto compile = [&](bool first, bool last, bool compact = false) {
        Kernel kernel = [first, last, compact](Var<FilterParam> args) {
            FilterView p{std::move(args)};
            ocarina::configure_block(16u, last ? 8u : 4u);
            Uint idx = dispatch_id(); Int2 pixel = make_int2(dispatch_idx().xy());
            if (first && !compact) {
                // Clear all missing stamps on reset, including after a frame counter restart.
                $if(p.history_valid != 0u) { skip_empty_group(p); };
            } else skip_empty_group(p);
            Bool missing = compact ? p.spatial.read(pixel).depth() <= 0.f : empty_plane(p, idx);
            $if(missing) {
                if (first && !compact) {
                    $if(p.history_valid == 0u) {
                        auto storage = p.prev_guide.soa_view_var<GeometryHistory>();
                        field2d_view(storage.identity).write_at(idx, make_uint4(0u));
                    };
                }
                if (last) {
                    Bool present = compact ? p.spatial.read(pixel).miss_present() : field2d_view(p.positions).read_at(idx).x != 0.f;
                    $if(p.compose != 0u && present) {
                        Float3 raw = field2d_view(p.raw_diffuse).read_at(idx).xyz() + field2d_view(p.raw_specular).read_at(idx).xyz();
                        field2d_view(p.composite).write_at(idx, make_float4(field2d_view(p.base_radiance).read_at(idx).xyz() + raw, 1.f));
                    };
                }
                $return();
            };
            auto center = compact ? spatial_guide(p, pixel) : load_geometry(p, idx);
            if (last) {
                Uint n = p.size.x * p.size.y;
                if (compact) {
                    Float4 a = decode_fp16(make_uint2(field2d_view(p.factors).read_at(idx), field2d_view(p.factors).read_at(n + idx)));
                    Uint gb = field2d_view(p.factors).read_at(2u * n + idx);
                    center.diffuse_factor = make_float4(a.xyz(), 0.f);
                    center.specular_factor = make_float4(a.w, f16tof32(gb & 65535u), f16tof32(gb >> 16u), 0.f);
                } else {
                    center.diffuse_factor = field2d_view(p.guide).read_at(3u * n + idx);
                    center.specular_factor = field2d_view(p.guide).read_at(4u * n + idx);
                }
            }
            Float4 meta = compact ? compact_history_meta(p, idx) : history_meta(p, idx);
            if (first && !compact) {
                // Reprojection has finished; Atrous reads only current guides.
                // ReLAX's first Atrous pass also publishes previous geometry.
                Var<GeometryHistory> geometry;
                geometry.position = center.position; geometry.normal_roughness = center.normal_roughness; geometry.identity = center.identity;
                geometry.identity.w = select(valid_guide(center), p.frame + 1u, 0u);
                auto storage = p.prev_guide.soa_view_var<GeometryHistory>();
                field2d_view(storage).write_at(idx, geometry);
            }
            if (!compact) {
                $if(!valid_guide(center)) {
                    if (last) {
                        // Shared lobes are filtered in place. Leave sky and other misses intact.
                        $if(p.shared_planes == 0u) {
                            field2d_view(p.output_diffuse).write_at(idx, make_float4(0.f)); field2d_view(p.output_specular).write_at(idx, make_float4(0.f));
                        };
                    } else {
                        field2d_view(p.dst_diffuse).write_at(idx, make_float4(0.f)); field2d_view(p.dst_specular).write_at(idx, make_float4(0.f));
                    }
                    $return();
                };
            }
            Float3 normal = center.normal_roughness.xyz();
            Float3 plane_normal = compact ? (p.world_to_ray * make_float4(normal, 0.f)).xyz() : normal;
            Float3 eye = compact ? make_float3(0.f) : p.camera.as_vec3();
            Float3 center_view = safe_normalize(eye - center.position.xyz());
            Float3 sample_origin = eye + p.settings.roughness_relaxation * (eye - center.position.xyz());
            Float roughness = center.normal_roughness.w;
            Float fraction = p.settings.lobe_fraction;
            if (!first) {
                fraction /= sqrt(cast<float>(p.step));
                fraction = lerp(saturate(meta.x / 5.f), .99f, fraction);
            }
            Float diffuse_normal = 1.f / max(atan(legacy_lobe_tan(1.f, fraction)), 1.5f / 255.f);
            Float2 specular_normal = atrous_normal_params(roughness, meta.x, meta.y, p.settings.normal_relaxation,
                                                         p.settings.lobe_fraction, p.settings.specular_lobe_slack);
            Float rough_norm = lerp(saturate(roughness * p.settings.roughness_fraction), .01f, 1.f);
            Int2 offset = make_int2(0);
            if (!first) {
                $if(p.step > 4u) { offset = make_int2(cast<float>(p.step) * .5f * (offset_random(make_uint2(pixel), p.frame) - .5f)); };
            }
            Float3 resolved;
            auto write_result = [&](bool spec, const Float4 &filtered) {
                if (last) {
                    Float4 output = filtered;
                    Float3 factor = spec ? center.specular_factor.xyz() : center.diffuse_factor.xyz();
                    output.xyz() *= max(factor, make_float3(.01f));
                    $if(p.compose != 0u) {
                        if (spec) field2d_view(p.composite).write_at(idx, make_float4(field2d_view(p.base_radiance).read_at(idx).xyz() + (resolved + output.xyz()), 1.f));
                        else resolved = output.xyz();
                    } $else {
                        if (spec) field2d_view(p.output_specular).write_at(idx, output);
                        else field2d_view(p.output_diffuse).write_at(idx, output);
                    };
                } else {
                    if (compact) field2d_view(spec ? p.fast_s : p.fast_d).write_at(idx, encode_fp16(clamp(filtered, 0.f, 65504.f)));
                    else field2d_view(spec ? p.dst_specular : p.dst_diffuse).write_at(idx, filtered);
                }
            };
            // First pass filters second moments. Later passes propagate
            // variance with squared weights. Both lobes share geometry taps.
            auto packed = p.prev_history.soa_view_var<PackedHistory>();
            auto read_d = [&](const Uint &i) {
                if (!compact) return field2d_view(p.src_diffuse).read_at(i);
                return first ? decode_fp16(field2d_view(packed.diffuse).read_at(i)) : decode_fp16(field2d_view(p.noisy_d).read_at(i));
            };
            auto read_s = [&](const Uint &i) {
                if (!compact) return field2d_view(p.src_specular).read_at(i);
                return first ? decode_fp16(field2d_view(packed.specular).read_at(i)) : decode_fp16(field2d_view(p.noisy_s).read_at(i));
            };
            Float4 diffuse = read_d(idx), specular = read_s(idx);
            Float2 variance = max(make_float2(diffuse.w, specular.w), make_float2(0.f));
            auto moment_variance = [](const Float4 &sample) {
                Float l = luminance(sample.xyz());
                return max(0.f, sample.w - l * l);
            };
            std::array<Float4, 9> taps_d, taps_s;
            if (first) {
                $if(meta.x < p.settings.variance_history_threshold) {
                    Float4 d = make_float4(0.f), s = make_float4(0.f);
                    Float weights = 0.f;
                    constexpr int radius = 2;
                    $for(Int y = -radius; y <= radius; ++y) {
                        $for(Int x = -radius; x <= radius; ++x) {
                            Uint tap = pixel_index(pixel + make_int2(x, y), p.size);
                            auto g = compact ? spatial_guide(p, pixel + make_int2(x, y)) : load_geometry(p, tap);
                            $if(valid_guide(g) && (p.shared_planes != 0u || spatial_compatible(center, g))) {
                                Float angle = denoiser::normal_distance(dot(normal, g.normal_roughness.xyz()));
                                Float w = nonexp_weight(angle * diffuse_normal);
                                if (!compact) w *= plane_weight(center, g, p.settings.depth_threshold);
                                d += read_d(tap) * w; s += read_s(tap) * w;
                                weights += w;
                            };
                        };
                    };
                    d /= max(weights, 1e-6f); s /= max(weights, 1e-6f);
                    Float scale = max(1.f, 4.f / (meta.x + 1.f));
                    write_result(false, make_float4(d.xyz(), moment_variance(d) * scale));
                    write_result(true, make_float4(s.xyz(), moment_variance(s) * scale));
                    $return();
                };
                Float4 d = make_float4(0.f), s = make_float4(0.f);
                for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
                    const float w = (x == 0 ? .5f : .25f) * (y == 0 ? .5f : .25f);
                    Uint tap = pixel_index(pixel + make_int2(x, y), p.size);
                    // The first step always has unit stride. Share its 3x3
                    // illumination footprint with the variance estimate.
                    const int slot = 3 * y + x + 4;
                    Bool empty = compact ? p.spatial.read(pixel + make_int2(x, y)).depth() <= 0.f : empty_plane(p, tap);
                    taps_d[slot] = select(empty, make_float4(0.f), read_d(tap));
                    taps_s[slot] = select(empty, make_float4(0.f), read_s(tap));
                    d += taps_d[slot] * w; s += taps_s[slot] * w;
                }
                variance = make_float2(moment_variance(d), moment_variance(s));
            }
            Float2 center_l = make_float2(luminance(diffuse.xyz()), luminance(specular.xyz()));
            Float2 phi_inv = make_float2(1.f / max(1e-4f, p.settings.diffuse_phi * sqrt(variance.x)),
                                        1.f / max(1e-4f, p.settings.specular_phi * sqrt(variance.y)));
            Float relaxation = 1.f;
            $if(p.step <= 4u) { relaxation = lerp(p.settings.roughness_relaxation, 1.f, meta.y); };
            constexpr float center_weight = .44198f * .44198f;
            Float2 sum_w = make_float2(center_weight);
            Float inv_rough_norm = 1.f / rough_norm;
            Float4 sum_d = diffuse * make_float4(center_weight, center_weight, center_weight, first ? center_weight : center_weight * center_weight);
            Float4 sum_s = specular * make_float4(center_weight, center_weight, center_weight, first ? center_weight : center_weight * center_weight);
            for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
                if (x == 0 && y == 0) continue;
                Int2 pos = pixel + offset + make_int2(x, y) * cast<int>(p.step);
                const float kernel_weight = (x == 0 ? .44198f : .27901f) * (y == 0 ? .44198f : .27901f);
                Uint tap = pixel_index(pos, p.size);
                auto g = compact ? spatial_guide(p, pos) : load_geometry(p, tap);
                Bool valid = inside(pos, p.size) && valid_guide(g);
                if (!compact) valid &= p.shared_planes != 0u || spatial_compatible(center, g);
                auto accumulate = [&] {
                    Float normal_cos = dot(normal, g.normal_roughness.xyz());
                    Float nw = nonexp_weight(denoiser::normal_distance(normal_cos) * diffuse_normal);
                    Float distance = abs(dot(g.position.xyz() - center.position.xyz(), plane_normal));
                    Float geometry = select(distance < p.settings.depth_threshold * center.position.w, kernel_weight, 0.f);
                    Float dw = geometry * nw;
                    Float sw = dw;
                    {
                        Float3 sample_view = safe_normalize(sample_origin - g.position.xyz());
                        Float detailed = atrous_specular_normal(specular_normal, normal, g.normal_roughness.xyz(), center_view, sample_view);
                        Float rw = nonexp_weight((g.normal_roughness.w - roughness) * inv_rough_norm);
                        sw = select(p.settings.roughness_stopping != 0u, geometry * detailed * rw, dw);
                    };
                    const int slot = 3 * y + x + 4;
                    Float4 sample_d = first ? taps_d[slot] : read_d(tap);
                    Float4 sample_s = first ? taps_s[slot] : read_s(tap);
                    if (compact) {
                        sample_d = select(valid, sample_d, make_float4(0.f));
                        sample_s = select(valid, sample_s, make_float4(0.f));
                        dw = select(valid && dw > 1e-4f, dw, 0.f);
                        sw = select(valid && sw > 1e-4f, sw, 0.f);
                    }
                    dw *= exp(-abs(center_l.x - luminance(sample_d.xyz())) * phi_inv.x);
                    sw *= exp(-abs(center_l.y - luminance(sample_s.xyz())) * phi_inv.y * relaxation);
                    sum_w.x += dw; sum_w.y += sw;
                    sum_d += sample_d * make_float4(dw, dw, dw, first ? dw : dw * dw);
                    sum_s += sample_s * make_float4(sw, sw, sw, first ? sw : sw * sw);
                };
                if (compact) accumulate();
                else { $if(valid) { accumulate(); }; }
            }
            auto resolve = [&](const Float4 &sum, const Float &weight) {
                Float w = max(weight, 1e-6f);
                Float4 result = sum / w;
                if (first) result.w = moment_variance(result);
                else result.w = sum.w / (w * w);
                return result;
            };
            write_result(false, resolve(sum_d, sum_w.x));
            write_result(true, resolve(sum_s, sum_w.y));
        };
        return device.compile(kernel, first ? "RELAX-AtrousFirst" : last ? "RELAX-AtrousLast" : "RELAX-Atrous");
    };
    atrous_first_ = compile(true, false); atrous_ = compile(false, false); atrous_last_ = compile(false, true);
    compact_first_ = compile(true, false, true); compact_atrous_ = compile(false, false, true); compact_last_ = compile(false, true, true);
}
}
