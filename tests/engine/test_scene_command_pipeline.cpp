/**
 * @file test_scene_command_pipeline.cpp
 * @brief SceneCommandPipeline phase order and runtime ownership.
 */

#include <ecs/structural_commands.h>
#include <kernel/core/runtime_context.h>
#include <runtime_support.h>
#include <scene_command_pipeline.h>
#include <systems/geometry/scene_commands.h>
#include <systems/mechanics/mechanics_structural_commands.h>
#include <systems/optics/environment_commands.h>

#include <chrono>
#include <cstdio>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

void check_impl(bool ok, const char* text, const char* file, int line) {
    ++g_checks;
    if (!ok) {
        std::fprintf(stderr, "  [FAIL] %s:%d: %s\n", file, line, text);
        ++g_failures;
    }
}

#define CHECK(cond) check_impl((cond), #cond, __FILE__, __LINE__)

std::vector<int> g_phase_calls;

bool phase_one() {
    g_phase_calls.push_back(1);
    return false;
}

bool phase_two() {
    g_phase_calls.push_back(2);
    return false;
}

bool phase_three() {
    g_phase_calls.push_back(3);
    return false;
}

bool phase_four() {
    g_phase_calls.push_back(4);
    return false;
}

void test_pipeline_diagnostics_aggregate_the_four_channels() {
    Corona::RuntimeContext context;
    auto& structural = context.add<Corona::Ecs::StructuralCommandChannel>();
    auto& scene = context.add<Corona::SceneCommandChannel>();
    auto& mechanics = context.add<Corona::MechanicsStructuralChannel>();
    auto& environment = context.add<Corona::EnvironmentCommandChannel>();
    (void)context.add<Corona::Kernel::CommandBoundary>();
    auto& pipeline = context.add<Corona::SceneCommandPipeline>();
    (void)structural;
    (void)mechanics;

    Corona::SceneCommand scene_command{};
    scene_command.scene_handle = 0x1234;
    scene_command.kind = Corona::SceneCommandKind::SetEnabled;
    scene_command.flag = false;
    CHECK(scene.commands().push(scene_command));

    Corona::EnvironmentUpdateCommand environment_command{};
    environment_command.environment_handle = 0x5678;
    environment_command.fields = Corona::EnvironmentField::Exposure;
    environment_command.exposure = 2.0f;
    CHECK(environment.commands().push(environment_command));

    auto diagnostics = pipeline.diagnostics();
    CHECK(diagnostics[0].name == "Structural");
    CHECK(diagnostics[1].name == "Scene");
    CHECK(diagnostics[2].name == "MechanicsStructural");
    CHECK(diagnostics[3].name == "Environment");
    CHECK(diagnostics[1].queued >= 1);
    CHECK(diagnostics[1].pushed >= 1);
    CHECK(diagnostics[3].queued >= 1);
    CHECK(diagnostics[3].pushed >= 1);

    (void)scene.commands().drain();
    (void)environment.commands().drain();
    diagnostics = pipeline.diagnostics();
    CHECK(diagnostics[1].queued == 0);
    CHECK(diagnostics[3].queued == 0);
    CHECK(diagnostics[1].drained >= 1);
    CHECK(diagnostics[3].drained >= 1);
}

}  // namespace

int main() {
    using Corona::RuntimeContext;
    using Corona::SceneCommandPipeline;

    {
        g_phase_calls.clear();
        SceneCommandPipeline pipeline({&phase_one, &phase_two, &phase_three, &phase_four});
        const auto before = Corona::tick_boundary_count();
        const std::vector<int> expected{1, 2, 3, 4};
        CHECK(!pipeline.apply_tick_boundary());
        CHECK(g_phase_calls == expected);
        CHECK(Corona::tick_boundary_count() == before + 1);
    }

    {
        RuntimeContext context;
        auto& pipeline = context.add<SceneCommandPipeline>();
        CHECK(&SceneCommandPipeline::instance() == &pipeline);
    }

    {
        RuntimeContext context;
        auto& channel = context.add<Corona::Ecs::StructuralCommandChannel>();
        auto& boundary = context.add<Corona::Kernel::CommandBoundary>();
        auto& pipeline = context.add<SceneCommandPipeline>();
        CHECK(&Corona::Kernel::CommandBoundary::instance() == &boundary);

        channel.notify_owner_expected();
        CHECK(pipeline.owner_expected());

        channel.on_dag_started();
        CHECK(!pipeline.stopped());

        const auto before_heartbeat = pipeline.heartbeat();
        channel.publish_tick_boundary();
        CHECK(pipeline.heartbeat() == before_heartbeat + 1);

        channel.set_no_progress_budget(std::chrono::milliseconds{123});
        const auto expected_budget = std::chrono::milliseconds{123};
        CHECK(pipeline.no_progress_budget() == expected_budget);
        pipeline.clear_no_progress_budget_override();
        CHECK(!pipeline.no_progress_budget_is_override());

        pipeline.notify_tick_boundary_installed();
        CHECK(pipeline.tick_boundary_installed());

        pipeline.mark_unresponsive();
        CHECK(pipeline.unresponsive());
        pipeline.publish_tick_boundary();
        CHECK(!pipeline.unresponsive());

        auto pending = Corona::Ecs::submit_structural_command_async(
            Corona::Ecs::StructuralPayload{Corona::Ecs::CreateTransformPayload{}},
            "pipeline_stop", false);
        CHECK(pending != nullptr);
        CHECK(!pending->ready());

        const auto settled = pipeline.on_dag_stopping("test");
        CHECK(settled == 1);
        CHECK(pipeline.stopped());
        CHECK(channel.stopped());
        CHECK(pending->ready());
        CHECK(!pending->result().ok());

        channel.on_dag_started();
        CHECK(!pipeline.stopped());
    }

    test_pipeline_diagnostics_aggregate_the_four_channels();

    if (g_failures == 0) {
        std::printf("SceneCommandPipelineTests: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
