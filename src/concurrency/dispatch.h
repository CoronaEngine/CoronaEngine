#pragma once

#include <concurrency/dispatch/queue.h>
#include <concurrency/dispatch/inbox.h>
#include <concurrency/dispatch/task_completion.h>
#include <concurrency/dispatch/progress.h>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

namespace Corona::Dispatch {

template<class T>
using Reply = std::shared_ptr<TaskCompletion<T>>;

template<class T>
[[nodiscard]] Reply<T> make_reply() {
    static std::atomic<std::uint64_t> sequence{0};
    return std::make_shared<TaskCompletion<T>>(sequence.fetch_add(1, std::memory_order_relaxed) + 1);
}

template<class Command, class Key, CoalescePolicy Policy>
[[nodiscard]] bool post(Queue<Command, Key, Policy>& queue, Command command) {
    return queue.push(std::move(command));
}

namespace detail {
// Separate producer ownership lets a discarded command wake the caller even
// if the receiver still holds its handle. Nothing is allocated for post().
template<class T>
Reply<T> sender(const Reply<T>& receiver) {
    return Reply<T>(receiver.get(), [receiver](TaskCompletion<T>*) {
        receiver->settle_failure("request dropped");
    });
}
}  // namespace detail

// A request must never be coalesced. A caller can reserve the receiver before
// enqueueing if its owner needs to register an externally visible handle first.
template<class Command, class Key>
[[nodiscard]] auto submit(Queue<Command, Key, CoalescePolicy::Fifo>& queue, Command command) {
    using T = typename decltype(command.reply)::element_type::Value;
    auto result = command.reply ? std::move(command.reply) : make_reply<T>();
    auto sender = detail::sender(result);
    command.reply = sender;
    if (!post(queue, std::move(command))) result->settle_failure("dispatch queue full");
    return result;
}

// ThreadPool and TaskGroup both return false when their lane is closed.
template<class Executor, class Lane, class Fn>
[[nodiscard]] bool post(Executor& executor, Lane lane, Fn&& fn) {
    if constexpr (requires { executor.submit_void(lane, std::forward<Fn>(fn)); })
        return executor.submit_void(lane, std::forward<Fn>(fn));
    else
        return executor.submit(lane, std::forward<Fn>(fn));
}

template<class Fn>
using AsyncValue = std::conditional_t<std::is_void_v<std::invoke_result_t<std::decay_t<Fn>&>>,
                                      std::monostate, std::decay_t<std::invoke_result_t<std::decay_t<Fn>&>>>;

// Keep worker execution outside the completion lock. A frame thread checking
// readiness must never wait on the computation itself.
namespace detail {
template<class Fn>
auto work(Reply<AsyncValue<Fn>> sender, Fn&& fn) {
    return [result = std::move(sender), run = std::forward<Fn>(fn)]() mutable {
        if (result->abandoned()) return;
        try {
            if constexpr (std::is_void_v<std::invoke_result_t<decltype(run)&>>) {
                std::invoke(run);
                result->complete({});
            } else {
                result->complete(std::invoke(run));
            }
        } catch (...) {
            result->fail_exception(std::current_exception());
        }
    };
}
}  // namespace detail

template<class Fn>
[[nodiscard]] auto defer(Reply<AsyncValue<Fn>>& result, Fn&& fn) {
    result = make_reply<AsyncValue<Fn>>();
    return detail::work(detail::sender(result), std::forward<Fn>(fn));
}

template<class Executor, class Lane, class Fn>
[[nodiscard]] auto async(Executor& executor, Lane lane, Fn&& fn,
                         std::type_identity_t<std::optional<AsyncValue<Fn>>> rejected = std::nullopt) {
    auto result = make_reply<AsyncValue<Fn>>();
    auto sender = detail::sender(result);
    auto work = detail::work(sender, std::forward<Fn>(fn));
    if (!post(executor, lane, std::move(work))) {
        if (rejected) result->complete(std::move(*rejected));
        else result->settle_failure("executor stopped");
    }
    return result;
}

// For a dedicated worker borrowing owner storage, the owning jthread must
// join before that storage is destroyed. Never detach it into the global pool.
template<class Fn>
[[nodiscard]] auto async(std::jthread& owner, Fn&& fn) {
    Reply<AsyncValue<Fn>> result;
    owner = std::jthread(defer(result, std::forward<Fn>(fn)));
    return result;
}

template<class Stream, class Event>
void publish(Stream& stream, Event&& event) {
    stream.publish(std::forward<Event>(event));
}

template<class Stream, class... Args>
[[nodiscard]] auto subscribe(Stream& stream, Args&&... args) {
    return stream.subscribe(std::forward<Args>(args)...);
}

}  // namespace Corona::Dispatch
