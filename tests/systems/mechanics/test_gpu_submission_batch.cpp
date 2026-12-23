#include "gpu_submission_batch.h"
#include "gpu_repeated_kernel.h"

#include <algorithm>
#include <vector>

#include <array>
#include <iostream>

using namespace Corona::Systems;

namespace {
void check_deferred_grid() {
    using namespace ocarina;
    const auto limit = ::ComputePipeline<>::capabilities().maxGroupCount[0];
    const auto groups = std::min<std::uint32_t>(65535u, limit);
    const std::uint32_t count = 64u * groups + 1u;
    constexpr std::uint32_t guard = 0xcafebabe;
    constexpr auto storage = HardwareBuffer::Usage::StorageBuffer;
    std::vector<std::uint32_t> words(count + 64, guard);
    HardwareBuffer output(words, storage);
    GpuSubmissionBatch batch;
    auto state = std::make_shared<GpuSubmissionState>();
    std::weak_ptr<GpuSubmissionState> observer = state;
    GpuPerformance::Capture capture;
    GpuPerformance::reset();
    {
        MechanicsKernel<Buffer<uint>, Buffer<uint>> writer;
        writer.compile("mechanics-deferred-grid", [](BufferVar<uint> src, BufferVar<uint> dst) {
            const Uint i = dispatch_id();
            dst.write(i, src.read(0u, false) + i, false);
        });
        HardwareBuffer input(std::array<std::uint32_t, 1>{17u}, storage);
        auto& stream = batch.record(state);
        GpuPerformance::Scope stage{"deferred-grid"};
        writer.record(stream, 0u, input, output);
        writer.record(stream, count, input, output);
    }
    // The recorded commands must own their argument snapshots, input buffer
    // and pipeline after all three original handles leave scope.
    state.reset();
    const auto parts = GpuPerformance::snapshot().at("deferred-grid").dispatches;
    if (parts != (groups == limit ? 2u : 1u) || observer.expired() ||
        !batch.flush() || !observer.expired() || batch.flush() ||
        batch.submission_count() != 1 || batch.wait_count() != 1 || !output.copyToData(words))
        throw std::runtime_error("deferred grid ownership or submission mismatch");
    for (std::uint32_t i = 0; i < words.size(); ++i) {
        if (words[i] != (i < count ? 17u + i : guard))
            throw std::runtime_error("incorrect grid offset or unguarded last group");
    }
}

void check_repeated_pass() {
    using namespace ocarina;
    constexpr auto usage = HardwareBuffer::Usage::StorageBuffer;
    HardwareBuffer first(std::array<float, 2>{1.f, 2.f}, usage);
    HardwareBuffer second(std::array<float, 2>{3.f, 4.f}, usage);
    HardwareBuffer output(std::array<float, 2>{0.f, 0.f}, usage);
    RepeatedMechanicsKernel<Buffer<float>, Buffer<float>, float> add;
    add.compile("mechanics-repeated-add", [](BufferVar<float> in, BufferVar<float> out, Float scale) {
        const auto i = dispatch_id();
        out.write(i, out.read(i, false) + in.read(i, false) * scale, false);
    });
    HardwareExecutor stream;
    auto check = [&](float a, float b) {
        std::array<float, 2> actual{};
        stream.commit().wait();
        if (!output.copyToData(actual) || actual != std::array{a, b})
            throw std::runtime_error("stale repeated dispatch arguments");
    };
    add.record(stream, 0, 2, first, output, 2.f);
    add.record(stream, 1, 1, second, output, 1.f);
    check(5.f, 4.f);
    // Same bindings with new data must consume the updated buffer contents.
    const std::array<float, 2> replacement{5.f, 6.f};
    if (!first.copyFromData(replacement.data(), sizeof(replacement)))
        throw std::runtime_error("failed to update input");
    add.record(stream, 0, 2, first, output, 2.f);
    add.record(stream, 1, 1, second, output, 1.f);
    check(18.f, 16.f);
    // Change one key component at a time, before committing any of the passes.
    add.record(stream, 0, 2, first, output, 1.f);
    add.record(stream, 0, 2, second, output, 1.f);
    add.record(stream, 0, 1, second, output, 1.f);
    check(29.f, 26.f);
}

void check_failed_batch() {
    GpuSubmissionBatch batch;
    auto a = std::make_shared<GpuSubmissionState>();
    auto b = std::make_shared<GpuSubmissionState>();
    (void)batch.record(a);
    (void)batch.record(b);
    a->poisoned = true;
    auto must_reject = [](auto action) {
        try { action(); }
        catch (const std::runtime_error&) { return; }
        throw std::runtime_error("unconfirmed commands reused");
    };
    must_reject([&] { (void)batch.flush(); });
    must_reject([&] { (void)batch.record(std::make_shared<GpuSubmissionState>()); });
    must_reject([&] { (void)batch.flush(); });
    GpuSubmissionBatch fresh;
    must_reject([&] { (void)fresh.record(b); });
    if (a->owner || b->owner || !b->poisoned || batch.submission_count() || batch.wait_count())
        throw std::runtime_error("unconfirmed participants were published");
}
}  // namespace

int main() {
    check_deferred_grid();
    check_repeated_pass();
    check_failed_batch();
    GpuSubmissionBatch batch;
    auto state = std::make_shared<GpuSubmissionState>();
    std::array<uint32_t, 2> actual{};
    HardwareBuffer readback(actual, HardwareBuffer::Usage::StorageBuffer);

    // Two uploads recorded before one submission must occupy distinct staging slots.
    for (const uint32_t first : {11u, 21u}) {
        auto& executor = batch.record(state);
        const std::array<uint32_t, 2> expected{first, first + 1};
        for (size_t i = 0; i < expected.size(); ++i) {
            auto source = batch.upload(std::as_bytes(std::span(expected).subspan(i, 1)));
            executor << source.copyTo(readback, 0, i * sizeof(uint32_t), sizeof(uint32_t));
        }
        if (!batch.flush() || state->owner || !readback.copyToData(actual) || actual != expected) {
            std::cerr << "Batch failed to publish both uploads before staging reuse\n";
            return 1;
        }
    }

    {
        GpuSubmissionBatch abandoned;
        auto& executor = abandoned.record(state);
        const std::array<uint32_t, 2> discarded{};
        auto source = abandoned.upload(std::as_bytes(std::span(discarded)));
        executor << source.copyTo(readback, 0, 0, sizeof(discarded));
    }
    if (state->owner || !state->poisoned || !readback.copyToData(actual) ||
        actual != std::array<uint32_t, 2>{21, 22}) {
        std::cerr << "Abandoning a batch must release its participants and discard queued commands\n";
        return 1;
    }
}
