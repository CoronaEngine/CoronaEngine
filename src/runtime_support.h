#pragma once

// 与具体装配无关的运行时支撑：tick 边界计数、边界工作（应用命令队列）、系统集合校验。
// 这些不能住在 engine.cpp 里——那个翻译单元引用 UI/Script，会把 CEF 与 Python 拖进场景 SDK。

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace Corona {

/// 单调递增的 tick 边界计数；SDK 的 tick()/flush() 用它判断"引擎又推进了一帧"。
std::uint64_t tick_boundary_count() noexcept;

/// 记录一次 tick 边界（两个运行时都在边界钩子里调用）。
void record_tick_boundary() noexcept;

/// 场景写入命令的共享管线：拥有固定的 tick 边界阶段顺序。
///
/// 四个阶段现在是各自的 `CommandBuffer`，本类只负责按顺序应用它们；物理队列不合并且
/// 各通道的合并策略保持不变。实例由运行时的 `RuntimeContext` 拥有；测试/装配前没有
/// 上下文时回退到进程级实例。心跳、闩锁和等待策略由共享的 `Kernel::CommandBoundary`
/// 提供，独立链接的系统目标也能使用结构命令兼容入口。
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

    [[nodiscard]] std::chrono::milliseconds no_progress_budget() const noexcept;
    [[nodiscard]] std::chrono::milliseconds slow_wait_diagnostic_threshold() const noexcept;
    void set_tick_period(std::chrono::microseconds period) noexcept;
    void set_no_progress_budget(std::chrono::milliseconds value) noexcept;
    void clear_no_progress_budget_override() noexcept;
    [[nodiscard]] bool no_progress_budget_is_override() const noexcept;

    void publish_tick_boundary();
    [[nodiscard]] std::uint64_t heartbeat() const noexcept;
    [[nodiscard]] bool unresponsive() const noexcept;
    void mark_unresponsive() noexcept;

    void on_dag_started() noexcept;
    void notify_owner_expected() noexcept;
    [[nodiscard]] bool owner_expected() const noexcept;
    std::size_t on_dag_stopping(std::string_view reason);
    [[nodiscard]] bool stopped() const noexcept;
    [[nodiscard]] bool tick_boundary_installed() const noexcept;
    void notify_tick_boundary_installed() noexcept;

   private:
    PhaseList phases_;
};

/// 边界工作：记录计数 + 应用结构/场景/力学结构/环境四条命令队列。
void run_tick_boundary_work();

/// 系统集合的依赖校验（Optics 需要 Geometry，Display 需要 Optics，等）。
bool engine_systems_valid(std::uint32_t systems) noexcept;

}  // namespace Corona
