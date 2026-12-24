// Vision zero-copy bridge implementation. See vision_zero_copy_bridge.h.

#include "vision_zero_copy_bridge.h"
#include "vision_shared_buffer.h"

#include <stdexcept>
#include <core/shared_data_hub.h>
#include <horizon/core/logging.h>

#include "base/mgr/pipeline.h"
#include "base/sensor/frame_buffer.h"
#include "vision_auto_exposure.h"
#include "vision_display_sampling.h"
#ifdef CORONA_PAPER_RENDERING
#include "vision_paper_pass.h"
#include <cstdlib>
#include <string_view>
#endif

namespace Corona::Systems::Vision {
namespace {

using namespace ocarina;

constexpr uint kLegacy = 0u, kHableManual = 1u, kHableAuto = 2u, kLegacyAuto = 3u;

Float3 aces_filmic(const Float3& x) {
    return clamp((x * (2.51f * x + 0.03f)) / (x * (2.43f * x + 0.59f) + 0.14f), 0.f, 1.f);
}

Float3 hable_uc2(const Float3& x) {
    constexpr float a = 0.22f, b = 0.30f, c = 0.10f, d = 0.20f, e = 0.01f, f = 0.30f;
    return ((x * (a * x + c * b) + d * e) / (x * (a * x + b) + d * f)) - e / f;
}

Float3 linear_to_srgb(const Float3& color) {
    const Float3 c = clamp(color, 0.f, 1.f);
    return select(c >= 0.0031308f, 1.055f * pow(c, make_float3(1.f / 2.4f)) - 0.055f, c * 12.92f);
}

auto make_display_resolve_kernel() {
    return ocarina::Kernel{[](BufferVar<float4> hdr, BufferVar<uint2> bloom, BufferVar<float> meter,
                              BufferVar<float4> output, Uint2 extent, Uint2 bloom_extent, Float intensity,
                              Float exposure, Uint mode) {
        configure_block(8u, 8u);
        const Uint2 pixel = dispatch_idx().xy();
        $if(any(pixel >= extent)) { $return(); };
        Float3 color = display_detail::load_hdr(hdr, extent, pixel);
        $if((mode == kLegacy) || (mode == kLegacyAuto)) {
            Float gain = exposure;
            $if(mode == kLegacyAuto) {
                // Convert the Hable meter's 0.042 target to middle grey before
                // the legacy curve. Keep dim scenes and exposure compensation.
                gain *= min(1.f, meter.read(0u) * (0.18f / 0.042f));
            };
            color = linear_to_srgb(aces_filmic(1.f - exp(-color * gain)));
        }
        $else {
            $if(intensity > 0.f) {
                color = display_detail::composite_bloom(color, pixel, extent, bloom, bloom_extent, intensity);
            };
            Float gain = exposure;
            $if(mode == kHableAuto) { gain *= meter.read(0u); };
            color = linear_to_srgb(hable_uc2(color * gain * 2.f) / hable_uc2(make_float3(11.2f)));
        };
        output.write(pixel.y * extent.x + pixel.x, make_float4(color, 1.f));
    }};
}

}  // namespace

struct VisionZeroCopyBridge::Shared {
#ifdef CORONA_PAPER_RENDERING
    std::unique_ptr<VisionPaperPass> papers;
#endif
    ocarina::GpuBuffer<ocarina::float4> output;
    ocarina::GpuBuffer<ocarina::uint2> bloom_half, bloom_quarter, bloom_blur;
    ocarina::GpuBuffer<float> exposure_gain;
    ocarina::Shader<void(Buffer<float4>, Buffer<uint2>, Buffer<uint2>, uint2, uint2, uint)> bloom_shader;
    ocarina::Shader<void(Buffer<float4>, Buffer<uint2>, Buffer<float>, uint2, uint2, float, float, float)> exposure_shader;
    ocarina::Shader<void(Buffer<float4>, Buffer<uint2>, Buffer<float>, Buffer<float4>, uint2, uint2, float, float, uint)> resolve_shader;
};

#ifdef CORONA_PAPER_RENDERING
bool VisionZeroCopyBridge::advance_paper_pair(const CameraDevice& camera, uint64_t integrator_frame) {
    return shared_ && shared_->papers && shared_->papers->advance(camera, integrator_frame);
}

void VisionZeroCopyBridge::record_paper_frame(::vision::Pipeline& pipeline, const CameraDevice& camera,
                                              const EnvironmentDevice& environment, bool paired) {
    if (!shared_) shared_ = new Shared;
    if (!shared_->papers) shared_->papers = std::make_unique<VisionPaperPass>();
    shared_->papers->record(pipeline, camera, environment, paired);
}
#endif

VisionZeroCopyBridge::~VisionZeroCopyBridge() {
    release();
    delete shared_;
}

void VisionZeroCopyBridge::release() {
    ready_ = {};
    pixels_ = {};
    if (shared_) shared_->output = {};
    valid_ = false;
}

bool VisionZeroCopyBridge::fail(const char* reason) {
    valid_ = false;
    failed_ = true;
    CFW_LOG_ERROR(
        "Vision GPU display unavailable: {}. No new frames will be published; "
        "recreate the view to retry.",
        reason);
    return false;
}

bool VisionZeroCopyBridge::ensure(::vision::Pipeline& pipeline, uint32_t width, uint32_t height) {
    if (failed_) {
        return false;
    }
    if (valid_ && width == width_ && height == height_) {
        return true;
    }

    release();

    if (width == 0 || height == 0) {
        return fail("shared buffer dimensions must be nonzero");
    }

    try {
        ocarina::Device& device = pipeline.device();
        const uint64_t pixel_count = static_cast<uint64_t>(width) * height;
        if (pixel_count > UINT32_MAX) throw std::length_error("Vision display exceeds shader indexing range");
        if (!shared_) shared_ = new Shared;
        shared_->output = device.create_buffer<ocarina::float4>(pixel_count, "VisionZeroCopyBridge::display");
        pixels_ = shared_vision_buffer(shared_->output);

        width_ = width;
        height_ = height;
        valid_ = true;
        CFW_LOG_INFO("Vision output: shared Horizon buffer {}x{}", width, height);
        return true;
    } catch (const std::exception& error) {
        release();
        return fail(error.what());
    }
}

bool VisionZeroCopyBridge::render_display(::vision::Pipeline& pipeline, float exposure,
                                         const VisionDisplayProfile* profile) {
    if (failed_) {
        return false;
    }
    if (!valid_) {
        return fail("shared buffer has not been initialized");
    }

    auto* fb = pipeline.frame_buffer();
    if (fb == nullptr) {
        return fail("Vision framebuffer is unavailable");
    }

    // Use the framebuffer-selected display source. Normal framebuffers return
    // accumulation/rt; lightfield framebuffers return pixel-sized encoded data.
    auto src = fb->display_source_buffer();
    auto source_size = fb->resolution();
#ifdef CORONA_PAPER_RENDERING
    if (shared_->papers && shared_->papers->presented) {
        const auto& pass = *shared_->papers;
        source_size = ocarina::make_uint2(pass.size.width, pass.size.height);
        src = ocarina::BufferView<ocarina::float4>{pass.presented};
    }
#endif

    const uint64_t pixel_count = static_cast<uint64_t>(width_) * static_cast<uint64_t>(height_);
    if (source_size.x != width_ || source_size.y != height_ ||
        src.size() < pixel_count) {
        return fail("Vision display source does not match the shared buffer extent");
    }

    try {
        using namespace ocarina;
        auto& device = pipeline.device();
        auto& display = *shared_;
        const uint2 extent = make_uint2(width_, height_);
        uint mode = profile ? (profile->auto_exposure ? kHableAuto : kHableManual) : kLegacy;
#ifdef CORONA_PAPER_RENDERING
        // Fixed-exposure captures can compare lighting without changing the display curve.
        static const bool fixed = [] {
            const auto* value = std::getenv("CORONA_HILLAIRE_EXPOSURE");
            return value && std::string_view(value) == "fixed";
        }();
        if (!fixed && !profile && display.papers && display.papers->has_atmosphere) mode = kLegacyAuto;
#endif
        const bool auto_exposure = mode == kHableAuto || mode == kLegacyAuto;
        const float intensity = profile ? profile->bloom_intensity : 0.f;
        const bool bloom = intensity > 0.f;
        if (profile) exposure = profile->exposure_gain;

        const uint2 half_extent = (extent + 1u) / 2u;
        const uint2 bloom_extent = (half_extent + 1u) / 2u;
        const auto ensure_bloom_buffer = [&](GpuBuffer<uint2>& buffer, uint2 size, const char* name) {
            const uint64_t count = uint64_t(size.x) * size.y;
            if (buffer.size() < count) buffer = device.create_buffer<uint2>(count, name);
        };
        if (bloom) {
            ensure_bloom_buffer(display.bloom_half, half_extent, "Vision Bloom Half");
            ensure_bloom_buffer(display.bloom_quarter, bloom_extent, "Vision Bloom Quarter");
            ensure_bloom_buffer(display.bloom_blur, bloom_extent, "Vision Bloom Blur");
            if (!display.bloom_shader.has_function()) {
                display.bloom_shader = device.compile(display_detail::make_vision_bloom_kernel(), "Corona-Vision-Bloom");
            }
        } else {
            ensure_bloom_buffer(display.bloom_quarter, make_uint2(1u), "Vision Bloom Quarter");
        }
        if (display.exposure_gain.size() == 0u) {
            display.exposure_gain = device.create_buffer<float>(1u, "Vision Exposure Gain");
        }
        if (auto_exposure && !display.exposure_shader.has_function()) {
            display.exposure_shader = device.compile(make_vision_auto_exposure_kernel(), "Corona-Vision-Exposure");
        }
        if (!display.resolve_shader.has_function()) {
            display.resolve_shader = device.compile(make_display_resolve_kernel(), "Corona-Vision-Resolve");
        }

        auto& stream = pipeline.stream();
        if (bloom) {
            const auto& filter = display.bloom_shader;
            stream << filter(src, display.bloom_quarter, display.bloom_half, extent, half_extent, 0u).dispatch(half_extent)
                   << filter(src, display.bloom_half, display.bloom_quarter, half_extent, bloom_extent, 1u).dispatch(bloom_extent)
                   << filter(src, display.bloom_quarter, display.bloom_blur, bloom_extent, bloom_extent, 2u).dispatch(bloom_extent)
                   << filter(src, display.bloom_blur, display.bloom_quarter, bloom_extent, bloom_extent, 3u).dispatch(bloom_extent);
        }
        if (auto_exposure) {
            stream << display.exposure_shader(src, display.bloom_quarter, display.exposure_gain,
                                              extent, bloom_extent, intensity,
                                              profile ? profile->minimum_auto_gain : 0.f,
                                              profile ? profile->maximum_auto_gain : 1.f).dispatch(64u);
        }
        stream << display.resolve_shader(src, display.bloom_quarter, display.exposure_gain, display.output,
                                         extent, bloom_extent, intensity, exposure, mode).dispatch(extent)
               << commit();
        ready_ = stream.last_submission();
        if (!ready_.data) return fail("Vision display did not submit the resolve pass");

        return true;
    } catch (const std::exception& error) {
        return fail(error.what());
    }
}

}  // namespace Corona::Systems::Vision
