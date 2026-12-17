#include "scene_command_pipeline.h"

#include "runtime_support.h"

#include <ecs/structural_commands.h>
#include <kernel/command/command_boundary.h>
#include <systems/geometry/scene_commands.h>
#include <systems/mechanics/mechanics_structural_commands.h>
#include <systems/optics/environment_commands.h>

namespace Corona {
namespace {

SceneCommandPipeline::PhaseList production_phases() {
    return {&Corona::Ecs::apply_pending_structural_commands,
            &Corona::apply_pending_scene_commands,
            &Corona::apply_pending_mechanics_structural_commands,
            &Corona::apply_pending_environment_updates};
}

}  // namespace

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
    // 心跳先于阶段执行：等待方要的是"边界到了"，而不是"队列消费过"。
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
        make("Structural",
             Ecs::StructuralCommandChannel::instance().commands()),
        make("Scene", SceneCommandChannel::instance().commands()),
        make("MechanicsStructural",
             MechanicsStructuralChannel::instance().commands()),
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
    // 停机清理仍是结构通道拥有的队列操作；管线入口保持为运行时调用方的统一入口。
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

}  // namespace Corona
