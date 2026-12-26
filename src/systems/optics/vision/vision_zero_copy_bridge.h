#pragma once

// Vision resolves the linear framebuffer directly into the Horizon output image.
#include <core/gpu.h>

#include <memory>

namespace vision {
class Pipeline;
}  // namespace vision

namespace Corona {
struct VisionDisplayProfile;
struct CameraDevice;
struct EnvironmentDevice;
}

namespace Corona::Systems::Vision {

class VisionZeroCopyBridge {
public:
    VisionZeroCopyBridge();
    ~VisionZeroCopyBridge();

    VisionZeroCopyBridge(const VisionZeroCopyBridge&) = delete;
    VisionZeroCopyBridge& operator=(const VisionZeroCopyBridge&) = delete;

    // The caller owns the RGBA16F target and must wait on ready() before
    // consuming it. A failure is latched until view recreation.
    bool render_display(::vision::Pipeline& pipeline, const HardwareImage& target,
                        float exposure, const VisionDisplayProfile* profile);

    // Process every real I-frame, including offline captures with multiple samples.
    void record_paper_frame(::vision::Pipeline&, const CameraDevice&, const EnvironmentDevice&, bool paired);
    bool advance_paper_pair(const CameraDevice&, uint64_t integrator_frame);
    [[nodiscard]] bool has_pending_pair() const;

    [[nodiscard]] const Gpu::Submission& ready() const noexcept { return ready_; }
    [[nodiscard]] bool valid() const noexcept { return ready_.data != nullptr; }
    [[nodiscard]] bool failed() const noexcept { return failed_; }

private:
    bool fail(const char* reason);

    struct Shared;
    std::unique_ptr<Shared> shared_;
    Gpu::Submission ready_;
    bool failed_ = false;
};

}  // namespace Corona::Systems::Vision
