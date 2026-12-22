#include "systems/common/shader_layouts.h"
#include "systems/optics/vision_display_kernel.h"
#include "corona_spirv/composite.hpp"
#include "corona_spirv/image_readback.hpp"
#include "corona_spirv/optics_composite.hpp"
#include "corona_spirv/optics_ui_warp.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {
using namespace Corona::Gpu::Stages;
namespace spv = Corona::Spirv;
using Pixel = std::array<float, 4>;
constexpr Pixel clear{}, black{0, 0, 0, 1}, halfBlue{0, 0, .5f, .5f};

HardwareImage layer(uint32_t w, uint32_t h) {
    return {w, h, HardwareImage::Format::RGBA16_FLOAT, HardwareImage::Usage::SampledStorageImage};
}

struct Fixture {
    Corona::Systems::VisionDisplayKernel copy;
    Pipeline screenshot{computeStage<ReadbackPush>(spv::image_readback)};
    Pipeline overlay{computeStage<OverlayPush>(spv::optics_composite)};
    Pipeline warp{computeStage<WarpPush>(spv::optics_ui_warp)};
    Pipeline display{computeStage<DisplayPush>(spv::composite)};
    Corona::Gpu::Queue queue;

    HardwareImage upload(Corona::Gpu::Stream& stream, uint32_t w, uint32_t h, const std::vector<Pixel>& data) {
        auto image = layer(w, h);
        HardwareBuffer source(data, HardwareBuffer::Usage::StorageBuffer);
        copy.record(stream, source, image, w, h);
        return image;
    }

    // Follow the production screenshot path across the producer and capture queues.
    void check(const char* name, Corona::Gpu::Stream& stream, const HardwareImage& image,
               uint32_t w, uint32_t h, auto expected, int tolerance = 0) {
        const auto ready = stream << Corona::Gpu::commit();
        HardwareBuffer packed(w * h, sizeof(uint32_t), HardwareBuffer::Usage::StorageBuffer);
        const ReadbackPush params{.width = w, .height = h};
        HardwareExecutor capture;
        ready.wait_on(capture);
        capture << screenshot.dispatch(groups8x8(w, h), parameterBytes(params), bindReadback(image, packed));
        capture.commit().wait();
        std::vector<uint32_t> result(w * h);
        if (!packed.copyToData(result)) throw std::runtime_error("Screenshot readback failed");
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const Pixel ref = expected(x, y);
                for (unsigned c = 0; c < 4; ++c) {
                    const int actual = int((result[y * w + x] >> (8u * c)) & 255u);
                    const int wanted = int(std::lround(255.f * ref[c]));
                    if (std::abs(actual - wanted) > tolerance) {
                        std::cerr << name << " pixel (" << x << ", " << y << ") channel " << c
                                  << " expected " << wanted << ", got " << actual << '\n';
                        throw std::runtime_error("Compute stage mismatch");
                    }
                }
            }
        }
        std::cout << "PASS " << name << ' ' << w << 'x' << h << '\n';
    }

    void copy_pixels(uint32_t w, uint32_t h) {
        std::vector<Pixel> input(w * h);
        for (uint32_t i = 0; i < w * h; ++i)
            input[i] = {float(i & 1u), float((i >> 1) & 1u), .25f, 1.f};
        auto stream = queue.stream();
        const auto image = upload(stream, w, h, input);
        check("Vision copy", stream, image, w, h, [&](auto x, auto y) { return input[y * w + x]; });
    }

    void invalid_pixels() {
        constexpr float inf = std::numeric_limits<float>::infinity();
        constexpr float nan = std::numeric_limits<float>::quiet_NaN();
        auto stream = queue.stream();
        const auto image = upload(stream, 4, 1, {{nan, 1, 1, .25f}, {1, inf, 1, .25f},
                                                 {1, 1, 1, -inf}, {-1, .25f, 2, .75f}});
        check("Non-finite and clamped screenshot", stream, image, 4, 1,
              [](auto x, auto) { return x == 3 ? Pixel{0, .25f, 1, .75f} : black; });
    }

    void in_place(bool stereo) {
        constexpr uint32_t w = 17, h = 9;
        constexpr Pixel red{1, 0, 0, 1}, green{0, 1, 0, 1};
        std::vector<Pixel> input(w * h);
        for (uint32_t i = 0; i < w * h; ++i) input[i] = std::array{clear, halfBlue, green}[i % 3];
        auto stream = queue.stream();
        const auto background = upload(stream, w, h, std::vector<Pixel>(w * h, red));
        const auto foreground = upload(stream, w, h, input);
        const auto warped = layer(w, h);
        if (stereo) {
            const WarpPush calibration{.width = w, .height = h, .pitch = 1, .slant = .25f,
                .phase = .5f, .parallax = 1, .rgb = {0, .25f, .75f, 0}};
            stream << warp.dispatch(groups8x8(w, h), parameterBytes(calibration), bindWarp(foreground, warped));
        }
        const OverlayPush blend{.width = w, .height = h};
        stream << overlay.dispatch(groups8x8(w, h), parameterBytes(blend),
                                   bindOverlay(background, stereo ? warped : foreground));
        check(stereo ? "Stereo in-place" : "Flat in-place", stream, background, w, h, [&](int x, int y) {
            // The selected green phase and slant shift each successive scanline by a half pixel.
            const int step = stereo ? 1 - y % 4 : 0;
            const auto sample = [&](int col) { return input[y * w + std::clamp(col, 0, int(w) - 1)]; };
            const auto a = sample(x + step / 2);
            const auto b = sample(x + step - step / 2);
            return Pixel{1.f - (a[3] + b[3]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2, 1};
        });
    }

    void viewport(Pixel ui, bool opaque, bool encode) {
        constexpr uint32_t w = 17, h = 9;
        auto stream = queue.stream();
        const auto scene = upload(stream, 2, 1, {{0, .5f, 0, 1}, {1, .5f, 0, 1}});
        const auto foreground = upload(stream, 1, 1, {ui});
        const auto output = layer(w, h);
        const DisplayPush p{.width = w, .height = h, .bgWidth = 2, .bgHeight = 1, .fgWidth = 1, .fgHeight = 1,
            .viewportX = 2, .viewportY = 1, .viewportWidth = 13, .viewportHeight = 7,
            .opaque = opaque, .encodeSrgb = encode};
        stream << display.dispatch(groups8x8(w, h), parameterBytes(p), bindDisplay(scene, foreground, output));
        check(opaque ? "Opaque UI" : encode ? "UNORM viewport" : "Linear viewport", stream, output, w, h,
              [&](int x, int y) {
                  Pixel expected{0, 0, ui[2], 1};
                  if (!opaque && x >= 2 && x < 15 && y >= 1 && y < 8) {
                      // Red interpolates between black and white in linear space. Green is sRGB 0.5.
                      expected[0] = std::clamp((x - 1.5f) * 2.f / 13.f - .5f, 0.f, 1.f) * (1.f - ui[3]);
                      expected[1] = .21404114f * (1.f - ui[3]);
                  }
                  if (encode) {
                      for (int c = 0; c < 3; ++c)
                          expected[c] = expected[c] <= .0031308f ? 12.92f * expected[c]
                              : 1.055f * std::pow(expected[c], 1.f / 2.4f) - .055f;
                  }
                  return expected;
              }, 1); // Allow half-float rounding before UNORM packing.
    }
};
}  // namespace

int main() try {
    Fixture test;
    test.copy_pixels(1, 1);
    test.copy_pixels(17, 9);
    test.copy_pixels(127, 73);
    test.invalid_pixels();
    test.in_place(false);
    test.in_place(true);
    test.viewport(clear, false, false);
    test.viewport(halfBlue, false, true);
    test.viewport(halfBlue, true, false);
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
