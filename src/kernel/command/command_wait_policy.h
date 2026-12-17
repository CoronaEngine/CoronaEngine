#pragma once

/// 场景命令等待策略的共享常量和推导函数。
///
/// 判据是"多久没有 tick 边界完成"，不是"等了多久"：慢 tick 只触发诊断阈值，真正失败由
/// 无进展预算和停机状态决定。结构命令通道保留兼容的 `Corona::Ecs` 名字，共享管线直接
/// 使用这里的定义。

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace Corona::Kernel {

/// 两帧诊断阈值的下限：两帧 @120Hz ≈ 17ms。
inline constexpr std::int64_t kMinSlowWaitDiagnosticMs = 17;

/// 无进展预算默认值：10s。
inline constexpr std::int64_t kDefaultNoProgressBudgetMs = 10'000;

/// 显式覆盖的上限。
inline constexpr std::int64_t kMaxNoProgressBudgetMs = 120'000;

/// 等待方检查存活的轮询粒度。
inline constexpr std::int64_t kLivenessPollMs = 25;

/// 装配方告知真实帧周期之前使用的保守假设（120Hz）。
inline constexpr std::int64_t kDefaultFramePeriodUs = 8333;

/// 环境覆盖（毫秒）；0 表示未覆盖。
///
/// `CORONA_ECS_STRUCTURAL_NO_PROGRESS_MS` 是新名字（语义 = 无进展预算）；兼容旧名
/// `CORONA_ECS_STRUCTURAL_TIMEOUT_MS`，新名优先。
[[nodiscard]] inline std::int64_t structural_no_progress_override_ms() noexcept {
    for (const char* name : {"CORONA_ECS_STRUCTURAL_NO_PROGRESS_MS",
                             "CORONA_ECS_STRUCTURAL_TIMEOUT_MS"}) {
        if (const char* env = std::getenv(name)) {
            const long parsed = std::strtol(env, nullptr, 10);
            if (parsed > 0 && parsed <= kMaxNoProgressBudgetMs) {
                return parsed;
            }
        }
    }
    return 0;
}

/// 诊断阈值 = 两帧（帧周期向上取整到毫秒），下限 `kMinSlowWaitDiagnosticMs`。
///
/// 帧周期由装配方用 `set_tick_period()` 告知；它只决定"多久算慢"（写 WARNING），
/// 不再决定失败。
[[nodiscard]] inline std::int64_t two_frame_diagnostic_ms(std::int64_t frame_period_us) noexcept {
    const std::int64_t two_frames_ms = (frame_period_us * 2 + 999) / 1000;
    return std::max(two_frames_ms, kMinSlowWaitDiagnosticMs);
}

}  // namespace Corona::Kernel
