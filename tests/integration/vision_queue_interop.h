#pragma once

#include "dsl/dsl.h"
#include "gpu_runtime/runtime.h"
#include "gpu_kernel.h"

#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>

namespace binding_test {
struct WriteParams {
    ocarina::Buffer<unsigned> data;
    unsigned increment;
};
}
VISION_GPU_PARAMS(binding_test, WriteParams, data, increment) {};

namespace binding_test {
inline void check_shared_submission(ocarina::Device &device) {
    using namespace ocarina;
    auto vision = device.create_stream();
    auto buffer = device.create_buffer<uint>(3, "shared dispatch slice");
    auto middle = buffer.view(1, 1);
    auto checked = device.create_buffer<uint>(1, "engine dispatch result");

    Kernel increment = [](WriteParamsVar p) {
        p.data.write(0u, p.data.read(0u) + p.increment);
    };
    auto shader = device.compile(increment, "vision_shared_dispatch");
    Kernel verify = [](BufferVar<uint> input, BufferVar<uint> output) {
        output.write(0u, input.read(1u) * 2u);
    };
    Corona::Gpu::KernelRecorder recorder{compile_kernel(verify, device.capabilities(), "engine_shared_dispatch")};

    uint initial[] = {11u, 41u, 22u};
    auto upload = buffer.upload(initial);
    initial[1] = 0; // The queued upload must already own a snapshot.
    auto owner = std::make_shared<int>(1);
    std::weak_ptr<int> lifetime = owner;
    vision << std::move(upload) << shader({middle.descriptor(), 1u}).dispatch(1u)
           << retain_until_complete(std::move(owner)) << commit();
    const auto produced = vision.last_submission();
    if (!produced.data || lifetime.expired())
        throw std::runtime_error("Vision submission must retain its owner until completion");

    // The engine reads the full allocation, while the writer saw only its middle element.
    Corona::Gpu::Queue engine;
    engine.wait(produced);
    auto stream = engine.stream();
    if (recorder.record(stream, 1u, buffer.descriptor(), checked.descriptor()) != 1)
        throw std::runtime_error("Expected a single dispatch recorded on the engine stream");
    const auto done = stream << Corona::Gpu::commit();
    if (!done.data || lifetime.expired())
        throw std::runtime_error("Engine submission must depend on the live Vision submission");

    vision.wait(done);
    uint result[3]{}, doubled{};
    vision << checked.download(&doubled) << buffer.download(result) << synchronize() << commit();
    Corona::Gpu::Queue::wait_completed(done);
    Corona::Gpu::Queue::wait_completed(produced);
    if (doubled != 84u)
        throw std::runtime_error("Vision must read 84 from the engine kernel");
    if (result[0] != 11u || result[1] != 42u || result[2] != 22u)
        throw std::runtime_error("The slice write must preserve the adjacent elements [11, 42, 22]");
    if (!lifetime.expired())
        throw std::runtime_error("Completion must release retained owners");
    std::cout << "PASS: Vision -> engine -> Vision, slice [11, 42, 22], doubled 84, owner released\n";
}
} // namespace binding_test
