#include "python/engine_scripts.h"

#include <plugin_runtime.h>
#include <script_services.h>
#include <stdexcept>
#include <string_view>
#include <python/python_runtime_coordinator.h>

#include <nanobind/nanobind.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/vector.h>

#include <cstdint>
#include <string>
#include <vector>

namespace nb = nanobind;

namespace {

template<class Table>
const Table* service(const char* name) {
    namespace Plugin = Corona::Script::Python::Plugin;
    const auto* host = Plugin::host_api();
    if (!host || host->header.size < offsetof(plugin_host_api, plugin_version) || !host->get_service)
        return nullptr;
    return static_cast<const Table*>(host->get_service(Plugin::plugin_token(), name, 1, sizeof(Table)));
}

const corona_script_command* script_command() {
    const auto* command = service<corona_script_command>(CORONA_SCRIPT_COMMAND_SERVICE);
    if (!command || !command->provider || std::string_view(command->provider) != "python") return nullptr;
    return command;
}

struct InputSnapshot {
    std::string kind;
    std::string code;
    std::string key;
    std::uint32_t scancode_id = 0;
    std::string scancode, text;
    std::string modifiers, source;
    std::uint64_t timestamp_ns{};
    std::uint32_t window_id{}, device_id{}, modifier_mask{}, clicks{};
    bool repeat{};
    double scale_x{}, scale_y{}, viewport_x{}, viewport_y{}, viewport_width{}, viewport_height{};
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
    if (event->source) item.source = event->source;
    item.timestamp_ns = event->timestamp_ns;
    item.window_id = event->window_id;
    item.device_id = event->device_id;
    item.modifier_mask = event->modifier_mask;
    item.repeat = event->repeat;
    item.clicks = event->clicks;
    item.scale_x = event->scale_x;
    item.scale_y = event->scale_y;
    item.viewport_x = event->viewport_x;
    item.viewport_y = event->viewport_y;
    item.viewport_width = event->viewport_width;
    item.viewport_height = event->viewport_height;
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
/// the embedded Python scripts call: engine logging, the runtime diagnostic phase, and the input
/// queue it drains once per frame.
void BindHostSupport(nanobind::module_& m) {
    m.def("publish_ui_rpc_endpoint", [](const std::string& address) {
        const auto* rpc = service<corona_ui_rpc_api>(CORONA_UI_RPC_SERVICE);
        if (!rpc) return;  // Standalone embedding without a presentation host.
        if (!rpc->publish || rpc->publish(address.c_str()) != ABI_OK)
            throw std::runtime_error("Failed to publish UI RPC endpoint");
    });
    m.def("script_command", []() -> nb::object {
        const auto* command = script_command();
        if (!command) return nb::none();
        return nb::make_tuple(command->file ? command->file : "",
                              command->expression ? command->expression : "");
    });
    m.def("script_succeeded", [] {
        if (const auto* command = script_command(); command && command->succeeded)
            command->succeeded(command->user);
    });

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
    m.def("input_stats", [] {
        const auto* host = Corona::Script::Python::Plugin::host_api();
        void* token = Corona::Script::Python::Plugin::plugin_token();
        input_queue_stats stats{};
        if (host && token && host->get_input_stats) host->get_input_stats(token, &stats);
        nb::dict result;
        result["capacity"] = stats.capacity;
        result["queue_size"] = stats.queue_size;
        result["queue_peak"] = stats.queue_peak;
        result["events_received"] = stats.events_received;
        result["events_processed"] = stats.events_processed;
        result["events_merged"] = stats.events_merged;
        result["events_dropped"] = stats.events_dropped;
        result["overflow_resets"] = stats.overflow_resets;
        result["latency_ms"] = stats.latency_ms;
        return result;
    });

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
            item["timestamp_ns"] = event.timestamp_ns;
            item["window_id"] = event.window_id;
            item["device_id"] = event.device_id;
            item["modifier_mask"] = event.modifier_mask;
            item["repeat"] = event.repeat;
            item["clicks"] = event.clicks;
            item["scale_x"] = event.scale_x;
            item["scale_y"] = event.scale_y;
            item["viewport_x"] = event.viewport_x;
            item["viewport_y"] = event.viewport_y;
            item["viewport_width"] = event.viewport_width;
            item["viewport_height"] = event.viewport_height;
            item["source"] = event.source;
            events.append(item);
        }
        return events;
    }, "Drain the game input events collected since the last frame");

    m.def("input_mouse", [](bool relative, bool visible, bool confined, const std::string& cursor,
                             nb::bytes rgba, unsigned width, unsigned height, unsigned hot_x, unsigned hot_y) {
        const auto* host = Corona::Script::Python::Plugin::host_api();
        void* token = Corona::Script::Python::Plugin::plugin_token();
        if (!host || !token || !host->set_game_mouse) return;
        if (width > 256 || height > 256 || rgba.size() != width * height * 4 ||
            (rgba.size() && (hot_x >= width || hot_y >= height)))
            throw nb::value_error("Invalid RGBA cursor dimensions or hotspot");
        game_mouse_settings settings{relative, visible, confined, cursor.c_str(),
            rgba.size() ? reinterpret_cast<const unsigned char*>(rgba.c_str()) : nullptr,
            width, height, hot_x, hot_y};
        host->set_game_mouse(token, &settings);
    });
    m.def("input_warp", [](double x, double y) {
        const auto* host = Corona::Script::Python::Plugin::host_api();
        void* token = Corona::Script::Python::Plugin::plugin_token();
        if (host && token && host->warp_game_mouse) host->warp_game_mouse(token, x, y);
    });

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
