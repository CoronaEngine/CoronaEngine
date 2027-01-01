#include <host/plugin_host/plugin_host.h>
#include <horizon/core/logging.h>
#include <services/host_services/input_queue.h>
#include <services/reflection/reflection.h>

#include <nlohmann/json.hpp>
#include <stdexcept>
#include <utility>

namespace Corona::Host {
namespace {

using Reflection::Data;

Data take_input() {
    auto events = Data::array();
    for (const auto& e : drain_input_events()) {
        Data item = {
            {"kind", e.kind}, {"code", e.code}, {"key", e.key}, {"modifiers", e.modifiers},
            {"event", e.event}, {"button", e.button}, {"x", e.x}, {"y", e.y},
            {"dx", e.dx}, {"dy", e.dy}, {"timestamp_ns", e.timestamp_ns},
            {"window_id", e.window_id}, {"device_id", e.device_id}, {"modifier_mask", e.modifier_mask},
            {"repeat", e.repeat}, {"clicks", e.clicks}, {"scale_x", e.scale_x}, {"scale_y", e.scale_y},
            {"viewport_x", e.viewport_x}, {"viewport_y", e.viewport_y},
            {"viewport_width", e.viewport_width}, {"viewport_height", e.viewport_height}, {"source", e.source}};
        if (e.scancode_id) {
            item["scancode"] = e.scancode;
            item["scancode_id"] = e.scancode_id;
        }
        if (e.kind == "text") item["text"] = e.text;
        events.push_back(std::move(item));
    }
    return events;
}

Data queue_stats() {
    const auto s = input_stats();
    return {{"capacity", s.capacity}, {"queue_size", s.queue_size}, {"queue_peak", s.queue_peak},
            {"events_received", s.events_received}, {"events_processed", s.events_processed},
            {"events_merged", s.events_merged}, {"events_dropped", s.events_dropped},
            {"overflow_resets", s.overflow_resets}, {"latency_ms", s.latency_ms}};
}

void mouse_mode(bool relative, bool visible, bool confined, const std::string& cursor,
                const std::string& rgba, unsigned width, unsigned height, unsigned hot_x, unsigned hot_y) {
    if (width > 256 || height > 256 || rgba.size() != width * height * 4 ||
        (!rgba.empty() && (hot_x >= width || hot_y >= height)))
        throw std::invalid_argument("Invalid RGBA cursor dimensions or hotspot");
    GameMouse mouse;
    mouse.relative = relative;
    mouse.visible = visible;
    mouse.confined = confined;
    mouse.cursor = cursor;
    if (!rgba.empty()) {
        mouse.width = width;
        mouse.height = height;
        mouse.hot_x = hot_x;
        mouse.hot_y = hot_y;
        mouse.rgba.assign(rgba.begin(), rgba.end());
    }
    set_game_mouse(std::move(mouse));
}

void write_log(const std::string& level, const std::string& message) {
    if (level == "TRACE") { CFW_LOG_TRACE("[Script] {}", message); }
    else if (level == "DEBUG") { CFW_LOG_DEBUG("[Script] {}", message); }
    else if (level == "WARNING") { CFW_LOG_WARNING("[Script] {}", message); }
    else if (level == "ERROR") { CFW_LOG_ERROR("[Script] {}", message); }
    else if (level == "CRITICAL") { CFW_LOG_CRITICAL("[Script] {}", message); }
    else { CFW_LOG_INFO("[Script] {}", message); }
}

Reflection::RegistrationResult register_script_api() {
    Reflection::Registration batch{Reflection::Access::Api};
    // The input queue has one consumer. Inspection, blueprint discovery and
    // MCP must never accidentally drain it or change the window input mode.
    auto declare = [&](const char* name, auto function) -> Reflection::Registration& {
        return batch.function(name, function).meta("editor", false).meta("blueprint", false).meta("mcp", false);
    };
    declare("input.take", &take_input).meta("legacy_alias", "input_take");
    declare("input.stats", &queue_stats).meta("legacy_alias", "input_stats");
    declare("input.set_mode", &set_game_input_mode).param("mode").meta("legacy_alias", "input_mode");
    declare("input.set_text_enabled", &set_game_text_input).param("enabled").meta("legacy_alias", "input_text");
    declare("input.warp", &warp_game_mouse).param("x").param("y").meta("legacy_alias", "input_warp");
    declare("input.set_mouse_mode", &mouse_mode)
        .param("relative", false).param("visible", true).param("confined", false)
        .param("cursor", "default").param("rgba", "").param("width", 0u).param("height", 0u)
        .param("hot_x", 0u).param("hot_y", 0u)
        .meta("bytes_parameter", "rgba").meta("legacy_alias", "input_mouse");
    declare("log.write", &write_log).param("level").param("message").meta("legacy_alias", "send_log");
    declare("log.trace", +[](const std::string& msg) { write_log("TRACE", msg); }).param("message");
    declare("log.debug", +[](const std::string& msg) { write_log("DEBUG", msg); }).param("message");
    declare("log.info", +[](const std::string& msg) { write_log("INFO", msg); }).param("message");
    declare("log.warning", +[](const std::string& msg) { write_log("WARNING", msg); }).param("message");
    declare("log.error", +[](const std::string& msg) { write_log("ERROR", msg); }).param("message");
    declare("log.critical", +[](const std::string& msg) { write_log("CRITICAL", msg); }).param("message");
    return Reflection::runtime_registry().commit(std::move(batch));
}

}  // namespace

bool install_script_api(std::string* error) {
    static auto registration = register_script_api();
    if (!registration.ok() && error) *error = registration.error();
    return registration.ok();
}

}  // namespace Corona::Host
