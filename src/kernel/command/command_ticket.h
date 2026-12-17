#pragma once

/// 跨线程命令的**结算槽**：等待方（任意线程）与拥有者（拥有者线程）共享。
///
/// 拥有者在**持有槽锁**的状态下应用命令。等待方放弃也需要先拿到槽锁，因此不会出现
/// "等待方已放弃、拥有者却刚创建出一个无人签收的结果"的孤儿。
///
/// 等待策略不在这里：调用方通常按切片等待（`wait_slice()`），由具体的通道根据心跳、
/// 停机状态和等待预算决定何时放弃或失败。

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <mutex>
#include <string>
#include <utility>

namespace Corona::Kernel {

class CommandTicket {
   public:
    struct Result {
        std::uintptr_t handle{0};  ///< 0 表示失败
        std::string error;         ///< 失败原因（成功时为空）
        [[nodiscard]] bool ok() const noexcept { return handle != 0; }
    };

    explicit CommandTicket(std::uint64_t id) noexcept : id_(id) {}

    [[nodiscard]] std::uint64_t id() const noexcept { return id_; }

    /// 是否已经结算（成功或失败）。供非阻塞提交方查询。
    [[nodiscard]] bool ready() const {
        std::lock_guard lock(mutex_);
        return settled_;
    }

    /// 等待方（任意线程）：等一个切片。返回 true = 已结算（成功或失败）。
    ///
    /// 切片只是"多久回头看一眼心跳"，不是截止时间：谁来唤醒、为什么超时由调用方的
    /// 等待策略决定。
    bool wait_slice(std::chrono::milliseconds slice) {
        std::unique_lock lock(mutex_);
        return cv_.wait_for(lock, slice, [this] { return settled_; });
    }

    /// 已结算的结果副本（未结算时是默认构造的失败值）。
    [[nodiscard]] Result result() const {
        std::lock_guard lock(mutex_);
        return result_;
    }

    /// 等待方放弃（边界卡死 / DAG 停机）：标记已放弃，拥有者之后取到它也会跳过 ——
    /// 不会产生无人签收的结果。已结算时原样返回已结算的结果。
    [[nodiscard]] Result abandon(std::string reason) {
        {
            std::lock_guard lock(mutex_);
            if (settled_) {
                return result_;
            }
            settled_ = true;
            abandoned_ = true;
            result_.handle = 0;
            result_.error = std::move(reason);
        }
        cv_.notify_all();
        return result();
    }

    /// 拥有者线程：持锁应用并结算。请求已被放弃 / 已结算时返回 false（跳过应用）。
    template <typename Apply>
    bool apply(Apply&& apply) {
        std::unique_lock lock(mutex_);
        if (settled_) {
            // 已被等待方放弃（超时）或被停机结算：跳过，绝不创建无人签收的结果。
            return false;
        }
        try {
            result_.handle = apply();
            if (result_.handle == 0) {
                result_.error = "command returned an invalid handle";
            }
        } catch (const std::exception& error) {
            result_.handle = 0;
            result_.error = std::string{"exception while applying the command: "} +
                            error.what();
        } catch (...) {
            result_.handle = 0;
            result_.error = "unknown exception while applying the command";
        }
        settled_ = true;
        lock.unlock();
        cv_.notify_all();
        return true;
    }

    /// 停机结算（任意线程）。返回本次是否真的结算了一个在途请求。
    bool settle_failure(std::string reason) {
        {
            std::lock_guard lock(mutex_);
            if (settled_) {
                return false;
            }
            settled_ = true;
            result_.handle = 0;
            result_.error = std::move(reason);
        }
        cv_.notify_all();
        return true;
    }

    /// 停机式失败结算并取回结果（调用方线程自己用，不计入"等待方放弃"）。
    [[nodiscard]] Result settle_failure_result(std::string reason) {
        settle_failure(std::move(reason));
        return result();
    }

    [[nodiscard]] bool abandoned() const {
        std::lock_guard lock(mutex_);
        return abandoned_;
    }

   private:
    std::uint64_t id_{0};
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool settled_{false};
    bool abandoned_{false};
    Result result_{};
};

}  // namespace Corona::Kernel
