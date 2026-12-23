#pragma once

#include <core/gpu_kernel.h>

namespace Corona::Systems {
// The bridge supplies a packed float4 per pixel, already display-corrected.
// Record the conversion on the same stream as the overlay and screenshot producer.
class VisionDisplayKernel {
    Gpu::KernelRecorder<void(ocarina::Buffer<ocarina::float4>, ocarina::Texture2D)> kernel_;

    static auto compile() {
        using namespace ocarina;
        ocarina::Kernel copy = [](BufferVar<float4> pixels, Texture2DVar output) {
            const Uint2 p = dispatch_idx().xy();
            const Uint2 size = dispatch_dim().xy();
            $if(p.x < size.x && p.y < size.y) {
                output.write(p, pixels.read(p.y * size.x + p.x));
            };
        };
        copy.function()->set_block_dim(8u, 8u);
        return compile_kernel(copy, ComputePipeline<>::capabilities(), "optics_vision_display");
    }

public:
    VisionDisplayKernel() : kernel_(compile()) {}

    void record(Gpu::Stream& stream, const HardwareBuffer& pixels, const HardwareImage& output,
                uint32_t width, uint32_t height) const {
        kernel_.record(stream, ocarina::make_uint2(width, height), ocarina::Buffer<ocarina::float4>{pixels},
                       ocarina::Texture2D{output, ocarina::PixelStorage::HALF4});
    }
};
}  // namespace Corona::Systems
