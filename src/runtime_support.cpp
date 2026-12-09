#include "runtime_support.h"

#include <corona/engine.h>

#include <corona/ecs/structural_commands.h>
#include <corona/systems/geometry/scene_commands.h>
#include <corona/systems/mechanics/mechanics_structural_commands.h>
#include <corona/systems/optics/environment_commands.h>

#include <atomic>

namespace Corona {
namespace {

std::atomic<std::uint64_t> g_tick_boundaries{0};

}  // namespace

std::uint64_t tick_boundary_count() noexcept {
    return g_tick_boundaries.load(std::memory_order_acquire);
}

void record_tick_boundary() noexcept {
    g_tick_boundaries.fetch_add(1, std::memory_order_release);
}

void run_tick_boundary_work() {
    record_tick_boundary();

    // 结构命令最先应用：它们决定"本 tick 存在哪些实体"（ECS 单写者边界）。
    Corona::Ecs::apply_pending_structural_commands();
    // 场景成员其次：结构命令与全局环境参数都建立在成员集合之上。
    Corona::apply_pending_scene_commands();
    // 力学结构变更：决定本 tick 有哪些刚体。
    Corona::apply_pending_mechanics_structural_commands();
    // 全局环境参数：Optics 与 Mechanics 必须在同一 tick 看到同一个值。
    Corona::apply_pending_environment_updates();
}

bool engine_systems_valid(std::uint32_t systems) noexcept {
    // The dependencies the DAG relies on. Each one is real: Optics reads the geometry soup that
    // Geometry builds, Display consumes Optics' images, and both Geometry and Acoustics read the
    // transforms and bodies Mechanics produces.
    if ((systems & kEngineSystemOptics) != 0 && (systems & kEngineSystemGeometry) == 0) {
        return false;  // Optics needs Geometry
    }
    if ((systems & kEngineSystemDisplay) != 0 && (systems & kEngineSystemOptics) == 0 &&
        (systems & kEngineSystemUi) == 0) {
        // Display consumes the images Optics renders. A UI-only runtime (the CEF/OSR
        // window being brought up on macOS and Linux) registers its own presentation
        // surface and supplies those frames, so it does not need the scene stack.
        return false;  // Display needs Optics unless the UI system presents instead
    }
    if ((systems & kEngineSystemGeometry) != 0 && (systems & kEngineSystemMechanics) == 0) {
        return false;  // Geometry needs Mechanics
    }
    if ((systems & kEngineSystemAcoustics) != 0 && (systems & kEngineSystemMechanics) == 0) {
        return false;  // Acoustics needs Mechanics
    }
    return true;
}

}  // namespace Corona
