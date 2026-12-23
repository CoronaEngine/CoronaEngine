#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

#include <Horizon.h>
#include "gpu_performance.h"

namespace Corona::Systems {

class GpuSubmissionBatch;

// A pending device view is usable only by the batch that recorded its producer.
// Shared ownership also keeps this guard alive when a pipeline is destroyed
// before its batch, without leaving dangling callbacks into the pipeline.
struct GpuSubmissionState {
    bool poisoned{};
    GpuSubmissionBatch* owner{};

    void check(GpuSubmissionBatch* expected = nullptr) const {
        if (poisoned) throw std::runtime_error("GPU submission state is unconfirmed");
        if (owner && owner != expected)
            throw std::logic_error("GPU submission state belongs to a pending batch");
    }
};

// Records dependent compute/copy work until a CPU consumer needs its result.
// Callers must keep host upload contents immutable until flush() returns and
// retain their kernel objects through recording and execution. Horizon retains
// the buffer resources referenced by the recorded commands/submission.
class GpuSubmissionBatch {
   public:
    GpuSubmissionBatch() = default;
    GpuSubmissionBatch(const GpuSubmissionBatch&) = delete;
    GpuSubmissionBatch& operator=(const GpuSubmissionBatch&) = delete;
    GpuSubmissionBatch(GpuSubmissionBatch&&) = delete;
    GpuSubmissionBatch& operator=(GpuSubmissionBatch&&) = delete;

    ~GpuSubmissionBatch() {
        // Never execute abandoned commands implicitly: CPU publication may
        // already have failed or shutdown may be in progress.
        abandon();
    }

    [[nodiscard]] HardwareExecutor& record(std::shared_ptr<GpuSubmissionState> state) {
        if (failed_) throw std::runtime_error("GPU submission batch is unconfirmed");
        if (!state) throw std::invalid_argument("GPU submission batch requires an ownership state");
        state->check(this);
        if (!stream_) stream_.emplace();
        if (state->owner != this) {
            // Allocate before claiming ownership so allocation failure cannot
            // leave a state referring to a batch that does not track it.
            participants_.push_back(state);
            state->owner = this;
        }
        return *stream_;
    }

    // Every upload occupies its own slot until GPU completion. Subsequent
    // flushes reuse slot capacities, avoiding both in-flight staging writes
    // and per-step buffer allocation for a stable workload.
    [[nodiscard]] HardwareBuffer upload(std::span<const std::byte> bytes) {
        if (failed_) throw std::runtime_error("GPU submission batch is unconfirmed");
        if (participants_.empty())
            throw std::logic_error("GPU submission upload requires a recorded participant");
        for (const auto& state : participants_) state->check(this);
        if (bytes.empty()) return {};
        if (upload_cursor_ == uploads_.size()) uploads_.emplace_back();
        auto& slot = uploads_[upload_cursor_];
        if (!slot || slot.getElementSize() < bytes.size()) {
            const auto size = std::max<std::uint64_t>(256, bytes.size());
            if (size > (uint64_t{1} << 31)) throw std::length_error("GPU submission upload is too large");
            slot = HardwareBuffer(static_cast<uint32_t>(std::bit_ceil(size)), HardwareBuffer::Usage::StorageBuffer);
        }
        if (!slot.copyFromData(bytes.data(), bytes.size())) throw std::runtime_error("GPU submission batch upload failed");
        ++upload_cursor_;
        return slot;
    }

    // True means a recorded batch was committed and waited for. A successful
    // flush leaves this object reusable for the next CPU-consumption boundary.
    [[nodiscard]] bool flush() {
        if (failed_) throw std::runtime_error("GPU submission batch is unconfirmed");
        if (participants_.empty()) return false;
        GpuPerformance::Scope performance{"batch.flush"};
        try {
            for (const auto& state : participants_) state->check(this);
            {
                GpuPerformance::OperationScope timing{GpuPerformance::Operation::Commit};
                stream_->commit();
            }
            ++submissions_;
            ++waits_;
            {
                GpuPerformance::OperationScope timing{GpuPerformance::Operation::Wait};
                stream_->wait();
            }
            release_participants(false);
            upload_cursor_ = 0;
            return true;
        } catch (...) {
            // Recording guards may poison just one participant. Since the
            // state transition is shared, every participant becomes unusable.
            failed_ = true;
            release_participants(true);
            stream_.reset();
            throw;
        }
    }

    [[nodiscard]] std::uint64_t submission_count() const noexcept { return submissions_; }
    [[nodiscard]] std::uint64_t wait_count() const noexcept { return waits_; }

    // A step guard invokes this on an early return or exception. A completed
    // batch is untouched; abandoning pending state permanently rejects reuse.
    void abandon() noexcept {
        if (participants_.empty()) return;
        failed_ = true;
        release_participants(true);
        stream_.reset();
    }

   private:
    void release_participants(bool poison) noexcept {
        for (const auto& state : participants_) {
            if (poison) state->poisoned = true;
            state->owner = nullptr;
        }
        participants_.clear();
    }

    std::optional<HardwareExecutor> stream_;
    std::vector<std::shared_ptr<GpuSubmissionState>> participants_;
    std::vector<HardwareBuffer> uploads_;
    std::size_t upload_cursor_{};
    std::uint64_t submissions_{}, waits_{};
    bool failed_{};
};

}  // namespace Corona::Systems
