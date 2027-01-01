#include <core/engine.h>
#include <core/engine_extensions.h>
#include <html/standalone.h>
#include <html/html_service.h>
#include <html/html_system.h>
#include <kernel/system/i_system_context.h>
#include <kernel/system/system_base.h>

#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <thread>
#if defined(_WIN32)
#include <windows.h>
#endif

namespace {
using namespace Corona;
using namespace std::chrono_literals;

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

// UI depends on a ready service but must never start or stop it. Simulate an
// initialization failure after a view was requested, before engine.start().
class FailingUi final : public Kernel::SystemBase {
   public:
    std::string_view get_name() const override { return "UI"; }
    int get_priority() const override { return 40; }
    bool initialize(Kernel::ISystemContext* context) override {
        auto* html = context->get_system("HTML");
        if (html && html->get_state() == Kernel::SystemState::running) {
            retired = service->create_view({.url = "about:blank"});
            if (!service->close_view(retired)) return false;
            view = service->create_view({.url = "about:blank"});
        }
        return false;
    }
    void update() override {}
    void shutdown() override {}
    std::shared_ptr<Html::HtmlService> service;
    Html::ViewId retired{};
    Html::ViewId view{};
};

void exercise(EngineRuntime& engine, bool fail_ui) {
    auto service = Html::create_html_service();
    check(!Html::register_engine_module(nullptr), "null service registered");
    check(Html::register_engine_module(service), "HTML registration failed");
    check(!Html::register_engine_module(service), "duplicate HTML registration");
    check(!has_engine_system_provider(kEngineSystemUi), "unexpected native UI provider");
    if (fail_ui) {
        auto ui = std::make_shared<FailingUi>();
        ui->service = service;
        check(register_engine_system_provider({
            .bit = kEngineSystemUi, .name = "UI", .create = [ui] { return ui; }}), "UI registration failed");
        check(!engine.initialize({.systems = kEngineSystemPresentation | kEngineSystemUi}), "UI failure ignored");
        check(ui->retired && ui->view && ui->retired.slot == ui->view.slot &&
              ui->retired.generation != ui->view.generation, "HTML did not reissue the reserved slot");
        auto events = service->drain_events();
        check(events.size() == 2 &&
              events[0].view == ui->retired && events[0].kind == Html::Event::Kind::Closed &&
              events[1].view == ui->view && events[1].kind == Html::Event::Kind::Closed,
              "uncommitted views were not retired once per generation");
        check(!service->post(ui->view, Html::Invalidate{}), "rolled-back view accepted input");
        check(!service->create_view({.url = "about:blank"}), "HTML still running after UI failure");
        return;
    }
    check(engine.initialize({.systems = kEngineSystemPresentation}), "HTML-only initialization failed");
    auto* manager = engine.system_manager();
    check(manager != nullptr, "missing SystemManager");
    auto html = manager->get_system("HTML");
    check(html && manager->get_all_systems().size() == 1 && !manager->dag_enabled(),
          "HTML must be a standalone system outside the scene DAG");
    check(html->get_state() == Kernel::SystemState::running, "HTML unavailable during UI initialization");
    // No service.start(), service.shutdown(), or direct service.pump() here.
    // Keep the view open through engine.shutdown() to test browser retirement.
    const auto view = service->create_view({
        .url = "data:text/html,<body style='margin:0;background:red' onmousedown=\"this.style.background='lime'\"></body>",
        .width = 80, .height = 60});
    check(bool(view), "system did not start the supplied service");
    check(engine.start(), "engine start failed");
#if defined(_WIN32)
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY policy{};
    check(GetProcessMitigationPolicy(GetCurrentProcess(), ProcessChildProcessPolicy,
                                     &policy, sizeof(policy)) && policy.NoChildProcessCreation,
          "HTML running without the single-process policy");
#endif
    check(!engine.pump_ui(), "HTML claimed the native presentation pump");
    auto wait_for = [&](int red, int green) {
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        do {
#if !defined(_WIN32)
            engine.pump_ui();
#endif
            auto frame = service->take_latest_frame(view);
            if (frame && frame->bgra.size() == 80 * 60 * 4 &&
                frame->bgra[2] == red && frame->bgra[1] == green && frame->bgra[3] == 255) return;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        throw std::runtime_error("missing HTML CPU frame");
    };
    wait_for(255, 0);
    manager->pause_all();
    check(service->post(view, Html::Input{Html::Focus{true}}) &&
          service->post(view, Html::Input{Html::MouseClick{{10, 10, {}}, Html::MouseButton::Left, false, 1}}),
          "click rejected");
    wait_for(0, 255);
    manager->resume_all();
    engine.shutdown();
    check(html->get_state() == Kernel::SystemState::stopped, "system did not stop");
    check(!service->post(view, Html::Invalidate{}), "stale view accepted");
    check(!service->create_view({.url = "about:blank"}), "browser still accepting views");
}
}  // namespace

int main(int argc, char** argv) {
    if (auto rc = Corona::Html::initialize_for_process(argc, argv)) return *rc;
    Corona::EngineRuntime engine;
    try {
        exercise(engine, argc == 2 && std::string_view(argv[1]) == "--fail-ui");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        engine.shutdown();
        return 1;
    }
    Corona::clear_engine_system_providers();
    return 0;
}
