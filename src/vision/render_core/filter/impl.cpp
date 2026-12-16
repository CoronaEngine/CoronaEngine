//
// Built-in filter implementations.
//

#include "base/import/node_desc.h"
#include "base/sensor/filter.h"
#include "fitted_curve.h"
#include "hotfix/hotfix.h"
#include "math/util.h"
#include "math/warp.h"

namespace vision {
using namespace ocarina;

class BoxFilter : public Filter {
public:
    BoxFilter() = default;
    explicit BoxFilter(const FilterDesc &desc) : Filter(desc) {}
    VS_MAKE_PLUGIN_NAME_FUNC_(box)
    [[nodiscard]] FilterSample sample(Float2 u) const noexcept override {
        Float2 p = make_float2(lerp(u[0], -radius().x, radius().x),
                               lerp(u[1], -radius().y, radius().y));
        return {p, 1.f};
    }
    [[nodiscard]] float evaluate(float2 p) const noexcept override {
        return (std::abs(p.x) <= radius_.hv().x && std::abs(p.y) <= radius_.hv().y) ? 1 : 0;
    }
};

class TriangleFilter : public Filter {
public:
    TriangleFilter() = default;
    explicit TriangleFilter(const FilterDesc &desc) : Filter(desc) {}
    [[nodiscard]] FilterSample sample(Float2 u) const noexcept override {
        return {make_float2(sample_tent(u.x, radius().x), sample_tent(u.y, radius().y)), 1.f};
    }
    VS_MAKE_PLUGIN_NAME_FUNC_(triangle)
    [[nodiscard]] float evaluate(float2 p) const noexcept override {
        return std::max(0.f, radius_.hv().x - std::abs(p.x)) *
               std::max(0.f, radius_.hv().y - std::abs(p.y));
    }
};

class GaussianFilter : public FittedCurveFilter {
private:
    float sigma_{};
    float exp_x_{};
    float exp_y_{};

public:
    GaussianFilter() = default;
    VS_HOTFIX_MAKE_RESTORE(FittedCurveFilter, sigma_, exp_x_, exp_y_)
    explicit GaussianFilter(const FilterDesc &desc)
        : FittedCurveFilter(desc),
          sigma_(desc["sigma"].as_float(1.f)),
          exp_x_(gaussian<H>(radius_.hv().x, 0, sigma_)),
          exp_y_(gaussian<H>(radius_.hv().y, 0, sigma_)) {}
    VS_MAKE_PLUGIN_NAME_FUNC_(gaussian)

    void check_rebuild(bool changed) override {
        if (changed) {
            exp_x_ = gaussian<H>(radius_.hv().x, 0, sigma_);
            exp_y_ = gaussian<H>(radius_.hv().y, 0, sigma_);
            FittedCurveFilter::check_rebuild(changed);
        }
    }

    void render_sub_UI(Widgets *widgets) noexcept override {
        changed_ |= widgets->drag_float("sigma", &sigma_, 0.01, 0.1, 20);
        check_rebuild(changed_);
    }
    [[nodiscard]] float evaluate(ocarina::float2 p) const noexcept override {
        float vx = gaussian<H>(p.x, 0, sigma_) - exp_x_;
        float vy = gaussian<H>(p.y, 0, sigma_) - exp_y_;
        return ocarina::max(0.f, vx) * ocarina::max(0.f, vy);
    }
};

class LanczosSincFilter : public FittedCurveFilter {
private:
    float tau_{};

public:
    LanczosSincFilter() = default;
    VS_HOTFIX_MAKE_RESTORE(FittedCurveFilter, tau_)
    explicit LanczosSincFilter(const FilterDesc &desc)
        : FittedCurveFilter(desc),
          tau_(desc["tau"].as_float(3.f)) {}
    void render_sub_UI(Widgets *widgets) noexcept override {
        changed_ |= widgets->drag_float("tau", &tau_, 0.01, 0.01, 9);
        check_rebuild(changed_);
    }
    VS_MAKE_PLUGIN_NAME_FUNC_(sinc)
    [[nodiscard]] float evaluate(ocarina::float2 p) const noexcept override {
        return windowed_sinc<H>(p.x, radius_.hv().x, tau_) *
               windowed_sinc<H>(p.y, radius_.hv().y, tau_) * 4;
    }
};

class MitchellFilter : public FittedCurveFilter {
private:
    float b_{};
    float c_{};

public:
    MitchellFilter() = default;
    VS_HOTFIX_MAKE_RESTORE(FittedCurveFilter, b_, c_)
    explicit MitchellFilter(const FilterDesc &desc)
        : FittedCurveFilter(desc),
          b_(desc["b"].as_float(1.f / 3.f)),
          c_(desc["c"].as_float(1.f / 3.f)) {}
    VS_MAKE_PLUGIN_NAME_FUNC_(mitchell)
    void render_sub_UI(Widgets *widgets) noexcept override {
        changed_ |= widgets->drag_float("b", &b_, 0.01, 0.01, 5);
        changed_ |= widgets->drag_float("c", &c_, 0.01, 0.01, 5);
        check_rebuild(changed_);
    }
    [[nodiscard]] float mitchell_1d(float x) const {
        x = ocarina::abs(x);
        if (x <= 1)
            return ((12 - 9 * b_ - 6 * c_) * Pow<3>(x) + (-18 + 12 * b_ + 6 * c_) * ocarina::sqr(x) +
                    (6 - 2 * b_)) *
                   (1.f / 6.f);
        else if (x <= 2)
            return ((-b_ - 6 * c_) * Pow<3>(x) + (6 * b_ + 30 * c_) * ocarina::sqr(x) +
                    (-12 * b_ - 48 * c_) * x + (8 * b_ + 24 * c_)) *
                   (1.f / 6.f);
        else
            return 0;
    }

    [[nodiscard]] float evaluate(ocarina::float2 p) const noexcept override {
        return mitchell_1d(2 * p.x / radius_.hv().x) *
               mitchell_1d(2 * p.y / radius_.hv().y);
    }
};

VS_MAKE_BUILTIN_CONSTRUCTOR_FUNC(BoxFilter, box_filter_constructor)
VS_MAKE_BUILTIN_CONSTRUCTOR_FUNC(TriangleFilter, triangle_filter_constructor)
VS_MAKE_BUILTIN_CONSTRUCTOR_FUNC(GaussianFilter, gaussian_filter_constructor)
VS_MAKE_BUILTIN_CONSTRUCTOR_FUNC(LanczosSincFilter, sinc_filter_constructor)
VS_MAKE_BUILTIN_CONSTRUCTOR_FUNC(MitchellFilter, mitchell_filter_constructor)

}// namespace vision

VS_REGISTER_HOTFIX(vision, BoxFilter)
VS_REGISTER_HOTFIX(vision, TriangleFilter)
VS_REGISTER_HOTFIX(vision, GaussianFilter)
VS_REGISTER_HOTFIX(vision, LanczosSincFilter)
VS_REGISTER_HOTFIX(vision, MitchellFilter)
