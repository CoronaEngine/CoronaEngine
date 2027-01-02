#pragma once

// Shared tick boundary, snapshot publication and host pacing.

#include <chrono>
#include <cstdint>

namespace Corona {

/// 单调递增的 tick 边界计数；SDK 的 tick() 用它判断"引擎又推进了一帧"。
std::uint64_t tick_boundary_count() noexcept;

void record_tick_boundary() noexcept;

/// 在任何场景系统开始更新之前，按依赖顺序应用命令。
void run_tick_boundary_work();

/// 发布本 tick 的最终状态，包含物理模拟写回的变换。
void publish_tick_snapshots();

struct TickTarget {
    std::uint64_t boundary;
    std::uint64_t transform;
};

[[nodiscard]] TickTarget capture_tick_target();
void wait_for_tick(TickTarget target, std::chrono::steady_clock::time_point deadline);

}  // namespace Corona
