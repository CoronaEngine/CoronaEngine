#include "gpu_kernel.h"

#include <algorithm>
#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <vector>

namespace {
using namespace ocarina;
using Corona::Gpu::KernelRecorder;
constexpr auto storage = HardwareBuffer::Usage::StorageBuffer;
constexpr uint guard = 0xcdcdcdcdu;

void check(bool passed, const char* error) {
    if (!passed) throw std::runtime_error(error);
}

void split_and_isolate() {
    auto caps = ComputePipeline<>::capabilities();
    // Exercise the native limit on Vulkan devices with 65535 groups. Bound the
    // fixture on devices with larger limits without increasing their capabilities.
    const uint limit = std::min(caps.maxGroupCount[0], 65535u);
    check(limit > 1, "insufficient X workgroup count");
    caps.maxGroupCount[0] = limit;
    const uint count = limit + 1;
    std::vector<uint> words(count + 2, guard);
    HardwareBuffer output(words, storage);
    const Buffer<uint> window{output, 1u, count};
    HardwareExecutor gpu;
    {
        Kernel write = [](BufferVar<uint> out) {
            Uint i = dispatch_id();
            out.write(i, i * 3u + 7u);
        };
        write.function()->set_block_dim(1u);
        Kernel update = [](BufferVar<uint> out) { out.write(0u, out.read(0u) + 29u); };
        update.function()->configure(make_uint3(1u), make_uint3(1u));
        auto first = compile_kernel(write, caps, "recording-split");
        auto last = compile_kernel(update, caps, "recording-update");
        check(first.variant().key == last.variant().key, "expected identical static branch keys");
        KernelRecorder producer{std::move(first)};
        KernelRecorder consumer{std::move(last)};
        check(producer.record(gpu, count, window) == 2, "group limit must produce two parts");
        check(consumer.record(gpu, 0u, window) == 0, "empty fixed-grid invocation");
        check(consumer.record(gpu, make_uint2(1u, 0u), window) == 0, "empty 2D invocation");
        check(consumer.record(gpu, make_uint3(1u, 1u, 0u), window) == 0, "empty 3D invocation");
        check(consumer.record(gpu, 1u, window.view(count - 1u, 1u)) == 1, "last element update");
    }
    // Commands own their pipelines and argument snapshots after the recorders die.
    gpu.commit().wait();
    check(output.copyToData(words), "split readback");
    check(words.front() == guard && words.back() == guard, "split overwrote guard words");
    for (uint i = 0; i < count; ++i)
        check(words[i + 1] == i * 3u + 7u + (i + 1u == count ? 29u : 0u), "split base or pipeline isolation");
}

void host_variants() {
    struct Branch {
        bool enabled{};
        uint evaluations{};
        bool choose() { ++evaluations; return enabled; }
    };
    auto branch = std::make_shared<Branch>();
    Kernel kernel = [branch](BufferVar<uint> out, Uint index) {
        Uint x = index;
        $if(branch->choose()) { x += 20u; }
        $else { x += 10u; }
        out.write(index, x);
    };
    auto program = compile_kernel(kernel, ComputePipeline<>::capabilities(), "recording-branch");
    check(!program.static_variant(), "host branch resolved before dispatch");
    KernelRecorder recorder{std::move(program)};
    std::array<uint, 4> words{guard, guard, guard, guard};
    HardwareBuffer output(words, storage);
    Corona::Gpu::Queue queue;
    auto empty = queue.stream();
    branch->evaluations = 0;
    check(recorder.record(empty, 0u, output, 3u) == 0, "zero work dispatched");
    check(!(empty << Corona::Gpu::commit()).data, "zero work submitted a queue batch");
    auto stream = queue.stream();
    for (uint i = 0; i < 3; ++i) {
        branch->enabled = i == 1u;
        check(recorder.record(stream, 1u, output, i) == 1, "branch part count");
    }
    check(branch->evaluations == 3u, "expected one host branch evaluation per nonempty call");
    auto receipt = stream << Corona::Gpu::commit();
    check(bool(receipt.data), "missing queue submission");
    Corona::Gpu::Queue::wait_completed(receipt);
    check(output.copyToData(words), "branch readback");
    check(words == std::array<uint, 4>{10u, 21u, 12u, guard}, "host variant selection or replay");
}

void indirect_arguments() {
    // Force three tiles with a partial last workgroup. Seven uint4 values exceed
    // inline capacity. The tiny bindless table also needs an argument pointer.
    constexpr uint count = 19u;
    std::array<uint, count> source{};
    for (uint i = 0; i < count; ++i) source[i] = 100u + i;
    HardwareBuffer input(source, storage);
    BindlessArray table;
    const auto slot = table.emplace(input);
    Uint bias;
    Kernel kernel = [&table, slot, &bias](BufferVar<uint> out, Uint4 a, Uint4 b, Uint4 c,
                                         Uint4 d, Uint4 e, Uint4 f, Uint4 g) {
        Uint i = dispatch_id();
        Uint value = table.buffer_var<uint>(slot).read(i);
        out.write(i, value + a.x + b.y + c.z + d.w + e.x + f.y + g.z + bias);
    };
    kernel.function()->set_block_dim(8u);
    auto caps = ComputePipeline<>::capabilities();
    caps.maxGroupCount[0] = 1u;
    auto program = compile_kernel(kernel, caps, "recording-indirect");
    program.set(bias, 11u);
    std::array<uint, count * 2 + 2> result{};
    result.fill(guard);
    HardwareBuffer output(result, storage);
    const Buffer<uint> first{output, 1u, count}, second{output, count + 1u, count};
    std::array<uint4, 7> args{};
    for (uint i = 0; i < args.size(); ++i) args[i] = make_uint4(1u, 2u, 3u, 4u) + i * 4u;
    const auto encoded = std::apply([&](const auto&... p) { return program.encode(count, first, p...); }, args);
    check(encoded.parts.size() == 3 && !encoded.bindings.empty() && !encoded.uniform.empty() &&
          !encoded.arguments.empty() && encoded.address_offset != UINT32_MAX && !encoded.pointers.empty(),
          "test did not exercise all indirect encoding fields");

    HardwareExecutor gpu;
    KernelRecorder recorder{std::move(program)};
    auto record = [&](const auto& dest) {
        const auto n = std::apply([&](const auto&... p) { return recorder.record(gpu, count, dest, p...); }, args);
        check(n == 3, "indirect part count");
    };
    record(first);
    recorder.set(bias, 23u);
    args[6].z += 7u;
    record(second);
    args.fill(make_uint4(0u));
    gpu.commit().wait();
    check(output.copyToData(result), "indirect readback");
    check(result.front() == guard && result.back() == guard, "indirect overwrote guard words");
    constexpr uint sum = 1u + 6u + 11u + 16u + 17u + 22u + 27u;
    for (uint i = 0; i < count; ++i) {
        check(result[1 + i] == source[i] + sum + 11u, "first indirect snapshot");
        check(result[count + 1 + i] == source[i] + sum + 7u + 23u, "second indirect snapshot");
    }
}
} // namespace

void test_kernel_recording() {
    split_and_isolate();
    host_variants();
    indirect_arguments();
    std::cout << "PASS: kernel recording, group splitting, program isolation, host branches and indirect arguments\n";
}
