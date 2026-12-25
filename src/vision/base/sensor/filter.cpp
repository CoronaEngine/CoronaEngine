//
// Created by Zero on 2024/2/10.
//

#include "filter.h"
#include "base/mgr/pipeline.h"

namespace vision {

vector<float> Filter::discretize(ocarina::uint width) const noexcept {
    auto mapping = [&](int i) {
        return -radius_.hv().x + (2 * radius_.hv().x) * (i + 0.5f) / width;
    };
    vector<float> ret;
    uint size = width * width;
    ret.resize(size);
    for (int i = 0; i < size; ++i) {
        uint x = i % width;
        uint y = i / width;
        float fx = mapping(x);
        float fy = mapping(y);
        ret[i] = evaluate(make_float2(fx, fy));
    }
    float sum = std::accumulate(ret.begin(), ret.end(), 0.f);
    std::transform(ret.begin(), ret.end(), ret.begin(), [&](float x) {
        return x / sum;
    });
    return ret;
}

}// namespace vision
