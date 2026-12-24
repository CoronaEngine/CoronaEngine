#include <host/html/html_scheduler.h>
#include <chrono>
#include <thread>
#include <host/html/cef/cef_client.h>
#include <host/html/cef/cef_osr_mode.h>
#include <host/html/cef/cef_paths.h>
#include <host/html/cef/cef_process.h>
#include <host/html/html_host.h>
#include <host/html/cef/cef_view.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <iostream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

int run_cef_lifecycle_test(bool close_before_created);

namespace {

void set_test_env(const char* key, const char* value) {
#ifdef _WIN32
    _putenv_s(key, value);
#else
    if (*value) setenv(key, value, 1);
    else unsetenv(key);
#endif
}

void require(bool condition, std::string_view message) {
    if (condition) {
        return;
    }
    std::cerr << "CefAppTests failed: " << message << '\n';
    std::exit(1);
}

// Switches this app appends. `allow-file-access` and `disable-web-security` used to sit here;
// both were removed deliberately (see expect_exact_switch_set and the P0-2 record in
// docs/development/cef-ui-risk-optimization-tasks.md).
constexpr std::array<std::string_view, 11> kCommonSwitches{
    // Load-bearing. Do not drop these without an equivalent replacement:
    "allow-file-access-from-files",  // the Vue bundle is an ES-module graph served over file://
    "no-sandbox",                    // the CEF package ships no cef_sandbox.lib, so no sandbox is compiled in
    // Footprint / hygiene:
    "disable-extensions",
    "disable-component-extensions-with-background-pages",
    "enable-net-benchmarking",
    "disable-pdf-extension",
    "disable-pdf-viewer",
    "disable-component-update",
    "disable-background-networking",
    "disable-accelerated-video-decode",
    "js-flags",
};

void expect_common_switches(CefRefPtr<CefCommandLine> command_line) {
    for (const auto switch_name : kCommonSwitches) {
        require(command_line->HasSwitch(std::string(switch_name)), switch_name);
    }

    require(command_line->GetSwitchValue("js-flags").ToString().find("--max-old-space-size=") == 0,
            "js-flags must set the V8 old-space ceiling");
}

// Pins the *exact* set of Chromium switches we append, so neither an accidental addition nor an
// accidental removal can slip through unnoticed. `disable-web-security` in particular must never
// come back without a deliberate, documented reason: it disables the same-origin policy outright,
// and the app does not need it because native calls use the typed V8 binding.
void expect_exact_switch_set(CefRefPtr<CefCommandLine> command_line, bool gpu_enabled,
                            bool browser_process = false) {
    std::set<std::string> expected;
    for (const auto switch_name : kCommonSwitches) {
        expected.insert(std::string(switch_name));
    }
    if (browser_process) {
        expected.insert("single-process");
    }
    if (gpu_enabled) {
        expected.insert("enable-gpu-rasterization");
        expected.insert("enable-zero-copy");
    } else {
        expected.insert("disable-gpu");
        expected.insert("disable-gpu-compositing");
    }

    CefCommandLine::SwitchMap switches;
    command_line->GetSwitches(switches);
    std::set<std::string> actual;
    for (const auto& entry : switches) {
        actual.insert(entry.first.ToString());
    }

    std::vector<std::string> unexpected;
    std::vector<std::string> missing;
    std::set_difference(actual.begin(), actual.end(), expected.begin(), expected.end(),
                        std::back_inserter(unexpected));
    std::set_difference(expected.begin(), expected.end(), actual.begin(), actual.end(),
                        std::back_inserter(missing));

    for (const auto& name : unexpected) {
        std::cerr << "CefAppTests: unexpected Chromium switch appended: " << name << '\n';
    }
    for (const auto& name : missing) {
        std::cerr << "CefAppTests: expected Chromium switch is missing: " << name << '\n';
    }
    require(unexpected.empty() && missing.empty(),
            "the appended Chromium switch set must match the documented list exactly");
}

void expect_gpu_disabled_switches(CefRefPtr<CefCommandLine> command_line) {
    require(command_line->HasSwitch("disable-gpu"), "software OSR must disable the GPU");
    require(command_line->HasSwitch("disable-gpu-compositing"),
            "software OSR must disable GPU compositing");
    require(!command_line->HasSwitch("enable-gpu-rasterization"),
            "software OSR must not enable GPU rasterization");
}

void expect_gpu_enabled_switches(CefRefPtr<CefCommandLine> command_line) {
    require(command_line->HasSwitch("enable-gpu-rasterization"),
            "accelerated OSR must enable GPU rasterization");
    require(command_line->HasSwitch("enable-zero-copy"), "accelerated OSR must enable zero copy");
    require(!command_line->HasSwitch("disable-gpu"), "accelerated OSR must not disable the GPU");
    require(!command_line->HasSwitch("disable-gpu-compositing"),
            "accelerated OSR must not disable GPU compositing");
}

void test_app_contract() {
    auto app = Corona::Html::create_cef_app();
    require(app != nullptr, "CEF app factory returned null");
    // The render-process handler is what installs window.coronaNative from the runtime registry.
    require(app->GetRenderProcessHandler() != nullptr,
            "renderer handler must be installed to inject the dynamic bridge");

    auto command_line = CefCommandLine::CreateCommandLine();
    command_line->InitFromString("corona_cef_app_tests.exe");
    app->OnBeforeCommandLineProcessing({}, command_line);

    expect_common_switches(command_line);
    if (Corona::Html::cef_gpu_enabled()) {
        expect_gpu_enabled_switches(command_line);
    } else {
        expect_gpu_disabled_switches(command_line);
    }
    expect_exact_switch_set(command_line, Corona::Html::cef_gpu_enabled(), true);

    auto forced_accelerated = CefCommandLine::CreateCommandLine();
    forced_accelerated->InitFromString("corona_cef_app_tests.exe");
    Corona::Html::append_cef_command_line_switches(forced_accelerated, true);
    expect_common_switches(forced_accelerated);
    expect_gpu_enabled_switches(forced_accelerated);
    expect_exact_switch_set(forced_accelerated, true);

    auto forced_software = CefCommandLine::CreateCommandLine();
    forced_software->InitFromString("corona_cef_app_tests.exe");
    Corona::Html::append_cef_command_line_switches(forced_software, false);
    expect_common_switches(forced_software);
    expect_gpu_disabled_switches(forced_software);
    expect_exact_switch_set(forced_software, false);
}

void test_host_pumped_process_policy() {
    using namespace Corona::Html;
    auto app = create_cef_app();
    for (const char* input : {"corona_cef_app_tests.exe",
                             "corona_cef_app_tests.exe --single-process=false"}) {
        auto browser_line = CefCommandLine::CreateCommandLine();
        browser_line->InitFromString(input);
        app->OnBeforeCommandLineProcessing({}, browser_line);
        require(browser_line->HasSwitch("single-process"),
                "the host-pumped bridge requires an in-process renderer");
        require(browser_line->GetSwitchValue("single-process").empty(),
                "external values must not replace the C++ process policy");
        expect_exact_switch_set(browser_line, cef_gpu_enabled(), true);
    }

    auto child_line = CefCommandLine::CreateCommandLine();
    child_line->InitFromString("corona_cef_app_tests.exe --type=renderer");
    app->OnBeforeCommandLineProcessing("renderer", child_line);
    require(!child_line->HasSwitch("single-process"), "do not inject browser process mode into children");
}

void test_external_pump_scheduling() {
    using namespace Corona::Html;
    using namespace std::chrono_literals;
    HtmlScheduler scheduler;
    auto app = create_cef_app([&](int64_t ms) { scheduler.schedule(ms); });
    auto handler = app->GetBrowserProcessHandler();
    require(handler != nullptr, "external scheduler missing");
    int notifications = 0;
    auto notify = [&] { ++notifications; };
    require(scheduler.prepare_wait(5s, notify) == 5s, "idle wait shortened");
    std::thread producer([&] {
        handler->OnScheduleMessagePumpWork(1000);
        handler->OnScheduleMessagePumpWork(500);
    });
    producer.join();
    require(notifications == 1, "an earlier timer must wake the owner exactly once");
    require(scheduler.prepare_wait(5s, notify) <= 500ms, "CEF deadline ignored");
    handler->OnScheduleMessagePumpWork(10000);
    require(scheduler.prepare_wait(5s, notify) == 5s, "new deadline must replace old timer");
    scheduler.wake();
    handler->OnScheduleMessagePumpWork(10000);
    require(scheduler.prepare_wait(5s, notify) == 0ms, "timer lost a queued command");
    scheduler.begin_pump();
    require(scheduler.prepare_wait(5s, notify) == 5s, "pending wake not consumed");
    handler->OnScheduleMessagePumpWork(-1);
    require(scheduler.prepare_wait(5s, notify) == 0ms, "negative delay must run immediately");
    scheduler.begin_pump();
    scheduler.prepare_wait(5s, notify);
    scheduler.stop();
    handler->OnScheduleMessagePumpWork(0);
    scheduler.wake();
    require(notifications == 3, "unexpected wake during shutdown");
}

void test_popup_wiring() {
    CefRefPtr<Corona::Html::OffscreenRenderHandler> handler =
        new Corona::Html::OffscreenRenderHandler();
    auto view = std::make_shared<Corona::Html::CefView>();
    auto& tab = *view;
    int wakeups = 0;
    handler->SetNotify([&] { ++wakeups; });
    handler->SetView(view);

    view->width = 120;
    view->height = 90;
    view->screen_x = -1200;
    view->screen_y = 70;
    view->scale_x = 1.5f;
    view->scale_y = 2.0f;
    int x = 0, y = 0;
    require(handler->GetScreenPoint(nullptr, 24, 7, x, y) && x == -1164 && y == 84,
            "screen coordinates must follow the physical origin and both axes");
    CefScreenInfo screen;
    require(handler->GetScreenInfo(nullptr, screen) && screen.device_scale_factor == 1.0f &&
            screen.rect.width == 120 && screen.rect.height == 90, "logical OSR extent changed");
    handler->OnImeCompositionRangeChanged(nullptr, CefRange(0, 3),
                                           {CefRect(1, 2, 3, 4), CefRect(5, 6, 7, 8)});
    require(view->caret_dirty && view->ime_caret.x == 5 && view->ime_caret.height == 8,
            "IME bounds must clamp to the last character");

    handler->OnPopupShow(nullptr, true);
    handler->OnPopupSize(nullptr, CefRect(10, 20, 4, 3));
    require(tab.popup.visible(), "popup visibility must be recorded from OnPopupShow");
    require(tab.popup.x() == 10 && tab.popup.y() == 20,
            "popup origin must be recorded from OnPopupSize");

    tab.buffer_dirty = false;
    std::vector<std::uint8_t> popup_bgra(4u * 3u * 4u, 0x22);
    handler->OnPaint(nullptr, PET_POPUP, {}, popup_bgra.data(), 4, 3);
    require(!tab.popup.empty(), "popup pixels must be cached from PET_POPUP paint");
    require(tab.popup.width() == 4 && tab.popup.height() == 3,
            "popup pixel dimensions must be recorded");
    require(tab.buffer_dirty, "popup paint must request a texture re-upload");

    tab.buffer_dirty = false;
    std::vector<std::uint8_t> view_bgra(8u * 8u * 4u, 0x33);
    handler->OnPaint(nullptr, PET_VIEW, {}, view_bgra.data(), 8, 8);
    require(tab.pixel_buffer.size() == 8u * 8u * 4u, "view pixels must still be captured");
    require(tab.buffer_dirty, "view paint must request a texture re-upload");

    tab.buffer_dirty = false;
    handler->OnPopupShow(nullptr, false);
    require(!tab.popup.visible(), "popup must be hidden after OnPopupShow(false)");
    require(tab.buffer_dirty, "hiding the popup must request a re-upload to erase it");
    require(wakeups == 6, "IME, show, move, popup paint, view paint and hide must all wake the service");
    handler->OnPopupShow(nullptr, true);
    handler->OnPopupSize(nullptr, CefRect(10, 20, 4, 3));
    require(tab.popup.empty(), "a reopened popup must wait for its own pixels");

    handler->SetView(nullptr);
}

void test_browser_process_startup() {
#ifdef _WIN32
    PROCESS_MITIGATION_CHILD_PROCESS_POLICY policy{};
    require(GetProcessMitigationPolicy(GetCurrentProcess(), ProcessChildProcessPolicy, &policy, sizeof(policy))
                && policy.NoChildProcessCreation,
            "Windows child process prohibition is missing");
#endif
    require(Corona::Html::was_cef_process_prepared(),
            "browser startup state was not recorded");
}

}  // namespace

void test_windowless_frame_rate_resolution() {
    using Corona::Html::resolve_windowless_frame_rate;

    set_test_env("CORONA_CEF_FRAME_RATE", "");
    require(resolve_windowless_frame_rate() == 60, "unset frame rate must default to 60");

    set_test_env("CORONA_CEF_FRAME_RATE", "30");
    require(resolve_windowless_frame_rate() == 30, "env must override the frame rate");

    set_test_env("CORONA_CEF_FRAME_RATE", "1");
    require(resolve_windowless_frame_rate() == 1, "1 must be accepted as a lower bound");

    set_test_env("CORONA_CEF_FRAME_RATE", "0");
    require(resolve_windowless_frame_rate() == 60, "zero must fall back to the default");

    set_test_env("CORONA_CEF_FRAME_RATE", "-5");
    require(resolve_windowless_frame_rate() == 60, "negative must fall back to the default");

    set_test_env("CORONA_CEF_FRAME_RATE", "abc");
    require(resolve_windowless_frame_rate() == 60, "garbage must fall back to the default");

    set_test_env("CORONA_CEF_FRAME_RATE", "30fps");
    require(resolve_windowless_frame_rate() == 60, "trailing garbage must not be silently parsed");

    set_test_env("CORONA_CEF_FRAME_RATE", "1000");
    require(resolve_windowless_frame_rate() == 240, "too-large values must clamp to 240");

    set_test_env("CORONA_CEF_FRAME_RATE", "");
}

void test_remote_debugging_port_policy() {
    using Corona::Html::resolve_remote_debugging_port;

    // The caller passes its build's default; both branches are asserted here so the
    // release/debug policy stays testable from a single build configuration.
    constexpr int kReleaseDefault = 0;
    constexpr int kDebugDefault = 9222;

    set_test_env("CORONA_CEF_REMOTE_DEBUG_PORT", "");
    require(resolve_remote_debugging_port(kReleaseDefault) == 0,
            "release builds must not open a DevTools port by default");
    require(resolve_remote_debugging_port(kDebugDefault) == kDebugDefault,
            "debug builds must keep the historical 9222 default");

    set_test_env("CORONA_CEF_REMOTE_DEBUG_PORT", "9333");
    require(resolve_remote_debugging_port(kReleaseDefault) == 9333,
            "an explicit port must be honoured in release builds too");
    require(resolve_remote_debugging_port(kDebugDefault) == 9333,
            "an explicit port must override the debug default");

    for (const char* disabled : {"0", "off", "false", "no", "OFF"}) {
        set_test_env("CORONA_CEF_REMOTE_DEBUG_PORT", disabled);
        require(resolve_remote_debugging_port(kDebugDefault) == 0,
                "an explicit disable value must close the port");
    }

    for (const char* invalid : {"abc", "-1", "70000", "9222x", "65536", " "}) {
        set_test_env("CORONA_CEF_REMOTE_DEBUG_PORT", invalid);
        require(resolve_remote_debugging_port(kDebugDefault) == 0,
                "an invalid value must fail closed instead of falling back to a port");
    }

    set_test_env("CORONA_CEF_REMOTE_DEBUG_PORT", "65535");
    require(resolve_remote_debugging_port(kDebugDefault) == 65535,
            "the highest valid port must be accepted");

    set_test_env("CORONA_CEF_REMOTE_DEBUG_PORT", "");
}

void test_remote_debugging_port_wiring() {
    using Corona::Html::apply_remote_debugging_port;
    using Corona::Html::cef_remote_debugging_port;

    // A correct policy is worthless if it never reaches CefSettings, so assert the wiring
    // rather than only the resolver.
    set_test_env("CORONA_CEF_REMOTE_DEBUG_PORT", "9777");
    CefSettings explicit_settings;
    explicit_settings.remote_debugging_port = 12345;
    apply_remote_debugging_port(explicit_settings);
    require(explicit_settings.remote_debugging_port == 9777,
            "CefSettings must take the explicitly configured debugging port");

    set_test_env("CORONA_CEF_REMOTE_DEBUG_PORT", "");
    CefSettings default_settings;
    default_settings.remote_debugging_port = 12345;
    apply_remote_debugging_port(default_settings);
    require(default_settings.remote_debugging_port == cef_remote_debugging_port(),
            "CefSettings must take the build default when no port is configured");
}

void test_osr_mode_resolution() {
    using Corona::Html::CefOsrMode;
    using Corona::Html::resolve_cef_osr_mode;

    // The default was flipped to GPU compositing after that path was measured (gpu-process CPU
    // ~5.77 -> ~0.64 cores) and visually verified. Resolution is a pure function so every case
    // stays assertable from one build, unlike the cached cef_osr_mode().
    require(resolve_cef_osr_mode(nullptr) == CefOsrMode::GpuSoftware,
            "an unset OSR mode must default to GPU compositing");
    require(resolve_cef_osr_mode("") == CefOsrMode::GpuSoftware,
            "a blank OSR mode must default to GPU compositing");

    require(resolve_cef_osr_mode("gpu") == CefOsrMode::GpuSoftware,
            "gpu must select GPU compositing");
    require(resolve_cef_osr_mode("1") == CefOsrMode::SharedTexture,
            "1 must select the shared-texture path");
    require(resolve_cef_osr_mode("software") == CefOsrMode::Software,
            "software must remain explicitly selectable so the previous path stays reachable");

    for (const char* disabled : {"0", "false", "off", "no", "FALSE", "Off"}) {
        require(resolve_cef_osr_mode(disabled) == CefOsrMode::Software,
                "an explicit disable value must select software compositing");
    }

    // Now that GPU is the default, an unrecognized value must fall back to the default rather
    // than silently dropping the user onto the slow path.
    require(resolve_cef_osr_mode("gpuu") == CefOsrMode::GpuSoftware,
            "an unrecognized value must fall back to the default, not to software");
    require(resolve_cef_osr_mode(" GPU ") == CefOsrMode::GpuSoftware,
            "surrounding whitespace must not change the selected mode");
}

void test_cef_unicode_paths() {
    using Corona::Html::local_path_to_url;
    using Corona::Html::set_cef_path;
#ifdef _WIN32
    const auto path = std::filesystem::path(L"C:\\Users\\中文用户\\AppData\\Local\\缓存 #1") /
                      std::wstring(180, L'x') / std::wstring(100, L'y');
    CefSettings settings;
    set_cef_path(settings.root_cache_path, path);
    require(CefString(&settings.root_cache_path).ToWString() == path.wstring(),
            "CEF must preserve Unicode cache paths longer than MAX_PATH");
    require(local_path_to_url("C:/中文 #100%/index.html") ==
                "file:///C:/%E4%B8%AD%E6%96%87%20%23100%25/index.html",
            "local URLs must escape Unicode, spaces, fragments and literal percent signs");
#else
    require(local_path_to_url("/tmp/a #100%/index.html") == "file:///tmp/a%20%23100%25/index.html",
            "local URLs must escape spaces, fragments and literal percent signs");
#endif
    require(local_path_to_url("https://example.test/page#/route") ==
                "https://example.test/page#/route", "remote URLs must remain unchanged");
#ifdef _WIN32
    require(local_path_to_url(R"(\\server\share\a b.html)") ==
                "file://server/share/a%20b.html", "UNC URLs must retain their host");
#endif
}

int main(int argc, char* argv[]) {
    if (const auto exit_code = Corona::Html::initialize_for_process(argc, argv)) {
        return *exit_code;
    }
    test_browser_process_startup();
    const auto has_argument = [&](std::string_view argument) {
        return std::find(argv + 1, argv + argc, argument) != argv + argc;
    };
    if (has_argument("--cef-lifecycle-test")) {
        return run_cef_lifecycle_test(has_argument("--close-before-created"));
    }
    test_popup_wiring();
    test_host_pumped_process_policy();
    test_external_pump_scheduling();
    test_app_contract();
    test_windowless_frame_rate_resolution();
    test_remote_debugging_port_policy();
    test_remote_debugging_port_wiring();
    test_osr_mode_resolution();
    test_cef_unicode_paths();
    return 0;
}
