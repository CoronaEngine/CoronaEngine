#include <core/engine.h>
#include <core/engine_extensions.h>
#include <core/gpu_audit.h>
#include <host/html/html_host.h>
#include <host/html/html_panel_content.h>
#include <host/html/html_service.h>
#include <host/html/html_system.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/ui_host.h>
#include <systems/display/display_system.h>

#include <windows.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace Corona;
using namespace std::chrono_literals;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}
void verify_process() {
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY policy{};
    check(GetProcessMitigationPolicy(GetCurrentProcess(), ProcessChildProcessPolicy, &policy, sizeof(policy)) &&
          policy.NoChildProcessCreation, "child process creation is not prohibited");
}
template<class Predicate, class Poll>
void await(Predicate ready, Poll poll, const char* message) {
    const auto deadline = std::chrono::steady_clock::now() + 20s;
    while (!ready()) {
        check(std::chrono::steady_clock::now() < deadline, message);
        poll();
        std::this_thread::sleep_for(1ms);
    }
}
void exercise(EngineRuntime& engine, std::string_view mode) {
    const bool with_scene = mode == "--with-scene";
    auto service = Html::create_html_service();
    check(Html::register_engine_module(service), "HTML registration failed");
    check(Systems::UI::register_engine_module(Html::create_panel_content(service, HTML_DAG_PAGE)),
          "UI registration failed");
    auto systems = kEngineSystemHtml | kEngineSystemUi | kEngineSystemDisplay;
    if (with_scene) systems |= kEngineSystemOptics | kEngineSystemGeometry | kEngineSystemMechanics;
    check(engine.initialize({.systems = systems}), "initialization failed");
    if (mode == "--cancel-start") {
        auto& windows = Systems::UI::SdlWindowManager::instance();
        check(windows.main_surface(), "missing surface before start");
        const auto before = Gpu::Audit::snapshot();
        check(!before.submits && !before.presents, "Display submitted GPU work before start");
        const auto begin = std::chrono::steady_clock::now();
        engine.shutdown();
        engine.shutdown();
        check(std::chrono::steady_clock::now() - begin < 5s, "waited for an owner that never started");
        const auto after = Gpu::Audit::snapshot();
        check(!windows.main_surface() && !after.submits && !after.presents, "incomplete pre-start rollback");
        verify_process();
        return;
    }
    check(engine.start(), "start failed");
    verify_process();
    auto* manager = engine.system_manager();
    check(manager && manager->dag_enabled(), "missing DAG");
    auto display = std::dynamic_pointer_cast<Systems::DisplaySystem>(manager->get_system("Display"));
    auto& windows = Systems::UI::SdlWindowManager::instance();
    auto* surface = windows.main_surface();
    check(display && surface, "missing Display or SDL surface");
    const auto key = windows.find_by_surface(surface)->key();
    ImageReceipt latest_receipt{};
    auto receipt = [&] {
        if (auto sample = display->try_layer_receipt(key, LayerId::Second)) latest_receipt = *sample;
        return latest_receipt;
    };
    // Service native OS messages for window creation. Do not run UiSystem,
    // a CEF pump or any frame-forwarding code on the main thread.
    const auto native_only = [] { SDL_PumpEvents(); };
    await([&] { return receipt().presented > 0; }, native_only, "no direct HTML -> DAG delivery");
    const auto first = receipt();
    check(first.consumer != std::this_thread::get_id() && first.last.width > 0 && first.last.height > 0 &&
          first.bytes >= std::uint64_t(first.last.width) * first.last.height * 4, "invalid DAG receipt");
    check(!service->acquire_frame_reader(first.last.view), "two consumers on the same view");
    check(first.uploaded && first.presented <= first.uploaded && first.uploads <= first.count, "bad upload sequence");
    manager->pause_all();
    const auto before = Gpu::Audit::snapshot();
    check(service->post(first.last.view, Html::Invalidate{}), "redraw refused");
    await([&] { return receipt().presented > first.last.sequence; }, native_only, "no present while paused");
    const auto after = Gpu::Audit::snapshot();
    check(after.ticks && after.ui_upload_bytes > before.ui_upload_bytes && after.presents > before.presents &&
          after.submits > after.off_dag_submits && !after.off_dag_presents, "missing DAG upload or present");
    check(with_scene || !after.off_dag_submits, "host GPU submission in HTML-only runtime");

    // A static document should not be uploaded or presented again at tick rate.
    auto stable = receipt();
    auto since = after.ticks;
    await([&] {
        const auto latest = receipt();
        if (latest.last.sequence != stable.last.sequence || latest.presented != latest.last.sequence ||
            latest.presented != stable.presented) {
            stable = latest;
            since = Gpu::Audit::snapshot().ticks;
            return false;
        }
        return Gpu::Audit::snapshot().ticks >= since + 12;
    }, native_only, "static document never settled");
    check(stable.uploads == receipt().uploads && stable.presents == receipt().presents,
          "redundant upload or presentation");
    manager->resume_all();
    const auto pump = [&] { check(engine.pump_ui(), "native pump failed"); };
    check(SDL_SetWindowSize(windows.main_window(), 704, 512), "resize failed");
    await([&] {
        const auto latest = receipt();
        return latest.last.width == 704 && latest.last.height == 512 && latest.presented == latest.last.sequence && latest.consumer == first.consumer;
    }, pump, "resized CPU frame not delivered");
    check(SDL_HideWindow(windows.main_window()), "hide failed");
    pump();
    const auto hidden_sequence = receipt().last.sequence;
    check(SDL_ShowWindow(windows.main_window()), "restore failed");
    await([&] {
        const auto latest = receipt();
        return latest.last.width == 704 && latest.last.height == 512 && latest.presented > hidden_sequence;
    }, pump, "restore did not repaint at unchanged size");
    verify_process();
    const auto final = receipt();
    const auto rendered = Gpu::Audit::snapshot();
    std::printf("DAG frames=%llu, uploads=%llu (%llu bytes), submits=%llu, off-DAG=%llu, presents=%llu\n",
                final.count, final.uploads, rendered.ui_upload_bytes, rendered.submits,
                rendered.off_dag_submits, rendered.presents);
    // Stop while scene updates are paused. Surface retirement is still live.
    manager->pause_all();
    engine.shutdown();
    engine.shutdown();
    const auto stopped = Gpu::Audit::snapshot();
    check((with_scene || !stopped.off_dag_submits) && !stopped.off_dag_presents,
          "host submitted display work during resize or teardown");
    const auto retired = display->try_layer_receipt(key, LayerId::Second);
    check(retired && !retired->count && !windows.main_surface(), "surface not retired");
    verify_process();
}
} // namespace

int main(int argc, char** argv) {
    const auto* enabled = std::getenv("CORONA_RUN_GPU_SMOKE");
    if (!enabled || std::string_view(enabled) != "1") return 77;
    if (auto rc = Corona::Html::initialize_for_process(argc, argv)) return *rc;
    Corona::EngineRuntime engine;
    try {
        exercise(engine, argc > 1 ? argv[1] : "");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        engine.shutdown();
        return 1;
    }
    Corona::clear_engine_system_providers();
    return 0;
}
