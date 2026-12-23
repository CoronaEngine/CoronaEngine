#include "gpu_kernel.h"
#include OCARINA_SHADER(shaders/channel.slang)

#include <array>
#include <iostream>
#include <stdexcept>

namespace {
ocarina::Uint quantize(const ocarina::Float& value) {
    return ocarina::shader_library::corona_channel::quantizeUnorm(value);
}
}  // namespace

void test_shader_library() {
    using namespace ocarina;
    Kernel kernel = [](BufferVar<float> input, BufferVar<uint> output) {
        const Uint i = dispatch_id();
        output.write(i, quantize(input.read(i)));
    };
    Corona::Gpu::KernelRecorder program{
        compile_kernel(kernel, ::ComputePipeline<>::capabilities(), "corona_quantize_unorm")};
    const std::array values{-0.25f, 0.f, 0.25f, 0.5f, 0.75f, 1.f, 1.25f};
    const std::array expected{0u, 0u, 64u, 128u, 191u, 255u, 255u};
    constexpr auto storage = HardwareBuffer::Usage::StorageBuffer;
    HardwareBuffer input(values, storage), output(values.size(), sizeof(uint), storage);
    HardwareExecutor gpu;
    program.record(gpu, static_cast<uint>(values.size()), input, output);
    gpu.commit().wait();
    std::array<uint, values.size()> actual{};
    if (!output.copyToData(actual) || actual != expected)
        throw std::runtime_error("Ocarina function library returned incorrect UNORM values");
    std::cout << "PASS: typed Slang function library and embedded IR\n";
}
