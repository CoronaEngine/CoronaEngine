// SHARED SDK 最小复现：只装配 Geometry + Mechanics，验证"场景栈能否在 DLL 里启动"。
//
// 这是隔离变量的第一步：不带 Optics / Display / UI / Script。消费方只链接 corona::sdk，
// 不链接 CoronaEngine。

#include <corona/sdk/corona_sdk.h>

#include <cstdio>
#include <cstdlib>
#ifdef _WIN32
#include <windows.h>
#endif

int main() {
    using namespace Corona::Sdk;

    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemGeometry | kSystemMechanics;
    desc.tick_rate = 60;

    Engine& engine = Engine::instance();
    if (engine.initialize(desc) != Status::Ok) {
        std::fprintf(stderr, "shared smoke: initialize failed\n");
        return 1;
    }

    auto scene_result = engine.create_scene();
    if (!scene_result) {
        std::fprintf(stderr, "shared smoke: create_scene failed\n");
        return 1;
    }
    Scene scene = std::move(scene_result).value();

    ActorDesc actor{};
    corona_actor_desc_default(&actor);
    actor.name = "box";
    auto actor_result = scene.create_actor(actor);
    if (!actor_result) {
        std::fprintf(stderr, "shared smoke: create_actor failed\n");
        return 1;
    }
    Actor box = std::move(actor_result).value();

    for (int frame = 0; frame < 30; ++frame) {
        engine.tick(1.0 / 60.0);
    }

    const Transform transform = box.transform();
    std::printf("shared smoke: frames=30 actors=%zu position=(%.2f, %.2f, %.2f)\n",
                scene.actor_count(), transform.position.x, transform.position.y,
                transform.position.z);

    std::printf("step: destroy_actor\n"); std::fflush(stdout);
    scene.destroy_actor(box);
    std::printf("step: destroy_scene\n"); std::fflush(stdout);
    engine.destroy_scene(scene);
    std::printf("step: shutdown\n"); std::fflush(stdout);
    engine.shutdown();
    std::printf("shared smoke: all checks passed\n"); std::fflush(stdout);
    // TerminateProcess 不触发 DLL_PROCESS_DETACH：确认崩溃是否发生在 DLL 卸载阶段。
#ifdef _WIN32
    ::TerminateProcess(::GetCurrentProcess(), 0);
#else
    std::_Exit(0);
#endif
    return 0;
}
