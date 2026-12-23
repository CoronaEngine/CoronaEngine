#pragma once

#include <Horizon.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <memory>
#include <vector>

namespace Corona::Gpu {
struct Completion {
    ::HardwareExecutor executor;
    std::mutex mutex;
    bool completed{};
    std::vector<std::shared_ptr<const void>> retained;
    ~Completion() { finish(); }
    void retain(std::shared_ptr<const void> owner) {
        std::lock_guard lock(mutex);
        if (!completed) retained.emplace_back(std::move(owner));
    }
    void finish() {
        std::lock_guard lock(mutex);
        if (!completed) {
            executor.wait();
            completed = true;
            retained.clear();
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
struct Commit {};
inline Commit commit() { return {}; }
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
    Stream operator<<(::HardwareExecutor::Command c) {
        auto s = stream();
        s << std::move(c);
        return s;
    }
};
inline Submission Stream::operator<<(Commit) {
    static std::atomic_uint64_t serial{};
    if (commands_.empty()) {
        // An empty native executor has no timeline point to pass to another queue.
        for (const auto& wait : queue_.waits_) Queue::wait_completed(wait);
        queue_.waits_.clear();
        return queue_.in_flight_.empty() ? Submission{} : queue_.in_flight_.back();
    }
    auto state = std::make_shared<Completion>();
    if (!queue_.in_flight_.empty()) queue_.in_flight_.back().wait_on(state->executor);
    for (const auto& s : queue_.waits_) s.wait_on(state->executor);
    for (auto& c : commands_) state->executor << std::move(c);
    state->executor.commit();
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
