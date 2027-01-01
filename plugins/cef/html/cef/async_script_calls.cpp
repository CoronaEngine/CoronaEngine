#include <dispatch/inbox.h>
#include "async_script_calls.h"

#include <include/base/cef_callback.h>
#include <include/cef_task.h>
#include <wrapper/cef_closure_task.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <mutex>
#include <utility>

namespace Corona::Html {
namespace {
using RequestId = std::uint64_t;

// The worker runs the binding captured for the submitting document.
struct Request {
    RequestId id;
    std::function<ScriptValue()> task;
};

struct Reply {
    CefRefPtr<CefV8Context> context;
    CefRefPtr<CefV8Value> promise;
    CefRefPtr<CefTaskRunner> runner;
};

// The worker only accesses the thread-safe task runner, never a V8 handle.
// Count all outstanding requests, including results queued on a busy renderer.
constexpr std::size_t max_pending = 64;
std::mutex mutex;
std::map<RequestId, Reply> pending;
Corona::Dispatch::Inbox<Request> requests;
RequestId next_id = 0;
ScriptExecutor schedule = nullptr;
bool running = false;
bool stopped = false;

void settle(RequestId id, ScriptValue value, std::optional<std::string> error) {
    Reply reply;
    {
        std::lock_guard lock(mutex);
        if (stopped) return;
        auto item = pending.extract(id);
        if (item.empty()) return;  // Replaced document, including same-URL reload.
        reply = std::move(item.mapped());
    }
    // Promise reactions may re-enter the bridge. Never execute JS under mutex.
    if (!reply.context->IsValid() || !reply.context->Enter()) return;
    try {
        if (error) reply.promise->RejectPromise(*error);
        else reply.promise->ResolvePromise(to_v8(value));
    } catch (const std::exception& e) {
        reply.promise->RejectPromise(e.what());
    } catch (...) {
        reply.promise->RejectPromise("failed to convert script result");
    }
    reply.context->Exit();
}

// One FIFO consumer preserves mutation order and bounds pool usage to one
// background task even when multiple pages create cameras concurrently.
void drain() {
    for (;;) {
        Request request;
        {
            std::lock_guard lock(mutex);
            auto next = requests.pop();
            if (!next) {
                running = false;
                return;
            }
            request = std::move(*next);
        }

        try {
            post_script_result(request.id, request.task());
        } catch (const std::exception& e) {
            post_script_result(request.id, nullptr, e.what());
        } catch (...) {
            post_script_result(request.id, nullptr, "Script call failed");
        }
    }
}
}  // namespace

void configure_script_executor(ScriptExecutor executor) {
    std::lock_guard lock(mutex);
    schedule = executor;
}

void post_script_result(std::uint64_t id, ScriptValue value, std::optional<std::string> error) {
    // Serialize posting with context release and shutdown. Do not retain
    // the runner across invoke(), which may outlive the entire browser.
    std::lock_guard lock(mutex);
    auto it = pending.find(id);
    if (stopped || it == pending.end()) return;
    auto task = CefCreateClosureTask(base::BindOnce(&settle, id, std::move(value), std::move(error)));
    if (!it->second.runner->PostTask(task)) {
        // A closing runner may reject tasks. OnContextReleased owns the
        // remaining V8 references and will clear them on the correct thread.
        it->second.runner->PostDelayedTask(task, 1);
    }
}

std::uint64_t reserve_script_reply(CefRefPtr<CefV8Value> promise) {
    auto context = CefV8Context::GetCurrentContext();
    auto runner = context ? context->GetTaskRunner() : nullptr;
    if (!runner) {
        promise->RejectPromise("JavaScript context unavailable");
        return 0;
    }
    std::unique_lock lock(mutex);
    if (stopped || pending.size() >= max_pending) {
        const char* error = stopped ? "HTML service is stopping" : "too many pending script calls";
        lock.unlock();
        promise->RejectPromise(error);
        return 0;
    }
    const auto id = ++next_id;
    pending.emplace(id, Reply{context, promise, runner});
    return id;
}

void dispatch_async_script_task(std::function<ScriptValue()> task, CefRefPtr<CefV8Value> promise) {
    const auto id = reserve_script_reply(promise);
    if (!id) return;
    std::unique_lock lock(mutex);
    if (stopped) {
        pending.erase(id);
        lock.unlock();
        promise->RejectPromise("HTML service is stopping");
        return;
    }
    try {
        requests.post({id, std::move(task)});
        if (running) return;
        running = schedule && schedule(&drain);
        if (running) return;
    } catch (...) {
        requests.discard([id](const auto& item) { return item.id == id; });
        pending.erase(id);
        throw;
    }
    requests.discard([id](const auto& item) { return item.id == id; });
    pending.erase(id);
    lock.unlock();
    promise->RejectPromise("script worker unavailable");
}

void release_script_context(CefRefPtr<CefV8Context> context) {
    std::lock_guard lock(mutex);
    std::erase_if(pending, [&](const auto& item) { return item.second.context->IsSame(context); });
    requests.discard([](const auto& request) { return !pending.contains(request.id); });
}

void stop_async_script_calls() {
    std::lock_guard lock(mutex);
    stopped = true;
    requests.clear();
}
}  // namespace Corona::Html
