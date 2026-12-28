// DirectL returns final interlaced RGB. This framebuffer stores linear samples
// for the Vision display bridge, and lets Vision apply its normal sRGB transfer.
#include "base/sensor/frame_buffer.h"
#include "base/mgr/pipeline.h"
#include "base/mgr/scene.h"
#include "gpu_runtime/runtime.h"

namespace vision {
using namespace ocarina;

class DirectLFrameBuffer final : public FrameBuffer {
    Shader<void(Buffer<float4>, Texture2D)> present_;

public:
    DirectLFrameBuffer() = default;
    explicit DirectLFrameBuffer(const FrameBufferDesc &desc) : FrameBuffer(desc) {
        set_enable_accumulation(false);
    }
    VS_MAKE_PLUGIN_NAME_FUNC

    void prepare() noexcept override {
        // The OptiX backend owns ray/visibility storage. Avoid allocating a
        // second path tracer's primary rays on the Vulkan adapter.
        FrameBuffer::prepare(false);
        prepare_rt_buffer();
    }
    void update_resolution(uint2 res) noexcept override {
        resize(res);
        update_screen_window();
        reset_rt_buffer();
        if (view_texture_.valid()) prepare_view_texture();
    }
    void compile() noexcept override {
        compile_gamma();
        Kernel k = [&](BufferVar<float4> src, Texture2DVar out) {
            out.write(dispatch_idx().xy(), src.read(dispatch_id()));
        };
        present_ = device().compile(k, "DirectL_interlaced_present");
    }
    [[nodiscard]] CommandBatch render_final(uint) const noexcept override {
        CommandBatch commands;
        if (!pipeline()->linear_display_only())
            commands << present_(rt_buffer_.view(), view_texture_).dispatch(resolution());
        return commands;
    }
    RayState custom_generate_ray(const Sensor *sensor, const SensorSample &ss) const noexcept override {
        return sensor->generate_ray(ss);
    }
};
}  // namespace vision

VS_MAKE_CLASS_CREATOR(vision::DirectLFrameBuffer)
