#include "gpu_submission_batch.h"

#include <array>
#include <iostream>

using namespace Corona::Systems;

int main() {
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
