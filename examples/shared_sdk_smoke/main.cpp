#include <cstdio>
#include <cstdlib>

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <vector>

namespace {

LONG WINAPI unhandled_filter(EXCEPTION_POINTERS* info) {
    std::printf("!! unhandled exception 0x%08lX at %p\n",
                info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress);
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    HANDLE process = GetCurrentProcess();
    if (SymInitialize(process, nullptr, TRUE)) {
        void* frames[48] = {};
        const USHORT count = CaptureStackBackTrace(0, 48, frames, nullptr);
        IMAGEHLP_SYMBOL64* symbol = reinterpret_cast<IMAGEHLP_SYMBOL64*>(
            std::calloc(1, sizeof(IMAGEHLP_SYMBOL64) + 512));
        if (symbol != nullptr) {
            symbol->SizeOfStruct = sizeof(IMAGEHLP_SYMBOL64);
            symbol->MaxNameLength = 512;
            for (USHORT i = 0; i < count; ++i) {
                DWORD64 displacement = 0;
                const char* name = "<unknown>";
                if (SymGetSymFromAddr64(process, reinterpret_cast<DWORD64>(frames[i]),
                                        &displacement, symbol)) {
                    name = symbol->Name;
                }
                IMAGEHLP_LINE64 line{};
                line.SizeOfStruct = sizeof(line);
                DWORD line_displacement = 0;
                if (SymGetLineFromAddr64(process, reinterpret_cast<DWORD64>(frames[i]),
                                         &line_displacement, &line)) {
                    std::printf("  #%02u %p %s+0x%llx (%s:%lu)\n", i, frames[i], name,
                                static_cast<unsigned long long>(displacement), line.FileName,
                                line.LineNumber);
                } else {
                    std::printf("  #%02u %p %s+0x%llx\n", i, frames[i], name,
                                static_cast<unsigned long long>(displacement));
                }
            }
            std::free(symbol);
        }
    }
    std::fflush(stdout);
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace
#endif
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
    // 默认只装场景栈；CORONA_SMOKE_OPTICS=1 时加上 Optics/Acoustics，复现原始崩溃场景。
    desc.systems = kSystemGeometry | kSystemMechanics;
    if (std::getenv("CORONA_SMOKE_OPTICS") != nullptr) {
        desc.systems = kSystemsScene;
    }
    desc.tick_rate = 60;

#ifdef _WIN32
    SetUnhandledExceptionFilter(unhandled_filter);
#endif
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