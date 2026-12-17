#include "scene_command_pipeline.h"

#include "runtime_support.h"

#include <ecs/structural_commands.h>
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

}  // namespace Corona
