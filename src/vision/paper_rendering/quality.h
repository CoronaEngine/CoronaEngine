#pragma once

#include "rendering.h"
#include <cmath>
#include <span>
#include <stdexcept>

namespace vision::papers::evaluation {

// Gaussian-window SSIM on linear Rec.709 luminance. Retain only valid 11x11
// windows with sigma 1.5, L=1, K1=.01, K2=.03. A ring holds the horizontal
// moments for the last eleven rows so that memory scales only with width.
inline double ssim(Extent size, std::span<const Vec4> a, std::span<const Vec4> b) {
    const int w = int(size.width), h = int(size.height);
    if (a.size()!=size.pixels() || a.size()!=b.size() || w<11 || h<11)
        throw std::invalid_argument("Invalid SSIM input");
    using Moments = std::array<double,5>;
    std::vector<Moments> line(w), rows(11*w);
    double taps[11]{}, norm = 0;
    for (int j=0; j<11; ++j) norm += taps[j] = std::exp(-double((j-5)*(j-5))/4.5);
    for (double& t : taps) t /= norm;
    auto luma = [](const Vec4& p) { return .2126*p[0]+.7152*p[1]+.0722*p[2]; };
    double total = 0;
    for (int y=0; y<h; ++y) {
        for (int x=0; x<w; ++x) {
            double u = luma(a[y*w+x]), v = luma(b[y*w+x]);
            line[x] = {u,v,u*u,v*v,u*v};
        }
        for (int x=0; x<w-10; ++x) {
            Moments m{};
            for (int j=0; j<11; ++j)
                for (int k=0; k<5; ++k) m[k] += taps[j]*line[x+j][k];
            rows[(y%11)*w+x] = m;
        }
        if (y<10) continue;
        const Moments* vertical[11];
        for (int j=0; j<11; ++j) vertical[j] = &rows[((y-10+j)%11)*w];
        for (int x=0; x<w-10; ++x) {
            Moments m{};
            for (int j=0; j<11; ++j)
                for (int k=0; k<5; ++k) m[k] += taps[j]*vertical[j][x][k];
            const auto [u,v,uu,vv,uv] = m;
            total += ((2*u*v+.0001)*(2*(uv-u*v)+.0009)) /
                     ((u*u+v*v+.0001)*(uu-u*u+vv-v*v+.0009));
        }
    }
    double score = total / ((w-10)*(h-10));
    if (!std::isfinite(score) || std::abs(score)>1.000001) throw std::runtime_error("SSIM outside [-1,1]");
    return score;
}
} // namespace vision::papers::evaluation
