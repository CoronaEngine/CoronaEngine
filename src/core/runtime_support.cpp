#include <core/runtime_support.h>

#include <core/engine.h>
#include <core/shared_data_hub.h>

#include <ecs/structural_commands.h>
#include <systems/geometry/scene_commands.h>
#include <systems/mechanics/mechanics_structural_commands.h>
#include <systems/optics/environment_commands.h>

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
    Ecs::StructuralCommandChannel::instance().progress_signal().notify();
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
    // Network writes were applied by the structural boundary tasks. Local edits
    // now seed this tick's simulation, including when rendering is disabled.
    SharedDataHub::instance().apply_pending_transform_updates();
    Ecs::StructuralCommandChannel::instance().progress_signal().notify();
}

void publish_tick_snapshots() {
    SharedDataHub::instance().publish_transform_snapshot();
    Ecs::StructuralCommandChannel::instance().progress_signal().notify();
}

TickTarget capture_tick_target() {
    return {tick_boundary_count(), SharedDataHub::instance().transform_progress().submitted()};
}

void wait_for_tick(TickTarget target, std::chrono::steady_clock::time_point deadline) {
    auto& structural = Ecs::StructuralCommandChannel::instance();
    // Runtimes without a DAG only use the host's pacing. The owner must never
    // block on a boundary it is responsible for advancing.
    if (!structural.tick_boundary_installed() || structural.affinity().is_owner_thread()) return;
    const auto& hub = SharedDataHub::instance();
    (void)structural.progress_signal().wait_until(deadline, [&] {
        return structural.stopped() || (tick_boundary_count() != target.boundary &&
                                        hub.transform_progress().published() >= target.transform);
    });
}

bool wait_for_scene_writes() {
    // Freeze the dependency set at entry. A producer submitting the next batch
    // must not keep an earlier flush waiting. Draining alone is not completion.
    auto& structural = Ecs::StructuralCommandChannel::instance();
    const auto& hub = SharedDataHub::instance();
    const auto& scene = SceneCommandChannel::instance().commands();
    const auto& mechanics = MechanicsStructuralChannel::instance().commands();
    const auto& environment = EnvironmentCommandChannel::instance();
    const auto transforms = hub.transform_progress();
    const auto creates = structural.commands().stats().pushed;
    const auto destroys = structural.destroy_progress().submitted();
    const auto scene_edits = scene.stats().pushed;
    const auto bindings = mechanics.stats().pushed;
    const auto lighting = environment.progress().submitted();
    const auto settled = [&] {
        return hub.transform_progress().published() >= transforms.submitted() &&
               structural.commands().stats().applied >= creates &&
               structural.destroy_progress().applied() >= destroys &&
               scene.stats().applied >= scene_edits && mechanics.stats().applied >= bindings &&
               environment.progress().published() >= lighting;
    };
    if (settled()) return true;
    if (structural.stopped() || !structural.tick_boundary_installed() ||
        structural.affinity().is_owner_thread()) {
        return false;
    }

    const auto deadline = std::chrono::steady_clock::now() +
        (transforms.published() < transforms.submitted()
            ? structural.no_progress_budget() : std::chrono::milliseconds(100));
    const bool ready = structural.progress_signal().wait_until(deadline, [&] {
        return structural.stopped() || settled();
    });
    return ready && settled();
}

bool engine_systems_valid(std::uint32_t systems) noexcept {
    // The dependencies the DAG relies on. Each one is real: Optics reads the geometry soup that
    // Geometry builds, and both Geometry and Acoustics read the
    // transforms and bodies Mechanics produces.
    if ((systems & kEngineSystemOptics) != 0 && (systems & kEngineSystemGeometry) == 0) {
        return false;  // Optics needs Geometry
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
