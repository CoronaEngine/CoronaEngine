#pragma once

// 与具体装配无关的运行时支撑：tick 边界计数、边界工作（应用命令队列）、系统集合校验。
// 这些不能住在 engine.cpp 里——那个翻译单元引用 UI/Script，会把 CEF 与 Python 拖进场景 SDK。

#include <cstdint>

namespace Corona {

/// 两种运行时都由宿主绑定编译任务，避免渲染插件各自实例化辅助线程池。
void start_utility_pool();
void stop_utility_pool();

/// 单调递增的 tick 边界计数；SDK 的 tick()/flush() 用它判断"引擎又推进了一帧"。
std::uint64_t tick_boundary_count() noexcept;

/// 记录一次 tick 边界（两个运行时都在边界钩子里调用）。
void record_tick_boundary() noexcept;

/// 在任何场景系统开始更新之前，按依赖顺序应用命令。
void run_tick_boundary_work();

/// 发布本 tick 的最终状态，包含物理模拟写回的变换。
void publish_tick_snapshots();

/// 系统集合的依赖校验（Optics 需要 Geometry，Geometry 和 Acoustics 需要 Mechanics）。
bool engine_systems_valid(std::uint32_t systems) noexcept;

}  // namespace Corona
