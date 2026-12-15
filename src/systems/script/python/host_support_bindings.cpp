#include <horizon/core/logging.h>
#include <systems/common/editor_signal.h>
#include "systems/script/python/engine_scripts.h"
#include <systems/script/python/python_runtime_coordinator.h>
#include <systems/script/script_input.h>
#include <nanobind/nanobind.h>
#include <nanobind/stl/optional.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/tuple.h>
#include <nanobind/stl/vector.h>

#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace nb = nanobind;

namespace EngineScripts {

/// The entries the embedded Python host needs from the running engine.
///
/// These are not the editor transport (`BindCef` owns the service dispatcher and the project
/// session) and not a script API - the object model that used to be exported under
/// `CoronaEngine.script` was deleted with the script runtime it served. They are what
/// `embedded_python` itself calls: engine logging, the runtime diagnostic phase, and the input
/// queue it drains once per frame. Their payloads are top-level names too - a type lives with
/// the function that hands it out - which is why `InputEvent` sits here.
void BindHostSupport(nanobind::module_& m) {
    // Write Python diagnostics to the engine logger.
    m.def("send_log", [](const std::string& level, const std::string& message) {
              const auto is_optional_tool_config_error = [&message]() {
                  return message.find("Failed to load tools from") != std::string::npos &&
                         (message.find("api_key") != std::string::npos ||
                          message.find("base_url") != std::string::npos ||
                          message.find("placeholder") != std::string::npos ||
                          message.find("not configured") != std::string::npos ||
                          message.find("missing") != std::string::npos);
              };
              if (level == "TRACE") {
                  PY_LOG_TRACE("{}", message.c_str());
              } else if (level == "DEBUG") {
                  PY_LOG_DEBUG("{}", message.c_str());
              } else if (level == "INFO") {
                  PY_LOG_INFO("{}", message.c_str());
              } else if (level == "WARNING") {
                  PY_LOG_WARNING("{}", message.c_str());
              } else if (level == "ERROR") {
                  if (is_optional_tool_config_error()) {
                      PY_LOG_WARNING("{}", message.c_str());
                  } else {
                      PY_LOG_ERROR("{}", message.c_str());
                  }
              } else if (level == "CRITICAL") {
                  PY_LOG_CRITICAL("{}", message.c_str());
              } else {
                  PY_LOG_INFO("{}", message.c_str());  // Default to INFO
              } }, nb::arg("level"), nb::arg("message"), "Send a log message to the engine logger with specified level");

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

    // The editor mailbox. The loop drains one signal per iteration and settles it; both ends
    // stay name-free, because `embedded_python/signals.py` decides what a name means.
    m.def("signal_take", []() -> std::optional<std::tuple<std::uint64_t, std::string, std::string>> {
        auto request = Corona::Editor::SignalMailbox::instance().take();
        if (!request) {
            return std::nullopt;
        }
        return std::make_tuple(request->id, request->name, request->payload);
    }, "The next editor signal as (id, name, payload), or None");

    m.def("signal_settle", [](std::uint64_t id, bool ok, const std::string& json) {
        Corona::Editor::SignalMailbox::instance().settle(id, ok, json);
    }, nb::arg("id"), nb::arg("ok"), nb::arg("json"),
       "Settle one editor signal so the page can collect its result");

    // Game input. In gameplay mode the UI frame queues SDL key/mouse events here and the Web
    // page receives none; in UI mode the page owns input and this stays empty.
    m.def("input_take", [] {
        nb::list events;
        for (const auto& event : Corona::Systems::UI::drain_input_events()) {
            nb::dict item;
            item["kind"] = event.kind;
            item["code"] = event.code;
            item["key"] = event.key;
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

    m.def("input_mode", [](int mode) {
        Corona::Systems::UI::set_game_input_mode(mode);
    }, nb::arg("mode"), "0 = gameplay, 1 = ui, 2 = editor Play (game and Web both receive input)");
}

}  // namespace EngineScripts
