#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <nlohmann/json_fwd.hpp>

namespace Corona::Script::Python {

enum class PythonRuntimeRequestKind {
    ServiceCall,
    Callback,
    LifecycleControl,
};

enum class PythonRuntimeResponseStatus {
    Success,
    Error,
    Timeout,
    QueueFull,
    RuntimeStopping,
};

enum class PythonRuntimeState {
    Accepting,
    Quiescing,
    Draining,
    PythonStopping,
    Stopped,
};

struct PythonRuntimeResponse;

using PythonRuntimeCancellation = std::atomic<bool>;

struct PythonRuntimeRequest {
    using Handler = PythonRuntimeResponse (*)(const PythonRuntimeRequest&);

    std::uint64_t request_id = 0;
    std::uint64_t callback_token = 0;
    PythonRuntimeRequestKind kind = PythonRuntimeRequestKind::ServiceCall;
    std::string source;
    std::string module;
    std::string function;
    std::string payload_json;
    // Owned service values; no Python handles or serialized DTOs cross threads.
    std::shared_ptr<const nlohmann::json> service_args;
    Handler handler = nullptr;
    std::shared_ptr<PythonRuntimeCancellation> cancellation;
    std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::time_point::max();

    bool cancelled() const noexcept {
        return cancellation && cancellation->load(std::memory_order_acquire);
    }
};

struct PythonRuntimeResponse {
    PythonRuntimeResponseStatus status = PythonRuntimeResponseStatus::Error;
    std::string payload_json;
    std::string error;
    std::shared_ptr<const nlohmann::json> service_result;

    static PythonRuntimeResponse success(std::string payload = {});
    static PythonRuntimeResponse failure(std::string message);
    static PythonRuntimeResponse timeout();
    static PythonRuntimeResponse queue_full();
    static PythonRuntimeResponse runtime_stopping();
};

struct PythonRuntimeSnapshot {
    PythonRuntimeState state = PythonRuntimeState::Accepting;
    std::size_t queued_count = 0;
    std::size_t pending_count = 0;
    bool consumer_thread_bound = false;
    std::size_t consumer_thread_token = 0;
    std::optional<PythonRuntimeRequest> current_request;
    std::string execution_phase;
};

namespace Detail {
struct PythonRuntimeTicketState;
}

/// 语义类别：Python runtime mailbox 的完成适配器（外部调用；可带 timeout 或无 deadline）。
/// 进程内 owner-bound 命令优先使用 CommandTicket，不把 Python 票据当作通用命令票据。
class PythonRuntimeTicket {
   public:
    bool accepted = false;
    std::uint64_t request_id = 0;
    PythonRuntimeResponse response;

    PythonRuntimeResponse wait(std::chrono::milliseconds timeout) const;
    /// Wait until the request completes; no deadline. The caller owns the risk of a hung
    /// service, so this is only for transports that must not invent a deadline.
    PythonRuntimeResponse wait() const;

   private:
    friend class PythonRuntimeCoordinator;
    std::shared_ptr<Detail::PythonRuntimeTicketState> state_;
};

class PythonRuntimeCoordinator {
   public:
    explicit PythonRuntimeCoordinator(std::size_t capacity = 256);

    PythonRuntimeTicket submit(PythonRuntimeRequest request);
    PythonRuntimeResponse submit_and_wait(PythonRuntimeRequest request,
                                          std::chrono::milliseconds timeout);
    PythonRuntimeResponse submit_and_wait(PythonRuntimeRequest request);
    std::optional<PythonRuntimeRequest> wait_pop(std::chrono::milliseconds timeout);
    /// Non-blocking pull of the front `limit` queued requests. Only the bound consumer
    /// thread may drain; any other thread gets an empty vector. A drained entry may
    /// already be dead: its ticket can be cancelled, timed out, or settled by a terminal
    /// transition before the drain. Callers must still complete() every drained id;
    /// a second complete for an already-settled id changes nothing and returns false.
    std::vector<PythonRuntimeRequest> drain_pending(std::size_t limit = 64);
    bool complete(std::uint64_t request_id, PythonRuntimeResponse response);

    void begin_quiescing();
    void begin_draining();
    void begin_python_stopping();
    void stop();
    /// Ask the owning host loop to stop. Only sets a flag; it never changes state().
    void request_stop() noexcept;
    [[nodiscard]] bool stop_requested() const noexcept;

    PythonRuntimeState state() const noexcept;
    std::size_t pending_count() const;
    PythonRuntimeSnapshot snapshot() const;
    void set_execution_phase(std::string phase);
    bool bind_consumer_thread();
    bool is_consumer_thread() const;

   private:
    bool cancel(std::uint64_t request_id, PythonRuntimeResponse response);
    void transition_and_cancel(PythonRuntimeState next);

    const std::size_t capacity_;
    std::atomic<std::uint64_t> next_request_id_{1};
    std::atomic<PythonRuntimeState> state_{PythonRuntimeState::Accepting};
    mutable std::mutex mutex_;
    std::condition_variable queue_cv_;
    std::deque<PythonRuntimeRequest> queue_;
    std::unordered_map<std::uint64_t, std::shared_ptr<Detail::PythonRuntimeTicketState>> pending_;
    std::thread::id consumer_thread_id_;
    std::optional<PythonRuntimeRequest> current_request_;
    std::string execution_phase_ = "created";
    std::atomic<bool> stop_requested_{false};
};

PythonRuntimeCoordinator* active_python_runtime_coordinator() noexcept;
void install_active_python_runtime_coordinator(PythonRuntimeCoordinator* coordinator) noexcept;

}  // namespace Corona::Script::Python
