#include <core/engine.h>
#include <core/engine_extensions.h>
#include <host/html/html_host.h>
#include <host/html/html_service.h>
#include <host/html/html_system.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/ui_host.h>
#include <host/ui/window_system.h>
#include <services/host_services/input_queue.h>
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
void exercise_windows(EngineRuntime& engine, Html::HtmlService& service, std::string_view mode) {
    auto* systems = engine.system_manager();
    auto html = std::dynamic_pointer_cast<Html::HtmlSystem>(systems->get_system("HTML"));
    auto native = std::dynamic_pointer_cast<Systems::WindowSystem>(systems->get_system("UI"));
    auto& windows = Systems::UI::SdlWindowManager::instance();
    const auto main = windows.find_by_surface(windows.main_surface())->key();
    check(html && native && main, "missing native or HTML owner");
    const auto other = native->create_window("Second page", 384, 288);
    const auto first = html->view_for(main), second = html->view_for(other);
    check(other && other != main && first && second && first != second, "windows did not get independent views");
    const auto pump = [&] { check(engine.pump_ui() && native->is_running(), "main window unexpectedly closed"); };
    if (mode == "--two-windows") {
        auto display = std::dynamic_pointer_cast<Systems::DisplaySystem>(systems->get_system("Display"));
        std::uint64_t previous_revision = 0;
        const auto presented = [&](WindowKey key, UiViewId view, std::uint32_t width) {
            const auto sample = display->try_layer_receipt(key, LayerId::Second);
            if (!sample || html->view_for(key) != view || sample->last.width != width ||
                !sample->presented || sample->presented != sample->last.sequence) return false;
            if (view == second) previous_revision = sample->binding_revision;
            return view == first || view == second || sample->binding_revision > previous_revision;
        };
        await([&] { return presented(main, first, 640) && presented(other, second, 384); },
              pump, "independent pages did not reach both swapchains");
        systems->pause_all();
        check(SDL_SetWindowSize(windows.find(other)->window, 432, 312), "secondary resize failed");
        await([&] { return presented(other, second, 432) && presented(main, first, 640); },
              pump, "secondary geometry changed the primary or stalled while paused");
        html->detach_page(other);
        check(!html->view_for(other) && !service.post(second, Html::Invalidate{}), "retired view accepted input");
        check(html->attach_page(other), "replacement failed");
        const auto replacement = html->view_for(other);
        check(replacement && replacement != second && html->attach_page(other) &&
              html->view_for(other) == replacement, "two live views for one window");
        await([&] { return presented(other, replacement, 432); }, pump, "replacement never displayed");
        // A browser can still be opening when its native parent is closed.
        for (int i = 0; i < 3; ++i) {
            const auto transient = native->create_window("Close before paint", 192, 128);
            check(transient && native->close_window(transient), "early close failed");
            await([&] { return !windows.find(transient); }, pump, "early close left an orphaned window");
        }
        systems->resume_all();
    } else {
        // Real CEF pages without a presentation module. No implicit reader
        // may claim either mailbox. Probe the page's own response to SDL.
        const auto color = [&](UiViewId view, unsigned channel) {
            const auto frame = service.take_latest_frame(view);
            if (!frame || frame->height < 40 || frame->width < 40) return false;
            const auto offset = 4 * (frame->width * (frame->height - 16) + 8);
            return frame->bgra[offset + channel] == 255 && frame->bgra[offset + 3] == 255 &&
                   frame->bgra[offset + ((channel + 1) % 3)] == 0 && frame->bgra[offset + ((channel + 2) % 3)] == 0;
        };
        const auto expect = [&](UiViewId view, unsigned channel, const char* message) {
            check(service.post(view, Html::Invalidate{}), "redraw failed");
            await([&] { return color(view, channel); }, pump, message);
        };
        const auto click = [&](WindowKey target, int x) {
            SDL_Event e{};
            e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            e.button.windowID = target.id;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.down = true;
            e.button.clicks = 1;
            e.button.x = static_cast<float>(x);
            e.button.y = 19;
            check(SDL_PushEvent(&e), "press enqueue failed");
            e.type = SDL_EVENT_MOUSE_BUTTON_UP;
            e.button.down = false;
            check(SDL_PushEvent(&e), "release enqueue failed");
            pump();
        };
        expect(first, 0, "missing primary CPU page");
        expect(second, 0, "missing secondary CPU page");
        const bool player = mode == "--player-input";
        Host::set_game_input_mode(player ? 0 : 2);
        (void)Host::drain_input_events();
        click(other, 53);
        expect(second, 2, "secondary click did not reach its document");
        expect(first, 0, "secondary click also reached the primary");
        click(main, 37);
        const auto game = Host::drain_input_events();
        unsigned presses = 0;
        for (const auto& input : game) if (input.kind == "mouse" && input.event == "down") {
            check(input.x == 37, "secondary entered the gameplay queue");
            ++presses;
        }
        check(presses == 1, "primary game input missing or duplicated");
        if (player) {
            expect(first, 0, "gameplay input leaked to HTML");
            Host::set_game_input_mode(1);
            click(main, 37);
        }
        expect(first, 2, "menu or editor Stop was unreachable");
        SDL_Event key{};
        key.type = SDL_EVENT_KEY_DOWN;
        key.key.windowID = main.id;
        key.key.key = SDLK_R;
        key.key.scancode = SDL_SCANCODE_R;
        key.key.down = true;
        check(SDL_PushEvent(&key), "reload key enqueue failed");
        pump();
        expect(first, 1, "primary document failed to reload");
        expect(second, 2, "primary navigation affected the other document");
        Host::set_game_input_mode(0);
    }
    SDL_Event close{};
    close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    close.window.windowID = other.id;
    check(SDL_PushEvent(&close), "close enqueue failed");
    await([&] { return !windows.find(other); }, pump, "secondary did not retire");
    check(html->view_for(main) == first && !html->view_for(other) && !native->close_window(other) &&
          service.post(first, Html::Invalidate{}), "secondary close affected the main page");
    engine.shutdown();
    check(!windows.main_surface(), "main surface survived shutdown");
}

void exercise(EngineRuntime& engine, std::string_view mode) {
    const bool with_scene = mode == "--with-scene";
    auto service = Html::create_html_service();
    check(Html::register_engine_module(service, HTML_DAG_PAGE), "HTML registration failed");
    check(Systems::UI::register_engine_module(),
          "UI registration failed");
    auto systems = kEngineSystemHtml | kEngineSystemUi;
    const bool input = mode == "--window-input" || mode == "--player-input";
    if (!input) systems |= kEngineSystemDisplay;
    if (with_scene) systems |= kEngineSystemOptics | kEngineSystemGeometry | kEngineSystemMechanics;
    check(engine.initialize({.systems = systems}), "initialization failed");
    if (mode == "--cancel-start") {
        auto& windows = Systems::UI::SdlWindowManager::instance();
        check(windows.main_surface(), "missing surface before start");
        const auto before = engine.system_manager()->get_system_stats("Display");
        check(before.name == "Display" && !before.total_update_calls, "unexpected Display update before start");
        const auto begin = std::chrono::steady_clock::now();
        engine.shutdown();
        engine.shutdown();
        check(std::chrono::steady_clock::now() - begin < 5s, "waited for an owner that never started");
        check(!windows.main_surface(), "incomplete pre-start rollback");
        verify_process();
        return;
    }
    check(engine.start(), "start failed");
    verify_process();
    if (input || mode == "--two-windows") {
        exercise_windows(engine, *service, mode);
        return;
    }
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
    // Service native OS messages for window creation. Do not run WindowSystem,
    // a CEF pump or any frame-forwarding code on the main thread.
    const auto native_only = [] { SDL_PumpEvents(); };
    await([&] { return receipt().presented > 0; }, native_only, "no direct HTML -> DAG delivery");
    const auto first = receipt();
    check(first.consumer != std::thread::id{} && first.consumer != std::this_thread::get_id() &&
          first.last.width > 0 && first.last.height > 0 &&
          first.bytes >= std::uint64_t(first.last.width) * first.last.height * 4, "invalid DAG receipt");
    const auto html = std::dynamic_pointer_cast<Html::HtmlSystem>(manager->get_system("HTML"));
    const auto view = html->view_for(key);
    check(view && !service->acquire_frame_reader(view), "two consumers on the same view");
    check(first.uploaded && first.presented <= first.uploaded && first.uploads <= first.count, "bad upload sequence");
    manager->pause_all();
    ImageReceipt before{};
    await([&] {
        const auto sample = display->try_layer_receipt(key, LayerId::Second);
        if (!sample || !sample->presented) return false;
        before = *sample;
        return true;
    }, native_only, "no Display receipt after pause");
    check(service->post(view, Html::Invalidate{}), "redraw refused");
    await([&] {
        const auto latest = receipt();
        return latest.presented > before.last.sequence && latest.uploads > before.uploads &&
               latest.presents > before.presents;
    }, native_only, "no upload and present while paused");
    check(latest_receipt.consumer == first.consumer && latest_receipt.uploaded >= latest_receipt.presented,
          "redraw changed consumer or presented an unuploaded frame");

    // Display continues to run as the DAG tail while scene updates are paused.
    const auto updates = [&] { return manager->get_system_stats("Display").total_update_calls; };
    auto stable = receipt();
    auto since = updates();
    await([&] {
        const auto now = updates();
        const auto sample = display->try_layer_receipt(key, LayerId::Second);
        if (!sample) return false;
        const auto& latest = *sample;
        if (latest.last.sequence != stable.last.sequence || latest.presented != latest.last.sequence ||
            latest.presented != stable.presented) {
            stable = latest;
            since = now;
            return false;
        }
        if (now < since + 12) return false;
        check(stable.uploads == latest.uploads && stable.presents == latest.presents,
              "redundant upload or presentation");
        return true;
    }, native_only, "static document never settled");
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
    check(final.consumer == first.consumer, "restore changed the frame consumer");
    std::printf("Display updates=%llu, frames=%llu (%llu bytes received), uploads=%llu, presents=%llu\n",
                updates(), final.count, final.bytes, final.uploads, final.presents);
    // Stop while scene updates are paused. Surface retirement is still live.
    manager->pause_all();
    engine.shutdown();
    engine.shutdown();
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
