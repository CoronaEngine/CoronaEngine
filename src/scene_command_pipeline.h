#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

#include <kernel/command/command_wait_policy.h>
#include <kernel/core/runtime_context.h>

namespace Corona {

/// 场景写入命令的共享管线：拥有固定的 tick 边界阶段顺序。
///
/// 四个阶段现在是各自的 `CommandBuffer`，本类只负责按顺序应用它们；物理队列不合并且
/// 各通道的合并策略保持不变。实例由运行时的 `RuntimeContext` 拥有；测试/装配前没有
/// 上下文时回退到进程级实例。
class SceneCommandPipeline {
   public:
    using PhaseFn = bool (*)();
    using PhaseList = std::array<PhaseFn, 4>;

    struct ChannelDiagnostics {
        std::string_view name;
        std::size_t queued{0};
        std::uint64_t pushed{0};
        std::uint64_t drained{0};
        std::uint64_t coalesced{0};
        std::uint64_t dropped{0};
    };

    SceneCommandPipeline();
    explicit SceneCommandPipeline(PhaseList phases);

    static SceneCommandPipeline& instance();

    /// 记录一次 tick 边界，然后按声明顺序执行四个阶段。
    bool apply_tick_boundary();

    /// 四个场景写入通道的队列深度与累计入队/出队/合并/丢弃统计。
    [[nodiscard]] std::array<ChannelDiagnostics, 4> diagnostics() const;

    // ------------------------------------------------------------ 等待策略

    [[nodiscard]] std::chrono::milliseconds no_progress_budget() const noexcept;
    [[nodiscard]] std::chrono::milliseconds slow_wait_diagnostic_threshold() const noexcept;
    void set_tick_period(std::chrono::microseconds period) noexcept;
    void set_no_progress_budget(std::chrono::milliseconds value) noexcept;
    void clear_no_progress_budget_override() noexcept;
    [[nodiscard]] bool no_progress_budget_is_override() const noexcept;

    // ------------------------------------------------------------ 心跳与闩锁

    void publish_tick_boundary();
    [[nodiscard]] std::uint64_t heartbeat() const noexcept;
    [[nodiscard]] bool unresponsive() const noexcept;
    void mark_unresponsive() noexcept;

    // ------------------------------------------------------------ 生命周期

    void on_dag_started() noexcept;
    void notify_owner_expected() noexcept;
    [[nodiscard]] bool owner_expected() const noexcept;
    std::size_t on_dag_stopping(std::string_view reason);
    [[nodiscard]] bool stopped() const noexcept;
    [[nodiscard]] bool tick_boundary_installed() const noexcept;
    void notify_tick_boundary_installed() noexcept;

   private:
    static constexpr std::uint64_t kNoUnresponsiveBeat =
        std::numeric_limits<std::uint64_t>::max();

    PhaseList phases_;
    std::atomic<bool> stopped_{false};
    std::atomic<bool> owner_expected_{false};
    std::atomic<bool> boundary_installed_{false};
    std::atomic<std::uint64_t> unresponsive_beat_{kNoUnresponsiveBeat};
    std::atomic<std::uint64_t> heartbeat_{0};
    std::atomic<std::int64_t> frame_period_us_{Kernel::kDefaultFramePeriodUs};
    std::atomic<std::int64_t> no_progress_override_ms_{
        Kernel::structural_no_progress_override_ms()};
};

}  // namespace Corona
