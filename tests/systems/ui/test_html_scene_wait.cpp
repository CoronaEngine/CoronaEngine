// The desktop host must keep servicing real HTML while a scene boundary is held.
#include <CoronaEngine.h>
#include <core/engine.h>
#include <ecs/structural_commands.h>
#include <host/html/html_host.h>
#include <host/html/dynamic_bridge.h>
#include "../../html_test_page.h"
#include <host/html/html_service.h>
#include <host/html/html_system.h>
#include <host/scene_bridge/scene_bridge.h>
#include <host/ui/input_router.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <semaphore>
#include <stdexcept>
#include <thread>

namespace {
using namespace Corona::Html;
using namespace std::chrono_literals;
using Corona::Systems::UI::InputRouter;
using Clock = std::chrono::steady_clock;
std::binary_semaphore entered{0}, resume{0};
std::atomic<bool> hold{}, expired{};

void boundary() {
    if (!hold.exchange(false)) return;
    entered.release();
    if (!resume.try_acquire_for(30s)) expired = true;
}

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

template <class Action>
void with_paused_scene(Action action) {
    hold = true;
    struct Release { ~Release() { resume.release(); } } release;
    check(entered.try_acquire_for(2s), "scene did not reach boundary");
    const auto before = Corona::tick_boundary_count();
    action();
    check(!expired && Corona::tick_boundary_count() == before, "scene advanced before the click completed");
}

enum class Color { Red = 0xff0000, Yellow = 0xffff00, Green = 0x00ff00, Blue = 0x0000ff, Failure = 0xff00ff };

void wait_for_color(HtmlService& service, ViewId id, Color expected) {
    const auto input = expected == Color::Yellow || expected == Color::Green;
    const auto deadline = Clock::now() + (input ? 2s : 10s);
    while (Clock::now() < deadline) {
        service.pump();
        for (const auto& event : service.drain_events())
            check(event.kind != Event::Kind::Failed, "browser creation failed");
        if (auto frame = service.take_latest_frame(id)) {
            const auto& p = frame->bgra;
            if (p.size() == 120 * 80 * 4 && p[3] == 255) {
                const auto rgb = static_cast<Color>((p[2] << 16) | (p[1] << 8) | p[0]);
                check(rgb != Color::Failure, "camera Promise or camera.list assertion failed in JS");
                if (rgb == expected) return;
            }
        }
        std::this_thread::sleep_for(1ms);
    }
    throw std::runtime_error(expected == Color::Red ? "missing ready frame" :
                             expected == Color::Yellow ? "camera.create did not yield to the page" :
                             expected == Color::Green ? "missing input frame while scene paused" :
                                                        "missing camera confirmation after resume");
}

void push_button(bool down) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    event.button.windowID = 35;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.down = down;
    event.button.clicks = 1;
    event.button.x = 30;
    event.button.y = 40;
    check(SDL_PushEvent(&event), "input rejected");
}

void route_events(InputRouter& input) {
    SDL_Event event{};
    while (SDL_PollEvent(&event)) input.route(event);
}

void exercise(Corona::Sdk::Engine& engine, HtmlService& service) {
    ViewDesc page;
    page.width = 120;
    page.height = 80;
    page.url = R"(data:text/html,<body style='margin:0;background:red' onmousedown="this.style.background='lime'"></body>)";
    const auto id = service.create_view(page);
    check(bool(id), "view rejected");
    wait_for_color(service, id, Color::Red);
    InputRouter input(&service);
    input.set_layout({{id, 35, {10, 20, 120, 80}}});
    push_button(true);
    push_button(false);
    with_paused_scene([&] {
        const auto start = Clock::now();
        engine.poll_host();
        const auto polled = Clock::now();
        check(polled - start < 150ms, "host waited for the 200ms scene timeout");
        route_events(input);
        check(input.focused() == id, "focus missing");
        wait_for_color(service, id, Color::Green);
        std::printf("Host poll %.3f ms, click to CPU frame %.3f ms with scene paused\n",
                    std::chrono::duration<double, std::milli>(polled - start).count(),
                    std::chrono::duration<double, std::milli>(Clock::now() - polled).count());
    });
    input.reset();
    check(service.close_view(id), "close rejected");
}

void exercise_camera(HtmlService& service) {
    ViewDesc page;
    page.width = 120;
    page.height = 80;
    page.url = html_test_page(R"JS(<body style="margin:0;background:black"><script>
        const api = window.coronaNative;
        const scene = api['scene.create']('camera-test');
        let pending = false, released = false;
        document.onmousedown = async () => {
            try {
                const result = api['camera.create'](scene, {view:{open:true,width:640,height:480}});
                if (!(result instanceof Promise)) throw Error('expected Promise');
                pending = true;
                document.body.style.background = 'yellow';
                const id = await result;
                pending = false;
                if (!released || !Number.isSafeInteger(id) || id <= 0) throw Error('bad camera ID or order');
                api['camera.set_active'](scene, id);
                const rows = api['camera.list'](scene);
                if (rows.length !== 1 || rows[0].id !== id || !rows[0].active) throw Error('camera mismatch');

                const invalid = api['camera.create'](999999);
                if (!(invalid instanceof Promise)) throw Error('missing rejection Promise');
                const rejected = await invalid.then(() => false, error => error != null && String(error).length > 0);
                if (!rejected) throw Error('invalid scene accepted');
                document.body.style.background = 'blue';
            } catch (error) {
                console.error(String(error));
                document.body.style.background = 'magenta';
            }
        };
        document.onmouseup = () => {
            released = pending;
            if (pending) document.body.style.background = 'lime';
            else document.body.style.background = 'magenta';
        };
        document.body.style.background = 'red';
    </script></body>)JS");
    configure_page_bridge(page.url, {"scene.create", "camera.create", "camera.set_active", "camera.list"});
    const auto id = service.create_view(page);
    check(bool(id), "camera view rejected");
    wait_for_color(service, id, Color::Red);
    InputRouter input(&service);
    input.set_layout({{id, 35, {10, 20, 120, 80}}});
    auto& channel = Corona::Ecs::StructuralCommandChannel::instance();
    Corona::Ecs::StructuralCommandChannel::Stats before{};
    with_paused_scene([&] {
        before = channel.stats();
        push_button(true);
        route_events(input);
        // Even a saturated pool must not prevent the JS handler from painting.
        wait_for_color(service, id, Color::Yellow);
        // Startup GPU preparation can occupy every utility worker for several
        // seconds. Wait separately for the real SDK request before sending up.
        const auto deadline = Clock::now() + 20s;
        while (channel.stats().requested == before.requested && Clock::now() < deadline) {
            service.pump();
            std::this_thread::sleep_for(1ms);
        }
        check(channel.stats().requested == before.requested + 1, "camera request was not queued exactly once");
        push_button(false);
        route_events(input);
        wait_for_color(service, id, Color::Green);
        const auto during = channel.stats();
        check(during.applied == before.applied && during.failed == before.failed,
              "camera request settled before scene resume");
    });
    wait_for_color(service, id, Color::Blue);
    check(channel.stats().applied > before.applied, "camera command did not complete");
    input.reset();
    check(service.close_view(id), "camera close rejected");
}
}  // namespace

int main(int argc, char* argv[]) {
    using namespace Corona::Sdk;
    if (auto rc = Corona::Html::initialize_for_process(argc, argv)) return *rc;
    auto& engine = Engine::instance();
    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemMechanics | kSystemGeometry | kSystemHtml;
    desc.tick_rate = 60;
    if (engine.initialize(desc) != Status::Unsupported) return 1;
    auto service = Corona::Html::create_html_service();
    if (!Corona::Html::register_engine_module(service) || engine.initialize(desc) != Status::Ok) return 1;
    int result = 0;
    try {
        check(Bridge::register_scene_bridge(), "scene bridge registration failed");
        check(Corona::Ecs::add_tick_boundary_task(&boundary), "no systems DAG");
        check(SDL_Init(SDL_INIT_EVENTS), "SDL initialization failed");
        exercise(engine, *service);
        exercise_camera(*service);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        result = 1;
    }
    engine.shutdown();
    Bridge::unregister_scene_bridge();
    SDL_Quit();
    return result;
}
