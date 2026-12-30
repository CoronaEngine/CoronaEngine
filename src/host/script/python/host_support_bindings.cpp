#include "host/script/python/engine_scripts.h"

#include <host/script/plugin_runtime.h>
#include <host/script/python/python_runtime_coordinator.h>

#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <cstdint>
#include <string>
#include <vector>

namespace nb = nanobind;

namespace {

struct InputSnapshot {
    std::string kind;
    std::string code;
    std::string key;
    std::uint32_t scancode_id = 0;
    std::string scancode, text;
    std::string modifiers;
    std::string event;
    std::string button;
    double x = 0;
    double y = 0;
    double dx = 0;
    double dy = 0;
};

extern "C" void ABI_CALL collect_input(void* user, const input_event* event) {
    if (user == nullptr || event == nullptr) {
        return;
    }
    auto& events = *static_cast<std::vector<InputSnapshot>*>(user);
    InputSnapshot item;
    item.kind = event->kind == nullptr ? "" : event->kind;
    item.code = event->code == nullptr ? "" : event->code;
    item.key = event->key == nullptr ? "" : event->key;
    item.scancode_id = event->scancode_id;
    if (event->scancode) item.scancode = event->scancode;
    if (event->text) item.text = event->text;
    item.modifiers = event->modifiers == nullptr ? "" : event->modifiers;
    item.event = event->event == nullptr ? "" : event->event;
    item.button = event->button == nullptr ? "" : event->button;
    item.x = event->x;
    item.y = event->y;
    item.dx = event->dx;
    item.dy = event->dy;
    events.push_back(std::move(item));
}

std::uint32_t log_level(const std::string& level) {
    if (level == "TRACE") return LOG_LEVEL_TRACE;
    if (level == "DEBUG") return LOG_LEVEL_DEBUG;
    if (level == "WARNING") return LOG_LEVEL_WARNING;
    if (level == "ERROR") return LOG_LEVEL_ERROR;
    if (level == "CRITICAL") return LOG_LEVEL_CRITICAL;
    return LOG_LEVEL_INFO;
}

}  // namespace

namespace EngineScripts {

/// The entries the embedded Python host needs from the running engine.
///
/// These are not the editor transport (`BindCef` owns the service dispatcher and the project
/// session) and not a script API - the object model that used to be exported under
/// `CoronaEngine.script` was deleted with the script runtime it served. They are what
/// `embedded_python` itself calls: engine logging, the runtime diagnostic phase, and the input
/// queue it drains once per frame.
void BindHostSupport(nanobind::module_& m) {
    m.def("send_log", [](const std::string& level, const std::string& message) {
              const auto is_optional_tool_config_error = [&message]() {
                  return message.find("Failed to load tools from") != std::string::npos &&
                         (message.find("api_key") != std::string::npos ||
                          message.find("base_url") != std::string::npos ||
                          message.find("placeholder") != std::string::npos ||
                          message.find("not configured") != std::string::npos ||
                          message.find("missing") != std::string::npos);
              };
              auto mapped = log_level(level);
              if (mapped == LOG_LEVEL_ERROR && is_optional_tool_config_error()) {
                  mapped = LOG_LEVEL_WARNING;
              }
              Corona::Script::Python::Plugin::log(mapped, message);
          },
          nb::arg("level"), nb::arg("message"),
          "Send a log message to the engine logger with specified level");

    m.def("python_runtime_phase", [](const std::string& phase) {
        if (auto* coordinator = Corona::Script::Python::active_python_runtime_coordinator()) {
            coordinator->set_execution_phase(phase);
        }
    }, nb::arg("phase"), "Update the native Python runtime diagnostic phase");

    // The host loop asks this once per iteration; with no coordinator installed there is no
    // loop to stop, so it reports "keep going".
    m.def("should_stop", [] {
        const auto* coordinator = Corona::Script::Python::active_python_runtime_coordinator();
        return coordinator && coordinator->stop_requested();
    }, "True once the host has asked the runtime to stop");

    // Game input. In gameplay mode the UI frame queues SDL key/mouse events here and the Web
    // page receives none; in UI mode the page owns input and this stays empty.
    m.def("input_take", [] {
        nb::list events;
        const auto* host = Corona::Script::Python::Plugin::host_api();
        void* token = Corona::Script::Python::Plugin::plugin_token();
        if (host == nullptr || token == nullptr || host->input_drain == nullptr) {
            return events;
        }
        std::vector<InputSnapshot> drained;
        host->input_drain(token, &collect_input, &drained);
        for (const auto& event : drained) {
            nb::dict item;
            item["kind"] = event.kind;
            item["code"] = event.code;
            item["key"] = event.key;
            if (event.scancode_id) {
                item["scancode"] = event.scancode;
                item["scancode_id"] = event.scancode_id;
            }
            if (event.kind == "text") item["text"] = event.text;
            item["modifiers"] = event.modifiers;
            item["event"] = event.event;
            item["button"] = event.button;
            item["x"] = event.x;
            item["y"] = event.y;
            item["dx"] = event.dx;
            item["dy"] = event.dy;
            events.append(item);
        }
        return events;
    }, "Drain the game input events collected since the last frame");

    m.def("input_text", [](bool enabled) {
        const auto* host = Corona::Script::Python::Plugin::host_api();
        void* token = Corona::Script::Python::Plugin::plugin_token();
        if (host && token && host->set_game_text_input) host->set_game_text_input(token, enabled);
    }, nb::arg("enabled"), "Request committed text from the primary game window");

    m.def("input_mode", [](int mode) {
        const auto* host = Corona::Script::Python::Plugin::host_api();
        void* token = Corona::Script::Python::Plugin::plugin_token();
        if (host != nullptr && token != nullptr && host->set_game_input_mode != nullptr) {
            host->set_game_input_mode(token, mode);
        }
    }, nb::arg("mode"), "0 = gameplay, 1 = ui, 2 = editor Play (game and Web both receive input)");
}

}  // namespace EngineScripts
