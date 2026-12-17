#include "scene_command_pipeline.h"

#include "runtime_support.h"

#include <ecs/structural_commands.h>
#include <systems/geometry/scene_commands.h>
#include <systems/mechanics/mechanics_structural_commands.h>
#include <systems/optics/environment_commands.h>

#include <horizon/core/logging.h>

#include <algorithm>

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
    const auto override_ms = no_progress_override_ms_.load(std::memory_order_relaxed);
    return std::chrono::milliseconds{override_ms > 0 ? override_ms
                                                     : Kernel::kDefaultNoProgressBudgetMs};
}

std::chrono::milliseconds SceneCommandPipeline::slow_wait_diagnostic_threshold() const noexcept {
    return std::chrono::milliseconds{Kernel::two_frame_diagnostic_ms(
        frame_period_us_.load(std::memory_order_relaxed))};
}

void SceneCommandPipeline::set_tick_period(std::chrono::microseconds period) noexcept {
    const auto count = std::clamp<std::int64_t>(period.count(), 1, 1'000'000);
    frame_period_us_.store(count, std::memory_order_relaxed);
}

void SceneCommandPipeline::set_no_progress_budget(std::chrono::milliseconds value) noexcept {
    const auto count =
        std::clamp<std::int64_t>(value.count(), 1, Kernel::kMaxNoProgressBudgetMs);
    no_progress_override_ms_.store(count, std::memory_order_relaxed);
}

void SceneCommandPipeline::clear_no_progress_budget_override() noexcept {
    no_progress_override_ms_.store(0, std::memory_order_relaxed);
}

bool SceneCommandPipeline::no_progress_budget_is_override() const noexcept {
    return no_progress_override_ms_.load(std::memory_order_relaxed) > 0;
}

void SceneCommandPipeline::publish_tick_boundary() {
    heartbeat_.fetch_add(1, std::memory_order_release);
    // 边界完成 = DAG 又开始推进：先让以心跳序号为准的闩锁失效，再清掉记账值并记日志。
    const auto stamp = unresponsive_beat_.load(std::memory_order_acquire);
    if (stamp != kNoUnresponsiveBeat) {
        unresponsive_beat_.store(kNoUnresponsiveBeat, std::memory_order_release);
        CFW_LOG_NOTICE(
            "[Ecs/StructuralCommand] the systems DAG is advancing again (heartbeat #{}); "
            "structural requests are accepted again",
            static_cast<unsigned long long>(heartbeat_.load(std::memory_order_relaxed)));
    }
}

std::uint64_t SceneCommandPipeline::heartbeat() const noexcept {
    return heartbeat_.load(std::memory_order_acquire);
}

bool SceneCommandPipeline::unresponsive() const noexcept {
    const auto stamp = unresponsive_beat_.load(std::memory_order_acquire);
    return stamp != kNoUnresponsiveBeat &&
           stamp == heartbeat_.load(std::memory_order_acquire);
}

void SceneCommandPipeline::mark_unresponsive() noexcept {
    unresponsive_beat_.store(heartbeat(), std::memory_order_release);
}

void SceneCommandPipeline::on_dag_started() noexcept {
    owner_expected_.store(true, std::memory_order_release);
    stopped_.store(false, std::memory_order_release);
    unresponsive_beat_.store(kNoUnresponsiveBeat, std::memory_order_release);
}

void SceneCommandPipeline::notify_owner_expected() noexcept {
    owner_expected_.store(true, std::memory_order_release);
}

bool SceneCommandPipeline::owner_expected() const noexcept {
    return owner_expected_.load(std::memory_order_acquire);
}

std::size_t SceneCommandPipeline::on_dag_stopping(std::string_view reason) {
    stopped_.store(true, std::memory_order_release);
    // 先让外部收口方清掉"等下一次边界"的状态，再结算结构请求：两边互不依赖，
    // 但清理先做，日志里"结算了多少"后面不会再被停机任务影响。
    auto& channel = Ecs::StructuralCommandChannel::instance();
    channel.run_boundary_stop_tasks();
    const std::size_t settled = channel.fail_pending(reason);
    CFW_LOG_INFO(
        "[Ecs/StructuralCommand] DAG stopping: settled {} pending structural request(s) as "
        "failure",
        settled);
    return settled;
}

bool SceneCommandPipeline::stopped() const noexcept {
    return stopped_.load(std::memory_order_acquire);
}

bool SceneCommandPipeline::tick_boundary_installed() const noexcept {
    return boundary_installed_.load(std::memory_order_acquire);
}

void SceneCommandPipeline::notify_tick_boundary_installed() noexcept {
    boundary_installed_.store(true, std::memory_order_release);
}

}  // namespace Corona
