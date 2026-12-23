#pragma once

// Vision resolves the linear framebuffer into a shared float4 buffer. The
// engine stores these pixels in an RGBA16F image on the same Horizon device.
#include <gpu.h>

#include <cstdint>

namespace vision {
class Pipeline;
}  // namespace vision

namespace Corona {
struct VisionDisplayProfile;
#ifdef CORONA_PAPER_RENDERING
struct CameraDevice;
struct EnvironmentDevice;
#endif
}

namespace Corona::Systems::Vision {

class VisionZeroCopyBridge {
public:
    VisionZeroCopyBridge() = default;
    ~VisionZeroCopyBridge();

    VisionZeroCopyBridge(const VisionZeroCopyBridge&) = delete;
    VisionZeroCopyBridge& operator=(const VisionZeroCopyBridge&) = delete;

    // Reallocate only on resize. A failure is latched until view recreation.
    bool ensure(::vision::Pipeline& pipeline, uint32_t width, uint32_t height);

#ifdef CORONA_PAPER_RENDERING
    // Process every real I-frame, including offline captures with multiple samples.
    void record_paper_frame(::vision::Pipeline&, const CameraDevice&, const EnvironmentDevice&, bool paired);
    bool advance_paper_pair(const CameraDevice&, uint64_t integrator_frame);
#endif

    // Wait on ready() on the consuming queue before reading pixels().
    bool render_display(::vision::Pipeline& pipeline, float exposure,
                        const VisionDisplayProfile* profile);

    // Helicon's ArrayProxy binds a mutable HardwareBuffer handle.
    [[nodiscard]] HardwareBuffer& pixels() noexcept { return pixels_; }
    [[nodiscard]] const Gpu::Submission& ready() const noexcept { return ready_; }
    [[nodiscard]] bool valid() const noexcept { return valid_; }
    [[nodiscard]] bool failed() const noexcept { return failed_; }
    [[nodiscard]] uint32_t width() const noexcept { return width_; }
    [[nodiscard]] uint32_t height() const noexcept { return height_; }

private:
    void release();
    bool fail(const char* reason);

    struct Shared;
    Shared* shared_ = nullptr;
    HardwareBuffer pixels_;
    Gpu::Submission ready_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool valid_ = false;
    bool failed_ = false;
};

}  // namespace Corona::Systems::Vision
