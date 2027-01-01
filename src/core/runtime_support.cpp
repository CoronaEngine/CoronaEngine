#include <core/runtime_support.h>

#include <core/engine.h>
#include <core/shared_data_hub.h>
#include <concurrency/thread_pool.h>
#include <dsl/compiler/compute.h>

#include <ecs/structural_commands.h>
#include <systems/geometry/scene_commands.h>
#include <systems/mechanics/mechanics_structural_commands.h>
#include <systems/optics/environment_commands.h>

#include <atomic>

namespace Corona {
namespace {

std::atomic<std::uint64_t> g_tick_boundaries{0};

}  // namespace

void start_utility_pool() {
    using namespace Concurrency;
    ThreadPool::instance().start();
    // These callbacks must run in the host module, which owns the CE singleton.
    static const ocarina::KernelExecutor executor{
        [](unsigned workers, const std::function<void()>& consume) {
            ThreadPool::instance().parallel_for(TaskClass::Compute, workers,
                [&](std::size_t) { consume(); }, workers);
        },
        [](std::function<void()> task) {
            auto& pool = ThreadPool::instance();
            // A pool task may immediately wait on its compilation future.
            if (!pool.executing_here()) return pool.submit_void(TaskClass::Compute, std::move(task));
            task();
            return true;
        }};
    ocarina::set_kernel_executor(&executor);
}

void stop_utility_pool() {
    ocarina::set_kernel_executor(nullptr);
    Concurrency::ThreadPool::instance().stop();
}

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
    // Network writes were applied by the structural boundary tasks. Local edits
    // now seed this tick's simulation, including when rendering is disabled.
    SharedDataHub::instance().apply_pending_transform_updates();
}

void publish_tick_snapshots() {
    SharedDataHub::instance().publish_transform_snapshot();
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
