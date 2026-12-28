// Vision zero-copy bridge implementation. See vision_zero_copy_bridge.h.

#include "vision_zero_copy_bridge.h"

#include <cstdint>
#include <exception>
#include <core/shared_data_hub.h>
#include <horizon/core/logging.h>

#include "base/mgr/pipeline.h"
#include "base/sensor/frame_buffer.h"
#include "vision_auto_exposure.h"
#include "vision_display_sampling.h"
#include "vision_paper_pass.h"

namespace Corona::Systems::Vision {
namespace {

using namespace ocarina;

constexpr uint kLegacy = 0u, kHableManual = 1u, kHableAuto = 2u, kLegacyAuto = 3u;
constexpr uint kDirectL = 4u;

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
                              Texture2DVar output, Uint2 extent, Uint2 bloom_extent, Float intensity,
                              Float exposure, Uint mode) {
        configure_block(8u, 8u);
        const Uint2 pixel = dispatch_idx().xy();
        $if(any(pixel >= extent)) { $return(); };
        Float3 color = display_detail::load_hdr(hdr, extent, pixel);
        // Preserve the interlaced display codes. The upstream ROR result is
        // already display-referred, so a second tone curve would distort it.
        $if(mode == kDirectL) {
            output.write(pixel, make_float4(linear_to_srgb(color), 1.f));
            $return();
        };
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
        output.write(pixel, make_float4(color, 1.f));
    }};
}

}  // namespace

struct VisionZeroCopyBridge::Shared {
    std::unique_ptr<VisionPaperPass> papers;
    ocarina::GpuBuffer<ocarina::uint2> bloom_half, bloom_quarter, bloom_blur;
    ocarina::GpuBuffer<float> exposure_gain;
    ocarina::Shader<void(Buffer<float4>, Buffer<uint2>, Buffer<uint2>, uint2, uint2, uint)> bloom_shader;
    ocarina::Shader<void(Buffer<float4>, Buffer<uint2>, Buffer<float>, uint2, uint2, float, float, float)> exposure_shader;
    ocarina::Shader<void(Buffer<float4>, Buffer<uint2>, Buffer<float>, Texture2D, uint2, uint2, float, float, uint)> resolve_shader;
};

VisionZeroCopyBridge::VisionZeroCopyBridge() : shared_(std::make_unique<Shared>()) {}
VisionZeroCopyBridge::~VisionZeroCopyBridge() = default;

bool VisionZeroCopyBridge::advance_paper_pair(const CameraDevice& camera, uint64_t integrator_frame) {
    return shared_->papers && shared_->papers->advance(camera, integrator_frame);
}

void VisionZeroCopyBridge::record_paper_frame(::vision::Pipeline& pipeline, const CameraDevice& camera,
                                              const EnvironmentDevice& environment, bool paired) {
    if (!shared_->papers) shared_->papers = std::make_unique<VisionPaperPass>();
    shared_->papers->record(pipeline, camera, environment, paired);
}

bool VisionZeroCopyBridge::fail(const char* reason) {
    ready_ = {};
    failed_ = true;
    CFW_LOG_ERROR(
        "Vision GPU display unavailable: {}. No new frames will be published; "
        "recreate the view to retry.",
        reason);
    return false;
}

bool VisionZeroCopyBridge::render_display(::vision::Pipeline& pipeline, const HardwareImage& target,
                                         float exposure, const VisionDisplayProfile* profile) {
    if (failed_) {
        return false;
    }
    if (!target) {
        return fail("Vision display target has not been initialized");
    }

    auto* fb = pipeline.frame_buffer();
    if (fb == nullptr) {
        return fail("Vision framebuffer is unavailable");
    }

    // Use the framebuffer-selected display source. Normal framebuffers return
    // accumulation/rt; lightfield framebuffers return pixel-sized encoded data.
    auto src = fb->display_source_buffer();
    auto extent = fb->resolution();
    if (shared_->papers && shared_->papers->presented) {
        const auto& pass = *shared_->papers;
        extent = ocarina::make_uint2(pass.size.width, pass.size.height);
        src = ocarina::BufferView<ocarina::float4>{pass.presented};
    }

    const auto info = target.viewInfo();
    const uint64_t pixel_count = uint64_t(extent.x) * extent.y;
    if (extent.x != info.width || extent.y != info.height || src.size() < pixel_count ||
        pixel_count == 0 || pixel_count > UINT32_MAX || info.format != HardwareImage::Format::RGBA16_FLOAT) {
        return fail("Vision display requires a matching RGBA16F target");
    }

    try {
        using namespace ocarina;
        auto& device = pipeline.device();
        auto& display = *shared_;
        uint mode = profile ? (profile->auto_exposure ? kHableAuto : kHableManual) : kLegacy;
        if (!profile && display.papers && display.papers->has_atmosphere) mode = kLegacyAuto;
        if (fb->impl_type() == "directl") mode = kDirectL;
        const bool auto_exposure = mode == kHableAuto || mode == kLegacyAuto;
        // Bloom taps at adjacent subpixels would mix different viewing angles.
        const float intensity = profile && mode != kDirectL && fb->impl_type() != "lightfield"
                                    ? profile->bloom_intensity : 0.f;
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
            CFW_LOG_INFO("Vision output: direct Horizon image {}x{}", extent.x, extent.y);
            display.resolve_shader = device.compile(make_display_resolve_kernel(), "Corona-Vision-ResolveImage");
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
        stream << display.resolve_shader(src, display.bloom_quarter, display.exposure_gain,
                                         Texture2D{target, PixelStorage::HALF4}, extent, bloom_extent,
                                         intensity, exposure, mode).dispatch(extent)
               << commit();
        ready_ = stream.last_submission();
        if (!ready_.data) return fail("Vision display did not submit the resolve pass");

        return true;
    } catch (const std::exception& error) {
        return fail(error.what());
    }
}

}  // namespace Corona::Systems::Vision
