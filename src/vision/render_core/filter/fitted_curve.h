//
// Created by Zero on 2023/7/7.
//

#pragma once

#include "math/warp.h"
#include "base/alias_table.h"
#include "base/mgr/global.h"
#include "base/sensor/filter.h"
#include "base/mgr/pipeline.h"
#include "gpu_runtime/runtime.h"
#include "base/using.h"

namespace vision {
class FilterSampler : public Toolkit, public Encodable {
public:
    static constexpr int table_size = 20;

private:
    SP<AliasTable2D> alias_table_{};
    RegistrableManaged<float> lut_{pipeline()->bindless_array()};

public:
    FilterSampler()
        : alias_table_(renderer().create_alias_table2d()) {}
    OC_ENCODABLE_FUNC(Encodable, alias_table_, lut_)
    void allocate() noexcept {
        lut_.device_buffer() = pipeline()->device().create_buffer<float>(ocarina::sqr(table_size), "FilterSampler::lut_");
        lut_.register_self();
        alias_table_->allocate(make_uint2(table_size));
    }

    void build(const Filter *filter) {
        int len = ocarina::sqr(table_size);
        lut_.clear();
        lut_.resize(len);
        vector<float> func;
        func.resize(len);
        float2 r = filter->radius<H>();
        for (int i = 0; i < len; ++i) {
            int x = i % table_size;
            int y = i / table_size;
            float2 p = make_float2((x + 0.5f) / table_size * r.x,
                                   (y + 0.5f) / table_size * r.y);
            float val = filter->evaluate(p);
            func[i] = ocarina::abs(val);
            lut_.host_buffer().at(i) = val;
        }
        float sum = std::accumulate(lut_.begin(), lut_.end(), 0.f);
        float integral = sum / len;
        std::transform(lut_.cbegin(), lut_.cend(), lut_.begin(), [&](float val) {
            return val / integral;
        });
        alias_table_->build(ocarina::move(func), make_uint2(table_size));
    }

    void prepare(const Filter *filter) {
        build(filter);
        lut_.upload_immediately();
        alias_table_->upload_immediately();
    }

    template<typename X, typename Y>
    requires is_all_integral_expr_v<X, Y>
    [[nodiscard]] Float lut_at(const X &x, const Y &y) const noexcept {
        Var index = y * table_size + x;
        return lut_.read(index);
    }

    template<typename V2>
    [[nodiscard]] Float lut_at(const V2 &v) const noexcept {
        return lut_at(v.x, v.y);
    }

    [[nodiscard]] FilterSample sample(Float2 u) const noexcept {
        u = u * 2.f - make_float2(1.f);
        Float pdf = 0.f;
        Uint2 offset;
        Float2 p = alias_table_->sample_continuous(abs(u), std::addressof(pdf), std::addressof(offset));
        p = p * sign(u);
        return FilterSample{p, lut_at(offset) / pdf};
    }
};

class FittedCurveFilter : public Filter {
protected:
    FilterSampler sampler_{};

public:
    FittedCurveFilter() = default;
    VS_HOTFIX_MAKE_RESTORE(Filter, sampler_)
    OC_ENCODABLE_FUNC(Filter, sampler_)
    explicit FittedCurveFilter(const FilterDesc &desc)
        : Filter(desc) {
        sampler_.allocate();
    }

    void prepare() noexcept override {
        sampler_.prepare(this);
    }

    virtual void check_rebuild(bool changed) {
        if (changed) {
            prepare();
        }
    }

    [[nodiscard]] FilterSample sample(Float2 u) const noexcept override {
        FilterSample fs = sampler_.sample(u);
        fs.p = fs.p * radius();
        return fs;
    }
};

}// namespace vision
