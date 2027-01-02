// The desktop host must keep servicing real HTML while a scene boundary is held.
#include <CoronaEngine.h>
#include <core/engine.h>
#include <ecs/structural_commands.h>
#include <html/standalone.h>
#include <html/dynamic_bridge.h>
#include "../../html_test_page.h"
#include <html/html_service.h>
#include <html/html_system.h>
#include <reflection/scene/registration.h>
#include <reflection/host/editor_reflection.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <semaphore>
#include <stdexcept>
#include <thread>

namespace {
using namespace Corona::Html;
using namespace std::chrono_literals;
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

void click(HtmlService& service, ViewId view, bool pressed) {
    if (pressed) check(service.post_input(view, Focus{true}), "focus rejected");
    check(service.post_input(view, MouseClick{{20, 20, {}}, MouseButton::Left, !pressed, 1}),
          "input rejected");
}

void exercise(Corona::Sdk::Engine& engine, HtmlService& service) {
    ViewDesc page;
    page.width = 120;
    page.height = 80;
    page.url = R"(data:text/html,<body style='margin:0;background:red' onmousedown="this.style.background='lime'"></body>)";
    const auto id = service.create_view(page);
    check(bool(id), "view rejected");
    wait_for_color(service, id, Color::Red);
    with_paused_scene([&] {
        const auto start = Clock::now();
        engine.poll_host();
        const auto polled = Clock::now();
        check(polled - start < 150ms, "host waited for the 200ms scene timeout");
        click(service, id, true);
        click(service, id, false);
        wait_for_color(service, id, Color::Green);
        std::printf("Host poll %.3f ms, click to CPU frame %.3f ms with scene paused\n",
                    std::chrono::duration<double, std::milli>(polled - start).count(),
                    std::chrono::duration<double, std::milli>(Clock::now() - polled).count());
    });
    check(service.close_view(id), "close rejected");
}

void exercise_camera(HtmlService& service) {
    ViewDesc page;
    page.width = 120;
    page.height = 80;
    page.url = html_test_page(R"JS(<body style="margin:0;background:black"><script>
        const api = window.coronaNative.__reflection;
        let scene;
        let pending = false, released = false;
        document.onmousedown = async () => {
            try {
                const result = api('invoke', {target:scene, name:'create_camera', args:[{view:{open:true,width:640,height:480}}]});
                if (!(result instanceof Promise)) throw Error('expected Promise');
                pending = true;
                document.body.style.background = 'yellow';
                const camera = await result;
                const id = await api('get', {target:camera, name:'id'});
                pending = false;
                if (!released || !Number.isSafeInteger(id) || id <= 0) throw Error('bad camera ID or order');
                await api('invoke', {target:camera, name:'activate'});
                const rows = await api('get', {target:scene, name:'cameras', fields:['id','active']});
                if (rows.length !== 1 || rows[0].id !== id || !rows[0].active) throw Error('camera mismatch');

                const invalid = api('invoke', {target:{scene:999999}, name:'create_camera'});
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
        api('invoke', {name:'engine.create_scene', args:['camera-test']}).then(ref => {
            scene = ref;
            document.body.style.background = 'red';
        }, () => document.body.style.background = 'magenta');
    </script></body>)JS");
    configure_page_bridge(page.url, nullptr, {.reflection = &Corona::Host::editor_reflection});
    const auto id = service.create_view(page);
    check(bool(id), "camera view rejected");
    wait_for_color(service, id, Color::Red);
    auto& channel = Corona::Ecs::StructuralCommandChannel::instance();
    Corona::Ecs::StructuralCommandChannel::Stats before{};
    with_paused_scene([&] {
        before = channel.stats();
        click(service, id, true);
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
        click(service, id, false);
        wait_for_color(service, id, Color::Green);
        const auto during = channel.stats();
        check(during.applied == before.applied && during.failed == before.failed,
              "camera request settled before scene resume");
    });
    wait_for_color(service, id, Color::Blue);
    check(channel.stats().applied > before.applied, "camera command did not complete");
    check(service.close_view(id), "camera close rejected");
}
}  // namespace

int main(int argc, char* argv[]) {
    using namespace Corona::Sdk;
    if (auto rc = Corona::Html::initialize_for_process(argc, argv)) return *rc;
    auto& engine = Engine::instance();
    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemMechanics | kSystemGeometry | kSystemPresentation;
    desc.tick_rate = 60;
    if (engine.initialize(desc) != Status::Unsupported) return 1;
    auto service = Corona::Html::create_html_service();
    if (!Corona::Html::register_engine_module(service) || engine.initialize(desc) != Status::Ok) return 1;
    int result = 0;
    try {
        check(SceneReflection::install(), "scene reflection registration failed");
        check(Corona::Ecs::add_tick_boundary_task(&boundary), "no systems DAG");
        exercise(engine, *service);
        exercise_camera(*service);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        result = 1;
    }
    engine.shutdown();
    SceneReflection::uninstall();
    return result;
}
