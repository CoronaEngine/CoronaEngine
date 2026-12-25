#pragma once

#include <Horizon.h>
#include <core/gpu_audit.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <memory>
#include <vector>

namespace Corona::Gpu {
using Owners = std::vector<std::shared_ptr<const void>>;
struct Completion {
    ::HardwareExecutor executor;
    std::mutex mutex;
    bool completed{};
    // Host-only entries can also extend the latest submission on an empty flush.
    std::shared_ptr<Owners> retained;
    void retain(Owners owners) {
        std::lock_guard lock(mutex);
        if (!completed)
            for (auto& owner : owners) retained->push_back(std::move(owner));
    }
    void finish() {
        std::lock_guard lock(mutex);
        if (!completed) {
            executor.wait();
            completed = true;
            retained.reset();
        }
    }
};
struct Submission {
    uint64_t serial{};
    std::shared_ptr<Completion> data;

    void wait_on(HardwareExecutor& consumer) const {
        if (!data) return;
        std::lock_guard lock(data->mutex);
        consumer.wait(&data->executor);
    }
};
class Queue;
struct Commit { Owners retained; };
inline Commit commit(Owners retained = {}) { return {std::move(retained)}; }
class Stream {
    Queue& queue_;
    std::vector<::HardwareExecutor::Command> commands_;

   public:
    explicit Stream(Queue& q) : queue_(q) {}
    Stream& operator<<(::HardwareExecutor::Command c) {
        commands_.push_back(std::move(c));
        return *this;
    }
    Submission operator<<(Commit);
};
class Queue {
    friend class Stream;
    std::vector<Submission> waits_;
    std::deque<Submission> in_flight_;

   public:
    Stream stream() { return Stream(*this); }
    void wait(const Submission& s) {
        if (s.data) waits_.push_back(s);
    }
    static void wait_completed(const Submission& s) {
        if (s.data) s.data->finish();
    }
    static void wait_idle(const Submission& s) { wait_completed(s); }
    // A producer can still hold our read receipt after this queue retires.
    // Release deferred command resources here, on the owning thread.
    void drain() {
        for (const auto& submission : in_flight_) wait_completed(submission);
        in_flight_.clear();
    }
    Stream operator<<(::HardwareExecutor::Command c) {
        auto s = stream();
        s << std::move(c);
        return s;
    }
};
inline Submission Stream::operator<<(Commit batch) {
    static std::atomic_uint64_t serial{};
    if (commands_.empty()) {
        // An empty native executor has no timeline point to pass to another queue.
        for (const auto& wait : queue_.waits_) Queue::wait_completed(wait);
        queue_.waits_.clear();
        if (queue_.in_flight_.empty()) return {};
        auto& previous = queue_.in_flight_.back();
        if (!batch.retained.empty()) previous.data->retain(std::move(batch.retained));
        return previous;
    }
    auto state = std::make_shared<Completion>();
    if (!queue_.in_flight_.empty()) queue_.in_flight_.back().wait_on(state->executor);
    for (const auto& s : queue_.waits_) s.wait_on(state->executor);
    for (auto& c : commands_) state->executor << std::move(c);
    // Hand off before the first native submit. A later queue operation or
    // wait can fail while the new batch is already executing.
    state->retained = std::make_shared<Owners>(std::move(batch.retained));
    Audit::record_commit();
    state->executor.commit(state->retained);
    Submission result{++serial, state};
    queue_.in_flight_.push_back(result);
    queue_.waits_.clear();
    commands_.clear();
    if (queue_.in_flight_.size() > 2) {
        queue_.in_flight_.front().data->finish();
        queue_.in_flight_.pop_front();
    }
    return result;
}
}  // namespace Corona::Gpu
