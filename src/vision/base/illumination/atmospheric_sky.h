#pragma once

#include "base/mgr/pipeline.h"
#include "paper_rendering/rendering.h"
#include "paper_rendering/settings.h"

#include <array>
#include <utility>

namespace vision {

// Hillaire environment map at unit irradiance. The spherical light applies the sky scale.
class AtmosphericSky {
    papers::Atmosphere atmosphere_;
    ocarina::float3 direction_{};
    bool baked_{false};

public:
    [[nodiscard]] bool matches(ocarina::float3 sun) const noexcept {
        return baked_ && ocarina::all(direction_ == sun);
    }
    void mark_baked(ocarina::float3 sun) noexcept { direction_ = sun; baked_ = true; }

    ocarina::Image bake(Pipeline &pipeline, ocarina::float3 sun) {
        using namespace ocarina;
        Clock clock;
        const auto size = make_uint2(512u, 256u);
        auto pixels = pipeline.device().create_buffer<float4>(size.x * size.y);
        auto image = Image::create_empty(PixelStorage::FLOAT4, size);

        // Keep the delta sun separate from the importance-sampled sky.
        const auto& options = papers::settings();
        papers::SkyView view;
        view.panorama = true;
        view.sun_disk = false;
        view.sun = {sun.x, sun.y, sun.z};
        view.mobile = options.mobile;
        view.multiple_scattering = !options.single_scattering;
        papers::Commands commands;
        atmosphere_.record(commands, {}, view, {size.x, size.y}, pixels.native());
        for (auto& command : commands) pipeline.stream() << std::move(command);
        pipeline.stream() << pixels.download(image.pixel_ptr<float4>()) << synchronize() << commit();
        std::array<double, 3> sum{};
        const auto *data = image.pixel_ptr<float4>();
        for (size_t i = 0; i < image.pixel_num(); ++i) {
            for (unsigned c = 0; c < 3; ++c) sum[c] += data[i][c];
        }
        for (unsigned c = 0; c < 3; ++c) image.average<4>()[c] = float(sum[c] / image.pixel_num());
        image.average<4>()[3] = 1.f;
        OC_INFO_FORMAT("Vision atmosphere baked {}x{} toward_sun=({},{},{}) generation_ms={:.3f} model=Hillaire",
                       size.x, size.y, sun.x, sun.y, sun.z, clock.elapse_ms());
        return image;
    }
};

} // namespace vision
