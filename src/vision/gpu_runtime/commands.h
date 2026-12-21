#pragma once

#include <core/gpu.h>
#include <functional>
#include <variant>
#include <utility>
#include <type_traits>

#if defined(_WIN32)
#ifdef CORONA_GPU_RUNTIME_BUILD
#define CORONA_GPU_API __declspec(dllexport)
#else
#define CORONA_GPU_API __declspec(dllimport)
#endif
#else
#define CORONA_GPU_API
#endif

namespace ocarina {
struct Synchronize {};
struct CommitStream {};
inline Synchronize synchronize() { return {}; }
inline CommitStream commit() { return {}; }

struct Retained {
    std::shared_ptr<const void> owner;
};
template<typename T>
Retained retain_until_complete(std::shared_ptr<T> owner) { return {std::move(owner)}; }

// A batch owns its encoded commands and any host readback until submission.
// Host callbacks are ordered after all preceding device commands.
class CommandBatch {
    friend class Stream;
    using Entry = std::variant<HardwareExecutor::Command, std::function<void()>, Synchronize, Retained>;
    std::vector<Entry> entries_;

public:
    CommandBatch() = default;
    CommandBatch(HardwareExecutor::Command op) { entries_.emplace_back(std::move(op)); }
    bool empty() const { return entries_.empty(); }
    size_t size() const { return entries_.size(); }
    void clear() { entries_.clear(); }
    CommandBatch &operator<<(CommandBatch batch) {
        entries_.insert(entries_.end(), std::make_move_iterator(batch.entries_.begin()),
                        std::make_move_iterator(batch.entries_.end()));
        return *this;
    }
    template<class T> requires std::constructible_from<Entry, T>
    CommandBatch &operator<<(T &&op) {
        entries_.emplace_back(std::forward<T>(op));
        return *this;
    }
    template<class T> void push_back(T &&op) { *this << std::forward<T>(op); }
};

class Stream {
    Corona::Gpu::Queue queue_;
    CommandBatch pending_;
    Corona::Gpu::Submission last_;

public:
    Stream() = default;
    Stream(const Stream &) = delete;
    Stream(Stream &&) = default;
    Stream &operator=(Stream &&) = default;
    const Corona::Gpu::Submission &last_submission() const { return last_; }
    void wait(const Corona::Gpu::Submission &producer) { queue_.wait(producer); }
    template<class T>
    Stream &operator<<(T &&op) {
        pending_ << std::forward<T>(op);
        return *this;
    }
    CORONA_GPU_API Stream &operator<<(CommitStream);
};
} // namespace ocarina
