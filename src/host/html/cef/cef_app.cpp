#include "cef_process.h"

#include "cef_osr_mode.h"

#include <utility>

namespace Corona::Html {

namespace {

class CoronaCefApp final : public CefApp, public CefBrowserProcessHandler {
   public:
    explicit CoronaCefApp(SchedulePump schedule) : schedule_(std::move(schedule)) {}

    CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }

    void OnScheduleMessagePumpWork(int64_t delay_ms) override {
        // CEF can call this on any thread. Only notify the owner of the loop.
        if (schedule_) schedule_(delay_ms);
    }

    CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override {
        return create_cef_render_process_handler();
    }

    void OnBeforeCommandLineProcessing(
        const CefString& process_type,
        CefRefPtr<CefCommandLine> command_line) override {
        append_cef_command_line_switches(command_line, cef_gpu_enabled());
        if (process_type.empty()) {
            command_line->RemoveSwitch("single-process");
            command_line->AppendSwitch("single-process");
        }
    }

   private:
    const SchedulePump schedule_;
    IMPLEMENT_REFCOUNTING(CoronaCefApp);
};

}  // namespace

CefRefPtr<CefApp> create_cef_app(SchedulePump schedule) {
    return new CoronaCefApp(std::move(schedule));
}

void append_cef_command_line_switches(CefRefPtr<CefCommandLine> command_line,
                                      bool gpu_enabled) {
    // Load-bearing. Do not drop either without an equivalent replacement:
    //  * the Vue bundle is an ES-module graph served from file://, and Chromium refuses to load
    //    that without this switch;
    //  * the CEF package ships no cef_sandbox.lib (build_tools/cmake/corona_cef.cmake:63 sets the path but
    //    nothing links it), so no sandbox is compiled in and CEF must be told not to use one.
    command_line->AppendSwitch("allow-file-access-from-files");
    command_line->AppendSwitch("no-sandbox");

    // Removed 2026-10-06 (P0-2 in docs/development/cef-ui-risk-optimization-tasks.md):
    //  * "disable-web-security" - disabled the same-origin policy outright. Not needed: every
    //    native call goes through the typed V8 contract, and the UI was verified to
    //    load, resolve resources and drive a real project with the switch gone.
    //  * "allow-file-access"    - not a Chromium switch: its only occurrence in libcef.dll is
    //    the prefix of "allow-file-access-from-files", so it never did anything.
    // `expect_exact_switch_set` in tests/systems/ui/test_cef_app.cpp pins this list.

    if (gpu_enabled) {
        command_line->AppendSwitch("enable-gpu-rasterization");
        command_line->AppendSwitch("enable-zero-copy");
    } else {
        command_line->AppendSwitch("disable-gpu");
        command_line->AppendSwitch("disable-gpu-compositing");
    }
    command_line->AppendSwitch("disable-extensions");
    command_line->AppendSwitch("disable-component-extensions-with-background-pages");
    command_line->AppendSwitch("enable-net-benchmarking");
    command_line->AppendSwitch("disable-pdf-extension");
    command_line->AppendSwitch("disable-pdf-viewer");
    command_line->AppendSwitch("disable-component-update");
    command_line->AppendSwitch("disable-background-networking");
    command_line->AppendSwitch("disable-accelerated-video-decode");

    command_line->AppendSwitchWithValue("js-flags", "--max-old-space-size=1024");
}

}  // namespace Corona::Html
