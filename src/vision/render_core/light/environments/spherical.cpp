//
// Created by Zero on 29/11/2022.
//

#include "base/illumination/light.h"
#include "base/alias_table.h"
#include "base/mgr/pipeline.h"
#include "base/shader_graph/shader_node.h"
#include "math/warp.h"
#include <cmath>
#include <cstdlib>

namespace vision {
using namespace ocarina;

namespace {
vector<float> aggregate_environment_importance(const vector<float> &weights, uint2 source, uint2 target) {
    vector<float> result(size_t(target.x) * target.y, 0.f);
    for (uint y = 0; y < target.y; ++y) for (uint x = 0; x < target.x; ++x) {
        const double x0 = double(x) * source.x / target.x, x1 = double(x + 1u) * source.x / target.x;
        const double y0 = double(y) * source.y / target.y, y1 = double(y + 1u) * source.y / target.y;
        double sum = 0.;
        for (uint sy = uint(y0); sy < uint(std::ceil(y1)); ++sy)
            for (uint sx = uint(x0); sx < uint(std::ceil(x1)); ++sx) {
                const double dx = std::min(x1, double(sx + 1u)) - std::max(x0, double(sx));
                const double dy = std::min(y1, double(sy + 1u)) - std::max(y0, double(sy));
                sum += weights[size_t(sy) * source.x + sx] * dx * dy;
            }
        result[size_t(y) * target.x + x] = float(sum);
    }
    return result;
}
}// namespace

/**
 Example light JSON:
 {
     "type" : "spherical",
     "param" : {
         "color" : {
             "channels" : "xyz",
             "node" : {
                 "type" : "image",
                 "param" : {
                     "fn" : "textures/spruit_sunrise_2k.hdr",
                     "color_space" : "linear"
                 }
             }
         },
         "o2w" : {
             "type" : "Euler",
             "param" : {
                 "yaw" : -30
             }
         },
         "scale" : 1,
         "strength" : {
             "channels" : "x",
             "node" : {
                 "type" : "number",
                 "param" : {
                     "value" : 1
                 }
             }
         }
     }
 }
 */
class SphericalMap final : public Environment {
private:
    float4x4 base_o2w_;
    EncodedData<float4x4> w2o_;
    SP<AliasTable2D> alias_table_{};
    float yaw_{0};
    bool flip_u_{false};
    uint importance_max_resolution_{0u};
    EncodedData<float4x4> o2w_;

    void update_transform(const float4x4 &o2w) noexcept {
        o2w_ = o2w;
        w2o_ = inverse(o2w);
    }

public:
    SphericalMap() : Environment(LightType::Infinite) {}
    explicit SphericalMap(const Desc &desc)
        : Environment(desc, LightType::Infinite),
          flip_u_(desc["flip_u"].as_bool(false)),
          importance_max_resolution_(desc["importance_max_resolution"].as_uint(0u)) {
        if (const char *value = std::getenv("VISION_ENV_IMPORTANCE_MAX_RESOLUTION"); value && *value)
            importance_max_resolution_ = static_cast<uint>(std::strtoul(value, nullptr, 10));
        float4x4 o2w = desc.o2w.mat;
        float x = flip_u_ ? 1.f : -1.f;
        float4x4 rx = rotation_x<H>(-90) * transform::scale<H>(1.f, x, 1.f);
        base_o2w_ = o2w * rx;
        update_transform(base_o2w_);
    }
    void render_sub_UI(Widgets *widgets) noexcept override {
        Environment::render_sub_UI(widgets);
        changed_ |= widgets->drag_float("yaw", std::addressof(yaw_), 1, -180, 180);
        if (changed_) {
            float4x4 r = rotation_y<H>(yaw_);
            update_transform(r * base_o2w_);
        }
    }
    OC_ENCODABLE_FUNC(Environment, w2o_, *alias_table_, o2w_)
    VS_HOTFIX_MAKE_RESTORE(Environment, base_o2w_, w2o_, alias_table_, yaw_, flip_u_, importance_max_resolution_, o2w_)
    VS_MAKE_PLUGIN_NAME_FUNC
    [[nodiscard]] float3 power() const noexcept override {
        float world_radius = scene().world_diameter() / 2.f;
        return Pi * ocarina::sqr(world_radius) * average();
    }
    [[nodiscard]] static Float2 calculate_uv(const Float3& local_dir) noexcept {
        Float org_u = spherical_phi(local_dir) * Inv2Pi;
        return make_float2(org_u, spherical_theta(local_dir) * InvPi);
    }

    [[nodiscard]] SampledSpectrum L(const Float2 &uv, const SampledWavelengths &swl) const {
        return color_.eval_illumination_spectrum(uv, swl).sample * scale();
    }

    [[nodiscard]] Float2 convert_to_bary(const Float3 &world_dir) const noexcept override {
        Float3 local_dir = normalize(transform_vector(*w2o_, world_dir));
        return calculate_uv(local_dir);
    }

    [[nodiscard]] SampledSpectrum Le(const LightSampleContext &p_ref, const LightEvalContext &p_light,
                                     const SampledWavelengths &swl) const noexcept override {
        OC_ERROR("Spherical Le can not be called");
        return {swl.dimension(), 0.f};
    }

    [[nodiscard]] Float PDF_wi(const LightSampleContext &p_ref, const LightEvalContext &p_light) const noexcept override {
        OC_ERROR("Spherical PDF_wi can not be called");
        return 0;
    }

    [[nodiscard]] LightEval evaluate_wi(const LightSampleContext &p_ref, const LightEvalContext &p_light,
                                        const SampledWavelengths &swl, LightEvalMode mode) const noexcept override {
        LightEval ret{swl.dimension()};
        Float3 world_dir = normalize(p_light.pos - p_ref.pos);
        Float3 local_dir = transform_vector(*w2o_, world_dir);
        Float theta = spherical_theta(local_dir);
        Float phi = spherical_phi(local_dir);
        Float sin_theta = sin(theta);
        Float2 uv = make_float2(phi * Inv2Pi, theta * InvPi);
        if (match_L(mode)) {
            ret.L = L(uv, swl);
        }
        if (match_PDF(mode)) {
        Float pdf = alias_table_->PDF(uv) / (_2Pi * Pi * sin_theta);
            ret.pdf = select(sin_theta == 0, 0.f, pdf);
        }
        return ret;
    }

    [[nodiscard]] LightSample evaluate(const LightSampleContext &p_ref, Float2 uv, Float pdf_map,
                                       const SampledWavelengths &swl, LightEvalMode mode) const noexcept {
        LightSample ret{swl.dimension()};
        Float theta = uv[1] * Pi;
        Float phi = uv[0] * _2Pi;
        Float sin_theta = sin(theta);
        Float cos_theta = cos(theta);
        Float3 local_dir = spherical_direction(sin_theta, cos_theta, phi);
        Float3 world_dir = normalize(transform_vector(*o2w_, local_dir));
        if (match_PDF(mode)) {
            Float pdf_dir = pdf_map / (_2Pi * Pi * sin_theta);
            pdf_dir = select(ocarina::isinf(pdf_dir), 0.f, pdf_dir);
            ret.eval.pdf = pdf_dir;
        }
        if (match_L(mode)) {
            ret.eval.L = L(uv, swl);
        }
        Float3 pos = p_ref.pos + world_dir * scene().world_diameter();
        ret.p_light = pos;
        return ret;
    }

    [[nodiscard]] LightSurfacePoint sample_only(ocarina::Float2 u) const noexcept override {
        LightSurfacePoint lsp;
        Float2 uv = alias_table_->sample_continuous(u, nullptr, nullptr);
        lsp.bary = uv;
        return lsp;
    }

    [[nodiscard]] LightSample evaluate_point(const LightSampleContext &p_ref, LightSurfacePoint lsp,
                                             const SampledWavelengths &swl, LightEvalMode mode,
                                             LightEvalContext * = nullptr) const noexcept override {
        Float pdf_map = 0.f;
        if (match_PDF(mode)) {
            pdf_map = alias_table_->PDF(lsp.bary);
        }
        return evaluate(p_ref, lsp.bary, pdf_map, swl, mode);
    }

    [[nodiscard]] Float PDF_point(const LightSampleContext &p_ref, const LightEvalContext &p_light,
                                  const Float &pdf_wi) const noexcept override {
        return pdf_wi;
    }

    [[nodiscard]] LightEvalContext compute_light_eval_context(const LightSampleContext &p_ref,
                                                              LightSurfacePoint lsp) const noexcept override {
        Float pdf_map = alias_table_->PDF(lsp.bary);
        Float2 uv = lsp.bary;
        Float theta = uv[1] * Pi;
        Float phi = uv[0] * _2Pi;
        Float sin_theta = sin(theta);
        Float cos_theta = cos(theta);
        Float3 local_dir = spherical_direction(sin_theta, cos_theta, phi);
        Float3 world_dir = normalize(transform_vector(*o2w_, local_dir));
        Float3 pos = p_ref.pos + world_dir * scene().world_diameter();
        return LightEvalContext{pos, -world_dir};
    }

    [[nodiscard]] LightSample sample_wi(const LightSampleContext &p_ref, Float2 u,
                                        const SampledWavelengths &swl) const noexcept override {
        Float pdf_map;
        Float2 uv = alias_table_->sample_continuous(u, std::addressof(pdf_map),
                                               nullptr);
        return evaluate(p_ref, uv, pdf_map, swl, LightEvalMode::All);
    }

    [[nodiscard]] vector<float> calculate_weights() noexcept {
        uint2 res = color_->resolution();
        vector<float> weights(res.x * res.y, 0);
        color_->for_each_pixel([&](const std::byte *pixel, int idx, PixelStorage pixel_storage) {
            float f = 0;
            float v = idx / res.x + 0.5f;
            float theta = v / res.y;
            float sinTheta = std::sin(Pi * theta);
            switch (pixel_storage) {
                case PixelStorage::FLOAT4: {
                    float4 val = *(reinterpret_cast<const float4 *>(pixel));
                    f = luminance(val.xyz());
                    break;
                }
                case PixelStorage::HALF4: {
                    const auto *val = reinterpret_cast<const uint16_t *>(pixel);
                    float4 f4 = make_float4(half_to_float(val[0]), half_to_float(val[1]),
                                           half_to_float(val[2]), 1.f);
                    f = luminance(f4.xyz());
                    break;
                }
                case PixelStorage::BYTE4: {
                    uchar4 val = *(reinterpret_cast<const uchar4 *>(pixel));
                    float4 f4 = make_float4(val) / 255.f;
                    f = luminance(f4.xyz());
                    break;
                }
                default:
                    break;
            }
            weights[idx] = f * sinTheta;
        });
        return weights;
    }

    void prepare() noexcept override {
        if (!alias_table_) {
            alias_table_ = renderer().create_alias_table2d();
        }
        uint2 res = color_->resolution();
        vector<float> weights;
        if (any(res == 0u)) {
            res = make_uint2(1);
            weights.push_back(1.f);
        } else {
            weights = calculate_weights();
        }
        const uint longest = std::max(res.x, res.y);
        if (importance_max_resolution_ != 0u && longest > importance_max_resolution_) {
            uint2 coarse = make_uint2(std::max(1u, uint(uint64_t(res.x) * importance_max_resolution_ / longest)),
                                      std::max(1u, uint(uint64_t(res.y) * importance_max_resolution_ / longest)));
            weights = aggregate_environment_importance(weights, res, coarse);
            res = coarse;
        }
        alias_table_->allocate(res);
        alias_table_->build(weights, res);
        alias_table_->upload_immediately();
    }
};

}// namespace vision

VS_MAKE_CLASS_CREATOR_HOTFIX(vision, SphericalMap)
