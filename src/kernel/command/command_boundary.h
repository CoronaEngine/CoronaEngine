#pragma once

/// 场景命令的共享 tick 边界状态：心跳、DAG 闩锁、owner/停止生命周期和等待策略。
///
/// 这是 header-only 的公共实现，因为独立链接的系统目标（例如网络同步边界测试）仍要
/// 使用结构命令通道的兼容 API；它们不应被迫链接整个 CoronaEngine。运行时通过
/// `RuntimeContext` 拥有一个实例，`SceneCommandPipeline` 与通道兼容入口都使用它。

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>

#include <horizon/core/logging.h>
#include <kernel/command/command_wait_policy.h>
#include <kernel/core/runtime_context.h>

namespace Corona::Kernel {

class CommandBoundary {
   public:
    static CommandBoundary& instance() {
        if (auto* owned = RuntimeContext::find<CommandBoundary>()) {
            return *owned;
        }
        static CommandBoundary fallback;
        return fallback;
    }

    // ------------------------------------------------------------ 等待策略

    [[nodiscard]] std::chrono::milliseconds no_progress_budget() const noexcept {
        const auto override_ms = no_progress_override_ms_.load(std::memory_order_relaxed);
        return std::chrono::milliseconds{override_ms > 0 ? override_ms
                                                         : kDefaultNoProgressBudgetMs};
    }

    [[nodiscard]] std::chrono::milliseconds slow_wait_diagnostic_threshold() const noexcept {
        return std::chrono::milliseconds{
            two_frame_diagnostic_ms(frame_period_us_.load(std::memory_order_relaxed))};
    }

    void set_tick_period(std::chrono::microseconds period) noexcept {
        const auto count = std::clamp<std::int64_t>(period.count(), 1, 1'000'000);
        frame_period_us_.store(count, std::memory_order_relaxed);
    }

    void set_no_progress_budget(std::chrono::milliseconds value) noexcept {
        const auto count = std::clamp<std::int64_t>(value.count(), 1, kMaxNoProgressBudgetMs);
        no_progress_override_ms_.store(count, std::memory_order_relaxed);
    }

    void clear_no_progress_budget_override() noexcept {
        no_progress_override_ms_.store(0, std::memory_order_relaxed);
    }

    [[nodiscard]] bool no_progress_budget_is_override() const noexcept {
        return no_progress_override_ms_.load(std::memory_order_relaxed) > 0;
    }

    // ------------------------------------------------------------ 心跳与闩锁

    void publish_tick_boundary() {
        heartbeat_.fetch_add(1, std::memory_order_release);
        const auto stamp = unresponsive_beat_.load(std::memory_order_acquire);
        if (stamp != kNoUnresponsiveBeat) {
            unresponsive_beat_.store(kNoUnresponsiveBeat, std::memory_order_release);
            CFW_LOG_NOTICE(
                "[Ecs/StructuralCommand] the systems DAG is advancing again (heartbeat #{}); "
                "structural requests are accepted again",
                static_cast<unsigned long long>(heartbeat_.load(std::memory_order_relaxed)));
        }
    }

    [[nodiscard]] std::uint64_t heartbeat() const noexcept {
        return heartbeat_.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool unresponsive() const noexcept {
        const auto stamp = unresponsive_beat_.load(std::memory_order_acquire);
        return stamp != kNoUnresponsiveBeat &&
               stamp == heartbeat_.load(std::memory_order_acquire);
    }

    void mark_unresponsive() noexcept {
        unresponsive_beat_.store(heartbeat(), std::memory_order_release);
    }

    // ------------------------------------------------------------ 生命周期

    void on_dag_started() noexcept {
        owner_expected_.store(true, std::memory_order_release);
        stopped_.store(false, std::memory_order_release);
        unresponsive_beat_.store(kNoUnresponsiveBeat, std::memory_order_release);
    }

    void notify_owner_expected() noexcept {
        owner_expected_.store(true, std::memory_order_release);
    }

    [[nodiscard]] bool owner_expected() const noexcept {
        return owner_expected_.load(std::memory_order_acquire);
    }

    /// 关闭入口；调用方随后负责该通道自己的停机清理。
    void mark_dag_stopping() noexcept { stopped_.store(true, std::memory_order_release); }

    [[nodiscard]] bool stopped() const noexcept {
        return stopped_.load(std::memory_order_acquire);
    }

    [[nodiscard]] bool tick_boundary_installed() const noexcept {
        return boundary_installed_.load(std::memory_order_acquire);
    }

    void notify_tick_boundary_installed() noexcept {
        boundary_installed_.store(true, std::memory_order_release);
    }

   private:
    static constexpr std::uint64_t kNoUnresponsiveBeat =
        std::numeric_limits<std::uint64_t>::max();

    std::atomic<bool> stopped_{false};
    std::atomic<bool> owner_expected_{false};
    std::atomic<bool> boundary_installed_{false};
    std::atomic<std::uint64_t> unresponsive_beat_{kNoUnresponsiveBeat};
    std::atomic<std::uint64_t> heartbeat_{0};
    std::atomic<std::int64_t> frame_period_us_{kDefaultFramePeriodUs};
    std::atomic<std::int64_t> no_progress_override_ms_{structural_no_progress_override_ms()};
};

}  // namespace Corona::Kernel
