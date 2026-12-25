#include "async_script_calls.h"

#include <concurrency/thread_pool.h>
#include <include/base/cef_callback.h>
#include <include/cef_task.h>
#include <services/reflection/registry.h>
#include <wrapper/cef_closure_task.h>

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <utility>

namespace Corona::Html {
namespace {
using namespace Corona::Reflection;
using RequestId = std::uint64_t;

// Only native values cross the scene wait. Remember the exact registration
// so an unload/re-register cannot redirect a queued request to another function.
struct Request {
    RequestId id;
    std::function<CallResult()> task;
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
std::deque<Request> requests;
RequestId next_id = 0;
bool running = false;
bool stopped = false;

void settle(RequestId id, CallResult result) {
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
        if (result.ok()) reply.promise->ResolvePromise(to_v8(result.value()));
        else reply.promise->RejectPromise(result.error());
    } catch (const std::exception& error) {
        reply.promise->RejectPromise(error.what());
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
            if (requests.empty()) {
                running = false;
                return;
            }
            request = std::move(requests.front());
            requests.pop_front();
        }

        try {
            post_script_result(request.id, request.task());
        } catch (const std::exception& e) {
            post_script_result(request.id, {ErrorCode::Exception, e.what(), {}});
        } catch (...) {
            post_script_result(request.id, {ErrorCode::Exception, "Script call failed", {}});
        }
    }
}
}  // namespace

void post_script_result(std::uint64_t id, CallResult result) {
    // Serialize posting with context release and shutdown. Do not retain
    // the runner across invoke(), which may outlive the entire browser.
    std::lock_guard lock(mutex);
    auto it = pending.find(id);
    if (stopped || it == pending.end()) return;
    auto task = CefCreateClosureTask(base::BindOnce(&settle, id, std::move(result)));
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

void dispatch_async_script_call(FunctionId function, Arguments args, CefRefPtr<CefV8Value> promise) {
    dispatch_async_script_task([function, args = std::move(args)] {
        return runtime_registry().invoke(function, args, {Access::Api});
    }, promise);
}

void dispatch_async_script_task(std::function<CallResult()> task, CefRefPtr<CefV8Value> promise) {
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
        requests.push_back({id, std::move(task)});
        if (running) return;
        running = Concurrency::ThreadPool::instance().submit_void(Concurrency::TaskClass::Background, &drain);
        if (running) return;
    } catch (...) {
        if (!requests.empty() && requests.back().id == id) requests.pop_back();
        pending.erase(id);
        throw;
    }
    requests.pop_back();
    pending.erase(id);
    lock.unlock();
    promise->RejectPromise("script worker unavailable");
}

void release_script_context(CefRefPtr<CefV8Context> context) {
    std::lock_guard lock(mutex);
    std::erase_if(pending, [&](const auto& item) { return item.second.context->IsSame(context); });
    std::erase_if(requests, [](const auto& request) { return !pending.contains(request.id); });
}

void stop_async_script_calls() {
    std::lock_guard lock(mutex);
    stopped = true;
    requests.clear();
}
}  // namespace Corona::Html
