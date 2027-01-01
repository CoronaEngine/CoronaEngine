#pragma once

#include <include/cef_app.h>
#include <functional>

namespace Corona::Html {

using SchedulePump = std::function<void(int64_t)>;
CefRefPtr<CefApp> create_cef_app(SchedulePump schedule = {});
bool was_cef_process_prepared();
CefMainArgs cef_main_args();

void append_cef_command_line_switches(CefRefPtr<CefCommandLine> command_line,
                                      bool gpu_enabled);

CefRefPtr<CefRenderProcessHandler> create_cef_render_process_handler();
// In single-process mode the browser and renderer can acknowledge close separately.
bool cef_renderer_idle();

}  // namespace Corona::Html
