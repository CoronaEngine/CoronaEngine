#include "runtime_support.h"

#include <engine.h>
#include <ecs/structural_commands.h>
#include <kernel/core/runtime_context.h>
#include <systems/geometry/scene_commands.h>
#include <systems/mechanics/mechanics_structural_commands.h>
#include <systems/optics/environment_commands.h>

#include <atomic>

namespace Corona {
namespace {

std::atomic<std::uint64_t> g_tick_boundaries{0};

SceneCommandPipeline::PhaseList production_phases() {
    return {&Ecs::apply_pending_structural_commands,
            &apply_pending_scene_commands,
            &apply_pending_mechanics_structural_commands,
            &apply_pending_environment_updates};
}

}  // namespace

std::uint64_t tick_boundary_count() noexcept {
    return g_tick_boundaries.load(std::memory_order_acquire);
}

void record_tick_boundary() noexcept {
    g_tick_boundaries.fetch_add(1, std::memory_order_release);
}

SceneCommandPipeline::SceneCommandPipeline() : phases_(production_phases()) {}

SceneCommandPipeline::SceneCommandPipeline(PhaseList phases) : phases_(phases) {}

SceneCommandPipeline& SceneCommandPipeline::instance() {
    if (auto* owned = RuntimeContext::find<SceneCommandPipeline>()) {
        return *owned;
    }
    static SceneCommandPipeline fallback;
    return fallback;
}

bool SceneCommandPipeline::apply_tick_boundary() {
    record_tick_boundary();

    bool applied_any = false;
    for (const PhaseFn phase : phases_) {
        if (phase()) {
            applied_any = true;
        }
    }
    return applied_any;
}

std::array<SceneCommandPipeline::ChannelDiagnostics, 4> SceneCommandPipeline::diagnostics()
    const {
    const auto make = [](std::string_view name, auto& buffer) {
        const auto stats = buffer.stats();
        return ChannelDiagnostics{name, buffer.size(), stats.pushed, stats.drained,
                                  stats.coalesced, stats.dropped};
    };

    return {
        make("Structural", Ecs::StructuralCommandChannel::instance().commands()),
        make("Scene", SceneCommandChannel::instance().commands()),
        make("MechanicsStructural", MechanicsStructuralChannel::instance().commands()),
        make("Environment", EnvironmentCommandChannel::instance().commands()),
    };
}

std::chrono::milliseconds SceneCommandPipeline::no_progress_budget() const noexcept {
    return Kernel::CommandBoundary::instance().no_progress_budget();
}

std::chrono::milliseconds SceneCommandPipeline::slow_wait_diagnostic_threshold() const noexcept {
    return Kernel::CommandBoundary::instance().slow_wait_diagnostic_threshold();
}

void SceneCommandPipeline::set_tick_period(std::chrono::microseconds period) noexcept {
    Kernel::CommandBoundary::instance().set_tick_period(period);
}

void SceneCommandPipeline::set_no_progress_budget(std::chrono::milliseconds value) noexcept {
    Kernel::CommandBoundary::instance().set_no_progress_budget(value);
}

void SceneCommandPipeline::clear_no_progress_budget_override() noexcept {
    Kernel::CommandBoundary::instance().clear_no_progress_budget_override();
}

bool SceneCommandPipeline::no_progress_budget_is_override() const noexcept {
    return Kernel::CommandBoundary::instance().no_progress_budget_is_override();
}

void SceneCommandPipeline::publish_tick_boundary() {
    Kernel::CommandBoundary::instance().publish_tick_boundary();
}

std::uint64_t SceneCommandPipeline::heartbeat() const noexcept {
    return Kernel::CommandBoundary::instance().heartbeat();
}

bool SceneCommandPipeline::unresponsive() const noexcept {
    return Kernel::CommandBoundary::instance().unresponsive();
}

void SceneCommandPipeline::mark_unresponsive() noexcept {
    Kernel::CommandBoundary::instance().mark_unresponsive();
}

void SceneCommandPipeline::on_dag_started() noexcept {
    Kernel::CommandBoundary::instance().on_dag_started();
}

void SceneCommandPipeline::notify_owner_expected() noexcept {
    Kernel::CommandBoundary::instance().notify_owner_expected();
}

bool SceneCommandPipeline::owner_expected() const noexcept {
    return Kernel::CommandBoundary::instance().owner_expected();
}

std::size_t SceneCommandPipeline::on_dag_stopping(std::string_view reason) {
    return Ecs::StructuralCommandChannel::instance().on_dag_stopping(reason);
}

bool SceneCommandPipeline::stopped() const noexcept {
    return Kernel::CommandBoundary::instance().stopped();
}

bool SceneCommandPipeline::tick_boundary_installed() const noexcept {
    return Kernel::CommandBoundary::instance().tick_boundary_installed();
}

void SceneCommandPipeline::notify_tick_boundary_installed() noexcept {
    Kernel::CommandBoundary::instance().notify_tick_boundary_installed();
}

void run_tick_boundary_work() {
    SceneCommandPipeline::instance().apply_tick_boundary();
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
