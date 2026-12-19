#pragma once

/// One mailbox between the editor page and the host-owned runtime service.
///
/// The page posts an opaque name plus a JSON payload; the runtime takes it, does the work and
/// settles a result; the page collects settled results. Nothing here knows a single signal
/// name - that is the point. Adding editor functionality must not add a C++ function, so the
/// names live in the runtime (`embedded_python/signals.py`), not in this table.
///
/// This is editor/host state, not engine state. The engine only sees the host-service callback
/// boundary in `host_signals.h`.
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Corona::Editor {

struct SignalRequest {
    std::uint64_t id{0};
    std::string name;
    std::string payload;
};

struct SignalResult {
    std::uint64_t id{0};
    bool ok{false};
    std::string json;
};

class SignalMailbox {
   public:
    /// A full queue refuses the post instead of growing without bound.
    static constexpr std::size_t kQueueCapacity = 64;
    static constexpr std::size_t kResultCapacity = 256;

    static SignalMailbox& instance() {
        static SignalMailbox mailbox;
        return mailbox;
    }

    /// Queue one signal; returns its id, or 0 when the queue is full.
    std::uint64_t post(std::string name, std::string payload) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_.size() >= kQueueCapacity) {
            return 0;
        }
        const std::uint64_t id = ++next_id_;
        pending_.push_back(SignalRequest{id, std::move(name), std::move(payload)});
        return id;
    }

    /// The oldest queued request, or nothing when the runtime has no work.
    std::optional<SignalRequest> take() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (pending_.empty()) {
            return std::nullopt;
        }
        SignalRequest request = std::move(pending_.front());
        pending_.pop_front();
        return request;
    }

    /// Record a result for the page to collect. A full result table drops the oldest entry.
    void settle(std::uint64_t id, bool ok, std::string json) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (results_.size() >= kResultCapacity) {
            results_.erase(results_.begin());
        }
        results_[id] = SignalResult{id, ok, std::move(json)};
    }

    /// Results the page has not collected yet; reading empties the table.
    std::vector<SignalResult> drain_results() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<SignalResult> drained;
        drained.reserve(results_.size());
        for (auto& entry : results_) {
            drained.push_back(std::move(entry.second));
        }
        results_.clear();
        return drained;
    }

    [[nodiscard]] std::size_t pending() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return pending_.size();
    }

   private:
    SignalMailbox() = default;

    mutable std::mutex mutex_;
    std::uint64_t next_id_{0};
    std::deque<SignalRequest> pending_;
    std::map<std::uint64_t, SignalResult> results_;
};

}  // namespace Corona::Editor
