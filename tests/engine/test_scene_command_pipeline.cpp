/**
 * @file test_scene_command_pipeline.cpp
 * @brief SceneCommandPipeline phase order and runtime ownership.
 */

#include <ecs/structural_commands.h>
#include <kernel/core/runtime_context.h>
#include <runtime_support.h>
#include <scene_command_pipeline.h>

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
        auto& pipeline = context.add<SceneCommandPipeline>();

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

        pipeline.on_dag_stopping("test");
        CHECK(pipeline.stopped());
        CHECK(channel.stopped());

        channel.on_dag_started();
        CHECK(!pipeline.stopped());
    }

    if (g_failures == 0) {
        std::printf("SceneCommandPipelineTests: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
