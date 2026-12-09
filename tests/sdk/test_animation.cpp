// ============================================================================
// SDK 动画 API（P0）：参数校验与未就绪语义
//
// 真实片段的求值/切换由 tests/resource/test_animation_player.cpp 覆盖；这里验证公开入口
// 的状态映射，不依赖模型导入与 GPU。
// ============================================================================
#include <corona/sdk/corona_sdk.h>

#include <cstdio>

namespace {

int g_failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

}  // namespace

int main() {
    using namespace Corona::Sdk;

    const auto engine_status = Engine::instance().initialize();
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    Engine& engine = Engine::instance();

    auto scene_result = engine.create_scene();
    CHECK(static_cast<bool>(scene_result));
    if (!scene_result) return 1;
    Scene scene = std::move(scene_result).value();

    ActorDesc desc{};
    corona_actor_desc_default(&desc);
    desc.name = "no-animation";
    desc.guid = "no-animation";
    auto actor_result = scene.create_actor(desc);
    CHECK(static_cast<bool>(actor_result));
    if (!actor_result) return 1;
    Actor actor = std::move(actor_result).value();

    engine.tick(0.0);
    engine.tick(0.0);

    // The player exists (geometry always carries one) but the model has no clips yet.
    const auto state = actor.animation_state();
    CHECK(state.clips.empty());
    CHECK(state.load_status == "loading");
    CHECK(state.current_clip.empty());
    CHECK(!state.paused);

    // Invalid arguments are rejected before touching the player.
    CHECK(actor.play_animation("") == Status::InvalidArgument);
    CHECK(actor.play_animation("walk", -0.1f) == Status::InvalidArgument);

    // A model without animation reports NotReady rather than silently succeeding.
    CHECK(actor.play_animation("walk") == Status::NotReady);
    CHECK(actor.pause_animation(true) == Status::NotReady);

    // Destroyed actors answer StaleHandle instead of touching freed state.
    CHECK(scene.destroy_actor(actor) == Status::Ok);
    engine.tick(0.0);
    engine.tick(0.0);
    CHECK(actor.play_animation("walk") == Status::StaleHandle);

    if (g_failures == 0) std::printf("SdkAnimationTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}
