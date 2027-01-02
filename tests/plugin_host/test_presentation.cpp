#include <abi/services/application.h>
#include <abi/services/presentation.h>
#include <core/engine_extensions.h>
#include <host/application_services.h>
#include <host/plugin_host/plugin_host.h>
#include <host/game_launch.h>
#include <systems/common/image/presentation_events.h>
#include <systems/common/window/window_events.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <thread>

using namespace Corona;
namespace {
void check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "Failure: %s\n", message);
        std::exit(1);
    }
}
struct Probe {
    int stops{}, pumps{}, opens{}, inputs{};
    bool active{};
};
corona_presentation_client callbacks(Probe& probe) {
    corona_presentation_client c{};
    c.user = &probe;
    c.activate = [](void* p) { static_cast<Probe*>(p)->active = true; };
    c.stop = [](void* p) { ++static_cast<Probe*>(p)->stops; };
    c.pump = [](void* p) { ++static_cast<Probe*>(p)->pumps; };
    c.opened = [](void* p, const corona_window_info* w) {
        check(w->key.generation == 4 && w->width == 300 && w->pixel_width == 600, "window geometry");
        ++static_cast<Probe*>(p)->opens;
    };
    c.input = [](void* p, corona_window, const corona_window_input* event) {
        check(event->kind == CORONA_COMPOSITION && event->utf16_offsets &&
              std::string_view(event->utf8, event->length) == "input", "IME payload");
        ++static_cast<Probe*>(p)->inputs;
        return 0;
    };
    c.closing = [](void*, corona_window) { return 0; };
    c.prepare_wait = [](void*, uint32_t) { return 12u; };
    return c;
}
void exercise(bool rollback) {
    Probe a, b;
    {
        Host::PluginHost host;
        check(Host::publish_presentation(host), "publish");
        auto* api = static_cast<const corona_presentation_api*>(host.get_service(
            CORONA_PRESENTATION_SERVICE, 1, sizeof(corona_presentation_api)));
        check(api && !host.get_service(CORONA_PRESENTATION_SERVICE, 2, 1), "discovery");
        auto first = callbacks(a), second = callbacks(b);
        if (rollback) second.prepare = [](void*) -> abi_status { return ABI_INTERNAL; };
        void* h = nullptr;
        void* peer = nullptr;
        check(api->subscribe(api->host, &first, &h) == ABI_OK, "first");
        check(api->subscribe(api->host, &second, &peer) == ABI_OK, "second");
        check(Host::install_presentation(), "install");
        check(api->subscribe(api->host, &first, &h) == ABI_NOT_READY, "reject late subscriptions");
        auto system = create_engine_system(kEngineSystemPresentation, nullptr);
        check(system && system->initialize(nullptr) != rollback, "prepare");
        if (rollback) {
            check(a.stops == 1 && b.stops == 0, "rollback prepared clients");
        } else {
            using namespace std::chrono_literals;
            system->start();
            check(a.active && b.active, "activation");
            auto& events = WindowEvents::instance();
            auto& layers = PresentationEvents::instance();
            layers.open();
            WindowInfo window{{15, 4}, nullptr, true, {300, 100, 600, 200, 0, 0, true}};
            corona_window id{15, 4};
            events.opened(window);
            check(a.opens == 1 && b.opens == 1, "window fanout");
            check(!events.input(window.key, WindowInput::Composition{"input", 0, 2, true}) &&
                  a.inputs == 1 && b.inputs == 1, "input backpressure and broadcast");
            check(api->bind(h, id, 1) == ABI_OK && api->bind(peer, id, 1) != ABI_OK, "exclusive overlay");
            auto changes = layers.drain();
            check(changes.size() == 1 && std::get<LayerBindingChanged>(changes.front()).source,
                  "layer source");
            int releases = 0;
            uint8_t pixels[4]{};
            corona_surface_frame frame{1, 1, 1, pixels, 4, &releases, [](void* p) { ++*static_cast<int*>(p); }};
            check(api->submit(h, id, &frame) == ABI_OK && !releases, "lease");
            check(api->submit(h, id, &frame) == ABI_INVALID_ARGUMENT && releases == 1, "sequence");
            frame.bytes = 3;
            check(api->submit(h, id, &frame) != ABI_OK && releases == 2, "malformed lease");
            frame.bytes = 4;
            check(api->submit(h, {15, 3}, &frame) == ABI_STALE_HANDLE && releases == 3, "generation");
            check(api->unbind(peer, id) != ABI_OK, "ownership");
            std::atomic<int> signals{};
            check(events.prepare_wait(100ms, [&] { ++signals; }) == 12ms, "deadline");
            std::thread worker([&] {
                check(api->unbind(h, id) == ABI_WRONG_THREAD, "owner thread");
                api->wake(h);
                api->wake(h);
            });
            worker.join();
            check(signals == 1 && events.prepare_wait(100ms, {}) == 0ms, "one-shot wake");
            corona_window_feedback cursor{CORONA_CURSOR, CORONA_CURSOR_LINK};
            check(api->feedback(h, id, &cursor) == ABI_OK, "cursor");
            events.progress();
            auto replies = events.drain_feedback();
            check(a.pumps == 1 && replies.size() == 1 && replies[0].cursor == WindowInput::Cursor::Link,
                  "owner pump");
            WindowClose close;
            events.closing(window.key, close);
            check(!close.complete() && releases == 4, "release on close");
            check(api->closed(h, id) == ABI_OK && !close.complete(), "other client outstanding");
            check(api->closed(peer, id) == ABI_OK && close.complete(), "parent released");
            check(api->closed(peer, id) == ABI_STALE_HANDLE, "duplicate acknowledgement");
            layers.close();
        }
        system->stop();
        system->shutdown();
        check(a.stops == 1 && b.stops == !rollback, "idempotent stop");
    }
    Host::release_presentation();
}
void check_optional_client(bool fail_registration) {
    Host::PluginHost host;
    check(Host::publish_presentation(host), "publish optional presentation");
    Startup::PluginConfig config;
    config.name = "test_ok";
    config.path = CORONA_TEST_PLUGIN_PATH;
    config.required = false;
    config.options = fail_registration ? R"({"fail_prepare":true,"fail_init":true})"
                                       : R"({"fail_prepare":true})";
    std::string error;
    check(host.load({config}, &error) && error.empty(), "optional client does not block loading");
    check(Host::install_presentation(), "install surviving clients");
    auto system = create_engine_system(kEngineSystemPresentation, nullptr);
    if (fail_registration) {
        check(!system, "failed plugin registration leaves no presentation client");
    } else {
        check(system && system->initialize(nullptr), "optional prepare failure isolated");
        system->start();
        system->update();
        const auto failures = host.take_failures();
        check(failures.size() == 1 && !failures.front().required &&
              failures.front().message == "presentation prepare failed", "optional prepare diagnostic");
        system->shutdown();
    }
    Host::release_presentation();
}
void check_editor(int argc, char** argv) {
    Host::PageBindings bindings;
    static std::function<void(Host::ScriptValue)> pending;
    bindings.subscribe_scene = [](int64_t, std::function<void(Host::ScriptValue)> notify) -> std::shared_ptr<void> {
        pending = std::move(notify);
        return std::make_shared<int>(1);
    };
    bindings.reflection = []() -> Host::ScriptBinding {
        return [](std::string_view op, const Host::ScriptValue& data) {
            if (op != "echo") throw std::runtime_error("unknown");
            return data;
        };
    };
    GameLaunch::set_environment("CORONA_GAME_PROJECT", "");
    Host::PluginHost editor;
    check(Host::publish_application_services(editor, argc, argv, bindings), "editor services");
    auto* api = static_cast<const corona_editor_api*>(editor.get_service(
        CORONA_EDITOR_SERVICE, 1, sizeof(corona_editor_api)));
    check(api && api->post_background, "editor service available");
    int notified = 0;
    void* watch{};
    {
        Host::PluginContext owner("watcher");
        watch = api->subscribe_owned(owner.token(), 1,
            [](void* user, const char*) { ++*static_cast<int*>(user); }, &notified,
            [](void* user) { *static_cast<int*>(user) += 10; });
        check(watch != nullptr, "owned watch registered");
        pending(nullptr);
        check(notified == 1, "active notification");
        auto session = Host::plugin_session(owner.token());
        static std::promise<void> started, resume;
        check(api->post_owned(owner.token(), [] {
            started.set_value();
            resume.get_future().wait_for(std::chrono::seconds(5));
        }), "accept owned task");
        check(started.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready,
              "owned task started");
        auto closing = std::async(std::launch::async, [session] { session->fail_startup("retired"); });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (session->active && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        check(!session->active && closing.wait_for(std::chrono::milliseconds(20)) == std::future_status::timeout,
              "retirement waits for running callbacks");
        resume.set_value();
        closing.get();
        check(!api->post_owned(owner.token(), [] {}), "retired session rejects tasks");
        pending(nullptr);
        check(notified == 11, "retirement cancels retained callbacks and releases user once");
    }
    api->unsubscribe_owned(watch);
    pending(nullptr);
    check(notified == 11, "late unsubscribe is safe");
    check(!api->post_background(nullptr), "reject an empty background task");
    static std::promise<std::thread::id> ran;
    auto done = ran.get_future();
    check(api->post_background([] { ran.set_value(std::this_thread::get_id()); }), "accept task");
    check(done.wait_for(std::chrono::seconds(5)) == std::future_status::ready &&
          done.get() != std::this_thread::get_id(), "editor tasks must never run inline");
    auto* session = api->open();
    std::string result;
    auto receive = [](void* p, const char* text) { *static_cast<std::string*>(p) = text; };
    check(api->call(session, "echo", "[1,2]", receive, &result) == ABI_OK && result == "[1,2]", "message");
    check(api->call(session, "invalid", "{}", receive, &result) != ABI_OK && result == "unknown", "error");
    api->close(session);
    GameLaunch::set_environment("CORONA_GAME_PROJECT", ".");
    Host::PluginHost game;
    check(Host::publish_application_services(game, argc, argv, bindings) &&
          !game.get_service(CORONA_EDITOR_SERVICE, 1, 1), "no editor privileges in game");
}
}  // namespace

int main(int argc, char** argv) {
    exercise(false);
    exercise(true);
    check_optional_client(true);
    check_optional_client(false);
    check_editor(argc, argv);
    return 0;
}
