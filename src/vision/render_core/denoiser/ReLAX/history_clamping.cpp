#include "filter.h"
#include "utils.h"

namespace vision::relax {
namespace {
void store_history(Var<FilterParam> &p, const Uint &idx, const Var<PersistentHistory> &history, bool compact = false) {
    auto store_packed = [&] {
        auto packed = p.prev_history.soa_view_var<PackedHistory>();
        auto encode = [](const Float4 &c) { return encode_fp16(clamp(c, 0.f, 65504.f)); };
        $if(p.compact == 0u || p.settings.anti_firefly == 0u) {
            field2d_view(packed.diffuse).write_at(idx, encode(history.diffuse));
            field2d_view(packed.specular).write_at(idx, encode(history.specular));
        };
        field2d_view(packed.diffuse_fast).write_at(idx, encode(history.diffuse_fast));
        field2d_view(packed.specular_fast).write_at(idx, encode(history.specular_fast));
        if (!compact) field2d_view(packed.length_hit).write_at(idx, history.length_hit);
    };
    if (compact) { store_packed(); return; }
    $if(p.shared_planes != 0u) { store_packed(); } $else {
        auto storage = p.prev_history.aos_view_var<PersistentHistory>();
        field2d_view(storage).write_at(idx, history);
    };
}

Shader<void(FilterParam)> compile_clamp(Device &device, bool compact) {
    Kernel clamp_history = [compact](Var<FilterParam> args) {
        FilterView p{std::move(args)};
        ocarina::configure_block(16u, 8u);
        Uint2 local = thread_idx().xy();
        Int2 pixel = make_int2(dispatch_idx().xy());
        Int2 origin = pixel - make_int2(local);
        // The tile spans four 8x4 occupancy entries. Only skip a whole
        // workgroup, since all lanes must reach the shared memory barrier.
        $if(p.shared_planes != 0u) {
            Float occupied = 0.f;
            for (int y : {0, 4}) for (int x : {0, 8}) {
                Uint2 at = min(make_uint2(origin + make_int2(x, y)), p.size - 1u);
                occupied += field2d_view(p.guide).read_at(5u * p.size.x * p.size.y + occupancy_index(at, p.size.x)).x;
            }
            $if(occupied == 0.f) { $return(); };
        };
        // Cooperatively load the 20x12 footprint of a 16x8 output tile.
        SharedArray<float4, 240> fast_d, fast_s, noisy_d, noisy_s;
        SharedArray<uint4, 240> tile_d, tile_s;
        Uint lane = local.y * 16u + local.x;
        auto preload = [&](const Uint &offset) {
            Int2 pos = origin + make_int2(offset % 20u, offset / 20u) - 2;
            Uint tap = pixel_index(pos, p.size);
            Bool valid = compact ? p.spatial.read(pos).depth() > 0.f : field2d_view(p.positions).read_at(tap).w > 0.f;
            if (compact) {
                // Keep both half samples in the tile. Noisy alpha isn't used
                // by the moments and can carry validity, leaving the fast
                // sample intact for the center history read.
                auto pack = [&](const Uint2 &fast, const Uint2 &noisy) {
                    Uint4 pair = make_uint4(fast, noisy);
                    pair.w = (pair.w & 0xffffu) | 0x3c000000u;
                    return select(valid, pair, make_uint4(0u));
                };
                tile_d.write(offset, pack(field2d_view(p.fast_d).read_at(tap), field2d_view(p.noisy_d).read_at(tap)));
                tile_s.write(offset, pack(field2d_view(p.fast_s).read_at(tap), field2d_view(p.noisy_s).read_at(tap)));
                return;
            }
            $if(p.shared_planes == 0u) { valid &= as<uint4>(field2d_view(p.identities).read_at(tap)).w != 0u; };
            Float4 d = make_float4(0.f), s = make_float4(0.f);
            Float4 nd = make_float4(0.f), ns = make_float4(0.f);
            $if(valid) {
                d = make_float4(to_ycocg(field2d_view(p.dst_diffuse).read_at(tap).xyz()), 1.f);
                s = make_float4(to_ycocg(field2d_view(p.dst_specular).read_at(tap).xyz()), 1.f);
                nd = field2d_view(p.prepass_diffuse).read_at(tap);
                ns = field2d_view(p.prepass_specular).read_at(tap);
                nd.w = luminance(nd.xyz()); ns.w = luminance(ns.xyz());
            };
            fast_d.write(offset, d); fast_s.write(offset, s);
            noisy_d.write(offset, nd); noisy_s.write(offset, ns);
        };
        preload(lane);
        $if(lane < 112u) { preload(lane + 128u); };
        synchronize_block(true);
        $if(any(dispatch_idx().xy() >= p.size)) { $return(); };
        Uint idx = pixel_index(pixel, p.size);
        Bool missing = compact ? p.spatial.read(pixel).depth() <= 0.f : empty_plane(p, idx);
        $if(missing) { $return(); };
        Var<TemporalData> data;
        Var<PersistentHistory> persistent;
        if (compact) {
            data.meta = compact_history_meta(p, idx);
        } else {
            data.meta = history_meta(p, idx);
            auto center = load_geometry(p, idx);
            $if(!valid_guide(center)) {
                field2d_view(p.src_diffuse).write_at(idx, make_float4(0.f)); field2d_view(p.src_specular).write_at(idx, make_float4(0.f));
                store_history(p, idx, persistent);
                $return();
            };
        }
        for (uint lobe = 0; lobe < 2; ++lobe) {
            const bool spec = lobe != 0u;
            auto &slow_buffer = spec ? p.src_specular : p.src_diffuse;
            const auto &fast_buffer = spec ? p.dst_specular : p.dst_diffuse;
            Uint center_at = (local.y + 2u) * 20u + local.x + 2u;
            Float4 slow = compact ? decode_fp16(field2d_view(spec ? p.noisy_s : p.noisy_d).read_at(p.size.x * p.size.y + idx))
                                  : field2d_view(slow_buffer).read_at(idx);
            Float4 fast = compact ? decode_fp16((spec ? tile_s : tile_d).read(center_at).xy()) : field2d_view(fast_buffer).read_at(idx);
            Float3 mean = make_float3(0.f), second = make_float3(0.f), noisy_mean = make_float3(0.f);
            Float noisy_second = 0.f, count = 0.f;
            for (uint y = 0u; y < 5u; ++y) for (uint x = 0u; x < 5u; ++x) {
                Uint at = (local.y + y) * 20u + local.x + x;
                Float4 c, noisy;
                if (compact) {
                    Uint4 pair = spec ? tile_s.read(at) : tile_d.read(at);
                    Float4 value = decode_fp16(pair.xy());
                    noisy = decode_fp16(pair.zw());
                    c = make_float4(to_ycocg(value.xyz()), noisy.w);
                    noisy.w = luminance(noisy.xyz());
                } else {
                    c = spec ? fast_s.read(at) : fast_d.read(at);
                    noisy = spec ? noisy_s.read(at) : noisy_d.read(at);
                }
                mean += c.xyz(); second += c.xyz() * c.xyz(); noisy_mean += noisy.xyz();
                noisy_second += noisy.w * noisy.w; count += c.w;
            }
            mean /= count; second /= count; noisy_mean /= count; noisy_second /= count;
            Float3 sigma = sqrt(max(second - mean * mean, make_float3(0.f)));
            Float3 fast_ycocg = to_ycocg(fast.xyz()), slow_ycocg = to_ycocg(slow.xyz());
            Float3 lo = min(mean - p.settings.color_box_sigma * sigma, fast_ycocg);
            Float3 hi = max(mean + p.settings.color_box_sigma * sigma, fast_ycocg);
            Float3 clamped = slow_ycocg;
            Float fast_limit = spec ? p.settings.specular_fast_history : p.settings.diffuse_fast_history;
            Float slow_limit = spec ? p.settings.specular_history : p.settings.diffuse_history;
            $if(fast_limit < slow_limit) { clamped = clamp(slow_ycocg, lo, hi); };
            Float4 output = make_float4(to_rgb(clamped), slow.w);
            Bool short_history = data.meta.x <= p.settings.history_fix_frames + 1.f;
            $if(short_history) {
                // Same-type xyz proxy assignment copies the parent float4 in
                // Ocarina. Construct explicitly to retain diffuse's slow M2.
                if (spec) output = fast;
                else output = make_float4(fast.xyz(), slow.w);
            };
            Float factor = 0.f;
            $if(clamped.x != slow_ycocg.x) {
                factor = saturate((clamped.x - slow_ycocg.x) / (fast_ycocg.x - slow_ycocg.x));
            };
            factor = select(short_history, 1.f, factor);
            Float difference = (spec ? .33f : 1.f) * 10.f * p.settings.antilag_acceleration *
                               luminance(abs(fast.xyz() - slow.xyz())) * factor;
            difference = select(short_history, 0.f, difference);
            Float3 distance = noisy_mean - fast.xyz();
            Float distance_l = luminance(abs(distance));
            Float3 acceleration = distance * saturate(difference / max(distance_l, 1e-20f));
            output.xyz() += acceleration; fast.xyz() += acceleration;
            Float original_l = luminance(slow.xyz()), noisy_l = luminance(noisy_mean);
            Float temporal_sigma = p.settings.antilag_temporal_sigma * sqrt(max(0.f, noisy_second - noisy_l * noisy_l));
            Float spatial_sigma = p.settings.antilag_spatial_sigma * sigma.x;
            Float reset = (spec ? .5f : 1.f) * p.settings.antilag_reset *
                          max(0.f, abs(original_l - noisy_l) - spatial_sigma - temporal_sigma) /
                          (1e-6f + max(original_l, noisy_l) + spatial_sigma + temporal_sigma);
            reset = saturate(reset);
            Float3 noisy = compact ? decode_fp16((spec ? tile_s : tile_d).read(center_at).zw()).xyz()
                                   : (spec ? noisy_s.read(center_at) : noisy_d.read(center_at)).xyz();
            output.xyz() = lerp(reset, output.xyz(), noisy);
            fast.xyz() = lerp(reset, fast.xyz(), noisy);
            Float output_l = luminance(output.xyz());
            output.w = max(0.f, output.w + output_l * output_l - original_l * original_l);
            // AntiFirefly gathers the complete clamped neighborhood.
            if (!compact) field2d_view(slow_buffer).write_at(idx, output);
            else {
                // The upper half of the FP16 fast scratch is unoccupied.
                // Keep the clamped image immutable until AntiFirefly finishes.
                $if(p.settings.anti_firefly != 0u) {
                    field2d_view(spec ? p.fast_s : p.fast_d).write_at(idx + p.size.x * p.size.y, encode_fp16(clamp(output, 0.f, 65504.f)));
                };
            }
            if (spec) {
                data.specular_fast = fast;
                persistent.specular = output; persistent.specular_fast = fast;
            } else {
                data.diffuse_fast = make_float4(fast.xyz(), 0.f);
                persistent.diffuse = output; persistent.diffuse_fast = data.diffuse_fast;
            }
        }
        persistent.length_hit = make_float2(data.meta.x, data.meta.z);
        if (compact) {
            store_history(p, idx, persistent, true);
        } else {
            $if(p.shared_planes == 0u || p.settings.anti_firefly != 0u) { field2d_view(p.history).write_at(idx, data); };
            $if(p.settings.anti_firefly == 0u) { store_history(p, idx, persistent); };
        }
    };
    return device.compile(clamp_history, "RELAX-HistoryClamping");
}
}

static Shader<void(FilterParam)> compile_firefly(Device &device, bool compact) {
    // The clamped slow buffers already provide the immutable copy needed by
    // RCRS. Fast-history scratch is no longer consumed after clamping.
    Kernel firefly = [compact](Var<FilterParam> args) {
        FilterView p{std::move(args)};
        ocarina::configure_block(16u, 8u);
        Uint idx = dispatch_id(); Int2 pixel = make_int2(dispatch_idx().xy());
        skip_empty_group(p);
        if (compact) {
            $if(p.spatial.read(pixel).depth() <= 0.f) { $return(); };
            Uint n = p.size.x * p.size.y;
            auto packed = p.prev_history.soa_view_var<PackedHistory>();
            // Both lobes use the same eight depth tests. Track indices so
            // only the selected colors remain live across the neighborhood.
            Float2 lo = make_float2(1e10f), hi = make_float2(-1.f);
            Uint2 ilo = make_uint2(idx), ihi = make_uint2(idx);
            for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
                if (x == 0 && y == 0) continue;
                Int2 pos = pixel + make_int2(x, y);
                Uint tap = pixel_index(pos, p.size);
                Bool ok = inside(pos, p.size) && p.spatial.read(pos).depth() > 0.f;
                Float2 l = make_float2(luminance(decode_fp16(field2d_view(p.fast_d).read_at(n + tap)).xyz()),
                                       luminance(decode_fp16(field2d_view(p.fast_s).read_at(n + tap)).xyz()));
                ilo.x = select(ok && l.x < lo.x, tap, ilo.x);
                ilo.y = select(ok && l.y < lo.y, tap, ilo.y);
                ihi.x = select(ok && l.x > hi.x, tap, ihi.x);
                ihi.y = select(ok && l.y > hi.y, tap, ihi.y);
                lo = select(ok, min(lo, l), lo);
                hi = select(ok, max(hi, l), hi);
            }
            for (uint c = 0; c < 2; ++c) {
                auto &src = c ? p.fast_s : p.fast_d;
                Float4 color = decode_fp16(field2d_view(src).read_at(n + idx));
                Float l = luminance(color.xyz());
                Uint best = select(l < lo[c], ilo[c], select(l > hi[c], ihi[c], idx));
                Float3 rgb = decode_fp16(field2d_view(src).read_at(n + best)).xyz();
                field2d_view(c ? packed.specular : packed.diffuse).write_at(idx, encode_fp16(make_float4(rgb, color.w)));
            }
            return;
        }
        $if(empty_plane(p, idx)) { $return(); };
        auto center = load_geometry(p, idx);
        Var<PersistentHistory> persistent;
        for (uint lobe = 0; lobe < 2; ++lobe) {
            const auto &input = lobe == 0 ? p.src_diffuse : p.src_specular;
            auto &output = lobe == 0 ? p.dst_diffuse : p.dst_specular;
            Float4 color = field2d_view(input).read_at(idx);
            $if(p.shared_planes != 0u || valid_guide(center)) {
                Float minimum = 1e10f, maximum = -1.f;
                Float3 min_color = color.xyz(), max_color = color.xyz();
                for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) {
                    if (x == 0 && y == 0) continue;
                    Int2 pos = pixel + make_int2(x, y);
                    $if(inside(pos, p.size)) {
                        Uint tap = pixel_index(pos, p.size);
                        Bool accept = field2d_view(p.positions).read_at(tap).w > 0.f;
                        $if(p.shared_planes == 0u) { accept = spatial_compatible(center, load_geometry(p, tap)); };
                        $if(accept) {
                            Float3 c = field2d_view(input).read_at(tap).xyz(); Float l = luminance(c);
                            $if(l > maximum) { maximum = l; max_color = c; };
                            $if(l < minimum) { minimum = l; min_color = c; };
                        };
                    };
                }
                Float l = luminance(color.xyz());
                $if(l > maximum) { color.xyz() = max_color; };
                $if(l < minimum) { color.xyz() = min_color; };
            };
            field2d_view(output).write_at(idx, color);
            if (lobe == 0u) persistent.diffuse = color;
            else persistent.specular = color;
        }
        auto data = field2d_view(p.history).read_at(idx);
        persistent.diffuse_fast = data.diffuse_fast; persistent.specular_fast = data.specular_fast;
        persistent.length_hit = make_float2(data.meta.x, data.meta.z);
        store_history(p, idx, persistent);
    };
    return device.compile(firefly, "RELAX-AntiFirefly");
}

void Filter::compile_history_clamping(Device &device) {
    clamp_ = compile_clamp(device, false);
    compact_clamp_ = compile_clamp(device, true);
    firefly_ = compile_firefly(device, false);
    compact_firefly_ = compile_firefly(device, true);
}
}
