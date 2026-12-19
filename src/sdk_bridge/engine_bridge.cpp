#include "engine_bridge.h"

#include <CoronaEngineC.h>

#include <dynamic_binding/dynamic_binding.h>
#include <horizon/core/logging.h>
#include <systems/ui/cef/dynamic_bridge.h>

#include "ce_bridge_json.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Corona::Host::EngineBridge {
namespace {

using namespace Corona::DynamicBinding;

struct ActorEventState {
    bool asset_ready{false};
    bool animation_finished{false};
};

std::unordered_map<std::uint32_t, ActorEventState> actor_event_states;

struct ActorEntry {
    std::uint32_t scene = 0;
    ce_actor actor{};
};

struct CameraEntry {
    std::uint32_t scene = 0;
    ce_camera camera{};
};

struct ModelEntry {
    std::uint32_t scene = 0;
    ce_model model{};
    std::string last_state;
};

struct Tables {
    std::mutex mutex;
    std::uint32_t next_id = 1;
    std::unordered_map<std::uint32_t, ce_scene> scenes;
    std::unordered_map<std::uint32_t, ActorEntry> actors;
    std::unordered_map<std::uint32_t, CameraEntry> cameras;
    std::unordered_map<std::uint32_t, ModelEntry> models;

    std::uint32_t allocate() { return next_id++; }
};

Tables& tables() {
    static Tables instance;
    return instance;
}

std::vector<std::string> g_registered;

DynamicValue json_result(const Json& value) { return DynamicValue{JsonText{value.dump()}}; }

void emit_scene_changed(std::uint32_t scene_id) {
#if CORONA_ENABLE_CEF
    Corona::Systems::UI::publish_dynamic_event("scene.changed", Json{{"scene", scene_id}}.dump());
#else
    (void)scene_id;
#endif
}

[[noreturn]] void fail(const std::string& message) { throw std::runtime_error(message); }

void check(ce_status status, const char* what) {
    if (status != CE_OK) {
        fail(std::string(what) + ": " + ce_status_string(status));
    }
}

std::int64_t as_int(const DynamicValue& value) {
    if (const auto* integer = std::get_if<std::int64_t>(&value)) {
        return *integer;
    }
    if (const auto* number = std::get_if<double>(&value)) {
        if (!std::isfinite(*number) || std::trunc(*number) != *number) {
            throw std::runtime_error("expected an integer argument");
        }
        if (*number < static_cast<double>(std::numeric_limits<std::int64_t>::min()) ||
            *number > static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
            throw std::runtime_error("integer is out of range");
        }
        return static_cast<std::int64_t>(*number);
    }
    throw std::runtime_error("expected an integer argument");
}

std::uint32_t as_id(const DynamicValue& value) {
    const std::int64_t number = as_int(value);
    if (number < 0 || static_cast<std::uint64_t>(number) > 0xFFFFFFFFull) {
        throw std::runtime_error("id is out of range");
    }
    return static_cast<std::uint32_t>(number);
}

double as_double(const DynamicValue& value) {
    if (const auto* number = std::get_if<double>(&value)) return *number;
    if (const auto* integer = std::get_if<std::int64_t>(&value)) {
        return static_cast<double>(*integer);
    }
    throw std::runtime_error("expected a numeric argument");
}

std::string as_string(const DynamicValue& value) {
    if (const auto* text = std::get_if<std::string>(&value)) return *text;
    throw std::runtime_error("unexpected argument type");
}

Json as_json(const DynamicValue& value) {
    if (const auto* text = std::get_if<JsonText>(&value)) return Json::parse(text->text);
    throw std::runtime_error("expected an object argument");
}

template <class Fn>
std::string read_text(Fn&& query, const char* what) {
    std::size_t size = 0;
    ce_status status = query(nullptr, &size);
    if (status != CE_OK && status != CE_BUFFER_TOO_SMALL) {
        fail(std::string(what) + ": " + ce_status_string(status));
    }
    if (size == 0) return {};
    std::vector<char> buffer(size);
    std::size_t actual = size;
    status = query(buffer.data(), &actual);
    if (status != CE_OK) {
        fail(std::string(what) + ": " + ce_status_string(status));
    }
    return std::string(buffer.data(), actual > 0 ? actual - 1 : 0);
}

ce_scene scene_handle_or_throw(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.scenes.find(id);
    if (found == state.scenes.end() || found->second.bits == 0) {
        fail("unknown scene " + std::to_string(id));
    }
    return found->second;
}

ce_actor actor_handle_or_throw(std::uint32_t id,
                               std::optional<std::uint32_t> scene = std::nullopt) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.actors.find(id);
    if (found == state.actors.end() || found->second.actor.bits == 0 ||
        (scene && found->second.scene != *scene)) {
        fail("unknown actor " + std::to_string(id));
    }
    return found->second.actor;
}

ce_camera camera_handle_or_throw(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.cameras.find(id);
    if (found == state.cameras.end() || found->second.camera.bits == 0) {
        fail("unknown camera " + std::to_string(id));
    }
    return found->second.camera;
}

ce_model model_handle_or_throw(std::uint32_t scene, std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.models.find(id);
    if (found == state.models.end() || found->second.model.bits == 0 ||
        found->second.scene != scene) {
        fail("unknown model " + std::to_string(id) + " in scene " + std::to_string(scene));
    }
    return found->second.model;
}

std::uint32_t actor_id_for(std::uint32_t scene_id, ce_actor actor) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, entry] : state.actors) {
        if (entry.scene == scene_id && entry.actor.bits != 0 && actor.bits != 0 &&
            entry.actor.bits == actor.bits) {
            return id;
        }
    }
    const std::uint32_t id = state.allocate();
    state.actors.emplace(id, ActorEntry{scene_id, actor});
    return id;
}

std::uint32_t camera_id_for(std::uint32_t scene_id, ce_camera camera) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, entry] : state.cameras) {
        if (entry.scene == scene_id && entry.camera.bits != 0 && camera.bits != 0 &&
            entry.camera.bits == camera.bits) {
            return id;
        }
    }
    const std::uint32_t id = state.allocate();
    state.cameras.emplace(id, CameraEntry{scene_id, camera});
    return id;
}

std::string actor_guid(ce_scene scene, ce_actor actor) {
    return read_text([&](char* buffer, std::size_t* size) {
        return ce_actor_guid(scene, actor, buffer, size);
    }, "actor guid");
}

std::string actor_name(ce_scene scene, ce_actor actor) {
    return read_text([&](char* buffer, std::size_t* size) {
        return ce_actor_name(scene, actor, buffer, size);
    }, "actor name");
}

std::string actor_model_path(ce_scene scene, ce_actor actor) {
    return read_text([&](char* buffer, std::size_t* size) {
        return ce_actor_model_path(scene, actor, buffer, size);
    }, "actor model_path");
}

std::string actor_animation_current_clip(ce_scene scene, ce_actor actor) {
    return read_text([&](char* buffer, std::size_t* size) {
        return ce_actor_animation_current_clip(scene, actor, buffer, size);
    }, "actor current clip");
}

std::string actor_animation_target_clip(ce_scene scene, ce_actor actor) {
    return read_text([&](char* buffer, std::size_t* size) {
        return ce_actor_animation_target_clip(scene, actor, buffer, size);
    }, "actor target clip");
}

std::string actor_animation_load_status(ce_scene scene, ce_actor actor) {
    return read_text([&](char* buffer, std::size_t* size) {
        return ce_actor_animation_load_status(scene, actor, buffer, size);
    }, "actor animation load_status");
}

std::string actor_animation_load_error(ce_scene scene, ce_actor actor) {
    return read_text([&](char* buffer, std::size_t* size) {
        return ce_actor_animation_load_error(scene, actor, buffer, size);
    }, "actor animation load_error");
}

std::string scene_name(ce_scene scene) {
    return read_text([&](char* buffer, std::size_t* size) {
        return ce_scene_name(scene, buffer, size);
    }, "scene name");
}

Json actor_animation_json(ce_scene scene, ce_actor actor) {
    ce_animation_state state{};
    check(ce_actor_animation_state(scene, actor, &state), "actor animation_state");
    Json clips = Json::array();
    std::uint32_t clip_count = 0;
    check(ce_actor_animation_clip_count(scene, actor, &clip_count), "actor animation clip_count");
    for (std::uint32_t index = 0; index < clip_count; ++index) {
        ce_animation_clip_info info{};
        check(ce_actor_animation_clip_info(scene, actor, index, &info),
              "actor animation clip_info");
        clips.push_back(Json{
            {"id", read_text([&](char* buffer, std::size_t* size) {
                 return ce_actor_animation_clip_id(scene, actor, index, buffer, size);
             }, "actor clip id")},
            {"name", read_text([&](char* buffer, std::size_t* size) {
                 return ce_actor_animation_clip_name(scene, actor, index, buffer, size);
             }, "actor clip name")},
            {"duration_seconds", info.duration_seconds},
        });
    }
    return Json{{"clips", std::move(clips)},
                {"current_clip", actor_animation_current_clip(scene, actor)},
                {"target_clip", actor_animation_target_clip(scene, actor)},
                {"time_seconds", state.time_seconds},
                {"transition_weight", state.transition_weight},
                {"speed_scale", state.speed_scale},
                {"paused", state.paused != 0},
                {"loop", state.loop != 0},
                {"finished", state.finished != 0},
                {"load_status", actor_animation_load_status(scene, actor)},
                {"load_error", actor_animation_load_error(scene, actor)}};
}

std::string asset_state(ce_scene scene, ce_actor actor) {
    ce_asset_state state = CE_ASSET_QUEUED;
    check(ce_actor_asset_state(scene, actor, &state), "actor asset_state");
    return asset_state_string(state);
}

Json actor_json(std::uint32_t scene_id, std::uint32_t actor_id, ce_scene scene, ce_actor actor) {
    ce_transform transform{};
    check(ce_actor_get_transform(scene, actor, &transform), "actor transform");
    std::uint8_t visible = 0;
    check(ce_actor_visible(scene, actor, &visible), "actor visible");
    std::uint8_t has_body = 0;
    check(ce_actor_has_body(scene, actor, &has_body), "actor has_body");
    ce_asset_state asset = CE_ASSET_QUEUED;
    check(ce_actor_asset_state(scene, actor, &asset), "actor asset_state");
    return Json{{"id", actor_id},
                {"guid", actor_guid(scene, actor)},
                {"route", actor_model_path(scene, actor)},
                {"name", actor_name(scene, actor)},
                {"visible", visible != 0},
                {"has_body", has_body != 0},
                {"asset", asset_state_string(asset)},
                {"transform", to_json(transform)}};
}

void add(std::string name, std::vector<ParamSpec> params, DynamicCallback callback) {
    const std::string registered_name = name;
    DynamicFuncDesc desc;
    desc.name = std::move(name);
    desc.params = std::move(params);
    desc.callback = std::move(callback);
    if (register_dynamic_function(std::move(desc))) {
        g_registered.push_back(registered_name);
    }
}

template <class T>
struct arg_decoder {
    static T get(const DynamicArgs& args, std::size_t index) {
        return decode_json<T>(as_json(args[index]));
    }
};

template <>
struct arg_decoder<std::uint32_t> {
    static std::uint32_t get(const DynamicArgs& args, std::size_t index) {
        return as_id(args[index]);
    }
};

template <>
struct arg_decoder<std::string> {
    static std::string get(const DynamicArgs& args, std::size_t index) {
        return as_string(args[index]);
    }
};

template <>
struct arg_decoder<bool> {
    static bool get(const DynamicArgs& args, std::size_t index) {
        return std::get<bool>(args[index]);
    }
};

template <>
struct arg_decoder<double> {
    static double get(const DynamicArgs& args, std::size_t index) {
        return as_double(args[index]);
    }
};

template <>
struct arg_decoder<std::int64_t> {
    static std::int64_t get(const DynamicArgs& args, std::size_t index) {
        return as_int(args[index]);
    }
};

template <>
struct arg_decoder<Json> {
    static Json get(const DynamicArgs& args, std::size_t index) { return as_json(args[index]); }
};

template <class... Args, std::size_t... Index>
DynamicValue invoke_typed(DynamicValue (*handler)(Args...), const DynamicArgs& args,
                          std::index_sequence<Index...>) {
    return handler(arg_decoder<std::remove_cvref_t<Args>>::get(args, Index)...);
}

template <class... Args>
void add_typed(std::string name, std::vector<ParamSpec> params,
               DynamicValue (*handler)(Args...)) {
    add(std::move(name), std::move(params), [handler](const DynamicArgs& args) {
        return invoke_typed(handler, args, std::index_sequence_for<Args...>{});
    });
}

DynamicValue do_engine_info() {
    return json_result(Json{{"version", "0.5.0"},
                            {"initialized", ce_initialized() != 0},
                            {"should_exit", ce_should_exit() != 0}});
}

DynamicValue do_engine_exit() {
    ce_request_exit();
    return DynamicValue{};
}

DynamicValue do_engine_flush() {
    check(ce_flush(), "flush");
    return DynamicValue{};
}

DynamicValue do_texture_import(const std::string& path) {
    std::uint64_t id = 0;
    check(ce_texture_import(path.c_str(), &id), "texture.import");
    return DynamicValue{static_cast<std::int64_t>(id)};
}

DynamicValue do_scene_list() {
    Json list = Json::array();
    auto& state = tables();
    std::vector<std::pair<std::uint32_t, ce_scene>> scenes;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        scenes.reserve(state.scenes.size());
        for (const auto& [id, scene] : state.scenes) {
            if (scene.bits != 0) scenes.emplace_back(id, scene);
        }
    }
    for (const auto& [id, scene] : scenes) {
        std::uint8_t enabled = 0;
        std::uint8_t simulation = 0;
        check(ce_scene_enabled(scene, &enabled), "scene enabled");
        check(ce_scene_simulation_enabled(scene, &simulation), "scene simulation");
        list.push_back(Json{{"id", id},
                            {"name", scene_name(scene)},
                            {"enabled", enabled != 0},
                            {"simulation", simulation != 0}});
    }
    return json_result(list);
}

DynamicValue do_scene_create(const std::string& name) {
    ce_scene_desc desc{};
    ce_scene_desc_default(&desc, sizeof desc);
    desc.name = name.c_str();
    ce_scene scene{};
    check(ce_scene_create(&desc, &scene), "create_scene");
    auto& state = tables();
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        const std::uint32_t id = state.allocate();
        state.scenes.emplace(id, scene);
        emit_scene_changed(id);
        return DynamicValue{static_cast<std::int64_t>(id)};
    }
}

DynamicValue do_scene_destroy(std::uint32_t id) {
    ce_scene scene = scene_handle_or_throw(id);
    check(ce_scene_destroy(scene), "destroy_scene");
    auto& state = tables();
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        for (auto it = state.actors.begin(); it != state.actors.end();) {
            it = it->second.scene == id ? state.actors.erase(it) : std::next(it);
        }
        for (auto it = state.cameras.begin(); it != state.cameras.end();) {
            it = it->second.scene == id ? state.cameras.erase(it) : std::next(it);
        }
        for (auto it = state.models.begin(); it != state.models.end();) {
            it = it->second.scene == id ? state.models.erase(it) : std::next(it);
        }
        state.scenes.erase(id);
    }
    emit_scene_changed(id);
    return DynamicValue{};
}

DynamicValue do_scene_create_trigger(std::uint32_t scene_id, std::uint32_t actor, double radius,
                                     const std::string& name) {
    ce_scene scene = scene_handle_or_throw(scene_id);
    ce_trigger trigger{};
    check(ce_scene_create_trigger(scene, actor_handle_or_throw(actor), static_cast<float>(radius),
                                  name.c_str(), &trigger),
          "create_trigger");
    return DynamicValue{static_cast<std::int64_t>(trigger.bits)};
}

DynamicValue do_scene_destroy_trigger(std::uint32_t scene_id, std::int64_t id) {
    check(ce_scene_destroy_trigger(scene_handle_or_throw(scene_id), ce_trigger{static_cast<std::uint64_t>(id)}),
          "destroy_trigger");
    return DynamicValue{};
}

DynamicValue do_scene_poll_triggers(std::uint32_t scene_id, std::uint32_t observer) {
    ce_scene scene = scene_handle_or_throw(scene_id);
    ce_trigger_events events{};
    check(ce_scene_poll_triggers(scene, actor_handle_or_throw(observer), &events),
          "poll_triggers");
    struct EventsGuard {
        ce_trigger_events events;
        ~EventsGuard() {
            if (events.bits != 0) (void)ce_trigger_events_release(events);
        }
    } guard{events};
    Json list = Json::array();
    std::size_t count = 0;
    check(ce_trigger_events_count(events, &count), "trigger event count");
    for (std::size_t index = 0; index < count; ++index) {
        ce_trigger_event event{};
        check(ce_trigger_events_get(events, index, &event), "trigger event get");
        list.push_back(Json{
            {"id", event.id},
            {"name", read_text([&](char* buffer, std::size_t* size) {
                 return ce_trigger_events_name(events, index, buffer, size);
             }, "trigger event name")},
            {"target", read_text([&](char* buffer, std::size_t* size) {
                 return ce_trigger_events_target(events, index, buffer, size);
             }, "trigger event target")},
            {"entered", event.entered != 0},
        });
    }
    return json_result(list);
}

DynamicValue do_scene_info(std::uint32_t id) {
    ce_scene scene = scene_handle_or_throw(id);
    ce_asset_summary assets{};
    ce_aabb bounds{};
    std::size_t actor_count = 0;
    std::size_t camera_count = 0;
    std::uint8_t enabled = 0;
    std::uint8_t simulation = 0;
    check(ce_scene_assets(scene, &assets), "scene assets");
    check(ce_scene_bounds(scene, &bounds), "scene bounds");
    check(ce_scene_actor_count(scene, &actor_count), "scene actor_count");
    check(ce_scene_camera_count(scene, &camera_count), "scene camera_count");
    check(ce_scene_enabled(scene, &enabled), "scene enabled");
    check(ce_scene_simulation_enabled(scene, &simulation), "scene simulation");
    Json active = nullptr;
    ce_camera camera{};
    const ce_status active_status = ce_scene_active_camera(scene, &camera);
    if (active_status == CE_OK && camera.bits != 0) {
        active = camera_id_for(id, camera);
    } else if (active_status != CE_NOT_FOUND) {
        check(active_status, "scene active_camera");
    }
    return json_result(Json{{"id", id},
                            {"name", scene_name(scene)},
                            {"enabled", enabled != 0},
                            {"simulation", simulation != 0},
                            {"assets", to_json(assets)},
                            {"bounds", to_json(bounds)},
                            {"actors", actor_count},
                            {"cameras", camera_count},
                            {"active_camera", active}});
}

DynamicValue do_scene_set_name(std::uint32_t scene, const std::string& name) {
    check(ce_scene_set_name(scene_handle_or_throw(scene), name.c_str()), "set_name");
    return DynamicValue{};
}

DynamicValue do_scene_set_enabled(std::uint32_t scene, bool enabled) {
    check(ce_scene_set_enabled(scene_handle_or_throw(scene), enabled ? 1 : 0), "set_enabled");
    return DynamicValue{};
}

DynamicValue do_scene_set_simulation_enabled(std::uint32_t scene, bool enabled) {
    check(ce_scene_set_simulation_enabled(scene_handle_or_throw(scene), enabled ? 1 : 0),
          "set_simulation_enabled");
    return DynamicValue{};
}

DynamicValue do_scene_assets(std::uint32_t scene) {
    ce_asset_summary assets{};
    check(ce_scene_assets(scene_handle_or_throw(scene), &assets), "scene assets");
    return json_result(to_json(assets));
}

DynamicValue do_scene_set_environment(std::uint32_t scene, const Json& desc) {
    if (!desc.is_object()) fail("environment must be an object");
    const auto lighting = desc.find("authored_lighting");
    const std::string text = lighting == desc.end() ? std::string{} : lighting->dump();
    const ce_environment_desc environment = environment_from(desc);
    check(ce_scene_set_environment_with_lighting(scene_handle_or_throw(scene), &environment,
                                                 text.c_str()),
          "set_environment");
    return DynamicValue{};
}

DynamicValue do_scene_environment(std::uint32_t scene) {
    ce_environment_desc environment{};
    ce_environment_desc_default(&environment, sizeof environment);
    check(ce_scene_get_environment(scene_handle_or_throw(scene), &environment), "environment");
    return json_result(to_json(environment));
}

DynamicValue do_scene_play_sound(std::uint32_t scene_id, const Json& desc) {
    ce_scene scene = scene_handle_or_throw(scene_id);
    if (!desc.is_object()) fail("sound desc must be an object");
    ce_sound_desc sound{};
    ce_sound_desc_default(&sound, sizeof sound);
    std::string path;
    if (const auto it = desc.find("path"); it != desc.end()) path = it->get<std::string>();
    if (path.empty()) fail("sound.path is required");
    sound.path = path.c_str();
    if (const auto it = desc.find("volume"); it != desc.end()) sound.volume = it->get<float>();
    if (const auto it = desc.find("loop"); it != desc.end()) sound.loop = it->get<bool>() ? 1 : 0;
    if (const auto it = desc.find("source"); it != desc.end() && !it->is_null()) {
        const std::int64_t source = it->get<std::int64_t>();
        if (source < 0 || static_cast<std::uint64_t>(source) > 0xFFFFFFFFull) {
            fail("sound.source is out of range");
        }
        if (source != 0) sound.source = actor_handle_or_throw(static_cast<std::uint32_t>(source));
    }
    ce_sound sound_handle{};
    check(ce_scene_play_sound(scene, &sound, &sound_handle), "play_sound");
    return DynamicValue{static_cast<std::int64_t>(sound_handle.bits)};
}

DynamicValue do_scene_stop_sound(std::uint32_t scene_id, std::int64_t sound_bits) {
    check(ce_scene_stop_sound(scene_handle_or_throw(scene_id),
                              ce_sound{static_cast<std::uint64_t>(sound_bits)}),
          "stop_sound");
    return DynamicValue{};
}

DynamicValue do_scene_sound_count(std::uint32_t scene_id) {
    std::uint32_t count = 0;
    check(ce_scene_sound_count(scene_handle_or_throw(scene_id), &count), "sound_count");
    return DynamicValue{static_cast<std::int64_t>(count)};
}

DynamicValue do_scene_request_screenshot(std::uint32_t scene_id, const Json& desc) {
    ce_scene scene = scene_handle_or_throw(scene_id);
    if (!desc.is_object()) fail("screenshot desc must be an object");
    ce_screenshot_desc shot{};
    ce_screenshot_desc_default(&shot, sizeof shot);
    std::string path;
    std::string timings_path;
    if (const auto it = desc.find("path"); it != desc.end()) path = it->get<std::string>();
    if (const auto it = desc.find("timings_path"); it != desc.end()) {
        timings_path = it->get<std::string>();
    }
    shot.path = path.c_str();
    shot.timings_path = timings_path.c_str();
    if (const auto it = desc.find("camera"); it != desc.end() && !it->is_null()) {
        const std::int64_t camera = it->get<std::int64_t>();
        if (camera < 0 || static_cast<std::uint64_t>(camera) > 0xFFFFFFFFull) {
            fail("screenshot.camera is out of range");
        }
        if (camera != 0) {
            shot.camera = camera_handle_or_throw(static_cast<std::uint32_t>(camera));
        }
    }
    if (const auto it = desc.find("render_frames"); it != desc.end()) {
        shot.render_frames = it->get<unsigned>();
    }
    if (const auto it = desc.find("warmup_frames"); it != desc.end()) {
        shot.warmup_frames = it->get<unsigned>();
    }
    ce_screenshot screenshot{};
    check(ce_scene_request_screenshot(scene, &shot, &screenshot), "request_screenshot");
    return DynamicValue{static_cast<std::int64_t>(screenshot.bits)};
}

DynamicValue do_scene_screenshot_state(std::uint32_t scene_id, std::int64_t screenshot_bits) {
    ce_scene scene = scene_handle_or_throw(scene_id);
    const ce_screenshot screenshot{static_cast<std::uint64_t>(screenshot_bits)};
    ce_screenshot_state state{};
    check(ce_scene_screenshot_state(scene, screenshot, &state), "screenshot_state");
    if (state.status == CE_STALE_HANDLE) fail("screenshot id is stale");
    return json_result(Json{
        {"done", state.done != 0},
        {"ok", state.ok != 0},
        {"status", ce_status_string(state.status)},
        {"path", read_text([&](char* buffer, std::size_t* size) {
             return ce_scene_screenshot_path(scene, screenshot, buffer, size);
         }, "screenshot path")},
    });
}

DynamicValue do_scene_poll_actor_events(std::uint32_t scene_id) {
    Json list = Json::array();
    std::vector<std::pair<std::uint32_t, ce_actor>> actors;
    {
        auto& state = tables();
        std::lock_guard<std::mutex> lock(state.mutex);
        for (const auto& [id, entry] : state.actors) {
            if (entry.scene == scene_id && entry.actor.bits != 0) {
                actors.emplace_back(id, entry.actor);
            }
        }
    }
    const ce_scene scene = scene_handle_or_throw(scene_id);
    for (const auto& [id, actor] : actors) {
        const std::string guid = actor_guid(scene, actor);
        if (guid.empty()) continue;
        ce_asset_state asset = CE_ASSET_QUEUED;
        check(ce_actor_asset_state(scene, actor, &asset), "actor asset_state");
        ce_animation_state animation{};
        check(ce_actor_animation_state(scene, actor, &animation), "actor animation_state");
        const std::string clip = actor_animation_current_clip(scene, actor);
        auto& state = actor_event_states[id];
        const bool asset_ready = asset == CE_ASSET_READY;
        if (asset_ready && !state.asset_ready) {
            list.push_back(Json{{"target", guid}, {"kind", "asset_ready"}});
        }
        state.asset_ready = asset_ready;
        if (!clip.empty() && animation.finished != 0 && !state.animation_finished) {
            list.push_back(Json{{"target", guid}, {"kind", "animation_end"}, {"clip", clip}});
        }
        state.animation_finished = animation.finished != 0;
    }
    return json_result(list);
}

DynamicValue do_actor_list(std::uint32_t scene_id) {
    ce_scene scene = scene_handle_or_throw(scene_id);
    std::size_t count = 0;
    check(ce_scene_actor_count(scene, &count), "actor_count");
    Json list = Json::array();
    for (std::size_t index = 0; index < count; ++index) {
        ce_actor actor{};
        check(ce_scene_actor_at(scene, index, &actor), "actor_at");
        if (actor.bits == 0) continue;
        const std::uint32_t id = actor_id_for(scene_id, actor);
        list.push_back(actor_json(scene_id, id, scene, actor));
    }
    return json_result(list);
}

DynamicValue do_actor_create(std::uint32_t scene_id, const Json& desc) {
    ce_scene scene = scene_handle_or_throw(scene_id);
    const auto resolve_model = [&](std::uint64_t raw) {
        return model_handle_or_throw(scene_id, static_cast<std::uint32_t>(raw));
    };
    const ActorDescJson actor_desc = actor_desc_from(desc, resolve_model);
    ce_actor actor{};
    check(ce_actor_create(scene, &actor_desc.value, &actor), "create_actor");
    const std::uint32_t id = actor_id_for(scene_id, actor);
    emit_scene_changed(scene_id);
    return DynamicValue{static_cast<std::int64_t>(id)};
}

DynamicValue do_actor_destroy(std::uint32_t scene_id, std::uint32_t actor_id) {
    check(ce_actor_destroy(scene_handle_or_throw(scene_id), actor_handle_or_throw(actor_id, scene_id)),
          "destroy_actor");
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.actors.erase(actor_id);
    actor_event_states.erase(actor_id);
    return DynamicValue{};
}

DynamicValue do_actor_info(std::uint32_t scene_id, std::uint32_t actor_id) {
    ce_scene scene = scene_handle_or_throw(scene_id);
    ce_actor actor = actor_handle_or_throw(actor_id, scene_id);
    Json info = actor_json(scene_id, actor_id, scene, actor);
    ce_aabb bounds{};
    check(ce_actor_get_bounds(scene, actor, &bounds), "actor bounds");
    info["bounds"] = to_json(bounds);
    info["materials"] = Json::array();
    std::uint32_t material_count = 0;
    check(ce_actor_material_count(scene, actor, &material_count), "actor material_count");
    for (std::uint32_t index = 0; index < material_count; ++index) {
        ce_material_override material{};
        ce_material_override_default(&material);
        check(ce_actor_material_override_get(scene, actor, index, &material), "material_override_get");
        const std::string name = read_text([&](char* buffer, std::size_t* size) {
            return ce_actor_material_override_name(scene, actor, index, buffer, size);
        }, "material override name");
        info["materials"].push_back(material_override_json(material, name));
    }
    return json_result(info);
}

DynamicValue do_actor_set_transform(std::uint32_t scene, std::uint32_t actor_id, const Json& value) {
    const ce_transform transform = transform_from(value);
    check(ce_actor_set_transform(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene),
                                 &transform),
          "set_transform");
    return DynamicValue{};
}

DynamicValue do_actor_set_matrix(std::uint32_t scene, std::uint32_t actor_id, const Json& values) {
    if (!values.is_array() || values.size() != 16) {
        fail("expected a 16-element column-major matrix");
    }
    ce_mat4 matrix{};
    for (int index = 0; index < 16; ++index) {
        if (!values[index].is_number() || !std::isfinite(values[index].get<float>())) {
            fail("matrix entries must be finite numbers");
        }
        matrix.m[index] = values[index].get<float>();
    }
    if (matrix.m[3] != 0.f || matrix.m[7] != 0.f || matrix.m[11] != 0.f || matrix.m[15] != 1.f) {
        fail("expected an affine matrix");
    }
    check(ce_actor_set_matrix(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene),
                              &matrix),
          "set_matrix");
    return DynamicValue{};
}

DynamicValue do_actor_transform(std::uint32_t scene, std::uint32_t actor_id) {
    ce_transform transform{};
    check(ce_actor_get_transform(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene),
                                 &transform),
          "actor transform");
    return json_result(to_json(transform));
}

DynamicValue do_actor_set_visible(std::uint32_t scene, std::uint32_t actor_id, bool visible) {
    check(ce_actor_set_visible(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene),
                               visible ? 1 : 0),
          "set_visible");
    return DynamicValue{};
}

DynamicValue do_actor_set_name(std::uint32_t scene, std::uint32_t actor_id,
                               const std::string& name) {
    check(ce_actor_set_name(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene),
                            name.c_str()),
          "set_name");
    return DynamicValue{};
}

DynamicValue do_actor_set_materials(std::uint32_t scene, std::uint32_t actor_id,
                                    const Json& materials) {
    if (!materials.is_array()) fail("materials must be an array");
    StringPool strings;
    const auto overrides = materials_from(materials, strings);
    check(ce_actor_set_material_overrides(scene_handle_or_throw(scene),
                                          actor_handle_or_throw(actor_id, scene),
                                          overrides.empty() ? nullptr : overrides.data(),
                                          static_cast<std::uint32_t>(overrides.size())),
          "set_material_overrides");
    return DynamicValue{};
}

DynamicValue do_actor_bounds(std::uint32_t scene, std::uint32_t actor_id) {
    ce_aabb bounds{};
    check(ce_actor_get_bounds(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene),
                              &bounds),
          "actor bounds");
    return json_result(to_json(bounds));
}

DynamicValue do_actor_asset_state(std::uint32_t scene, std::uint32_t actor_id) {
    return json_result(asset_state(scene_handle_or_throw(scene),
                                   actor_handle_or_throw(actor_id, scene)));
}

DynamicValue do_actor_animation_state(std::uint32_t scene, std::uint32_t actor_id) {
    return json_result(actor_animation_json(scene_handle_or_throw(scene),
                                            actor_handle_or_throw(actor_id, scene)));
}

DynamicValue do_actor_mechanics(std::uint32_t scene, std::uint32_t actor_id) {
    ce_mechanics_state state{};
    check(ce_actor_get_mechanics(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene),
                                 &state),
          "actor mechanics");
    return json_result(to_json(state));
}

DynamicValue do_actor_set_mechanics(std::uint32_t scene, std::uint32_t actor_id, const Json& value) {
    const ce_mechanics_state state = mechanics_state_from(value);
    check(ce_actor_set_mechanics(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene),
                                 &state),
          "set_mechanics");
    return DynamicValue{};
}

DynamicValue do_actor_move(std::uint32_t scene, std::uint32_t actor_id, const Json& input) {
    const ce_move_input move = move_input_from(input);
    check(ce_actor_move(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene), &move),
          "move");
    return DynamicValue{};
}

DynamicValue do_actor_move_state(std::uint32_t scene, std::uint32_t actor_id) {
    ce_move_state state{};
    check(ce_actor_get_move_state(scene_handle_or_throw(scene), actor_handle_or_throw(actor_id, scene),
                                  &state),
          "move_state");
    return json_result(Json{
        {"valid", state.valid != 0},
        {"in_flight", state.in_flight != 0},
        {"status", ce_status_string(state.status)},
        {"grounded", state.grounded != 0},
        {"ceiling", state.ceiling != 0},
        {"collided", state.collided != 0},
        {"position", {state.position.x, state.position.y, state.position.z}},
        {"normal", {state.normal.x, state.normal.y, state.normal.z}},
        {"rotation", {state.rotation.x, state.rotation.y, state.rotation.z}},
    });
}

DynamicValue do_actor_set_foot_plant(std::uint32_t scene, std::uint32_t actor_id,
                                     const std::string& bone, std::int64_t chain_length,
                                     double damping, double weight_decay) {
    if (chain_length < 0 || chain_length > 64) fail("chain_length is out of range");
    check(ce_actor_set_foot_plant(scene_handle_or_throw(scene),
                                  actor_handle_or_throw(actor_id, scene), bone.c_str(),
                                  static_cast<int32_t>(chain_length), static_cast<float>(damping),
                                  static_cast<float>(weight_decay)),
          "set_foot_plant");
    return DynamicValue{};
}

DynamicValue do_actor_clear_foot_plant(std::uint32_t scene, std::uint32_t actor_id,
                                       const std::string& bone) {
    check(ce_actor_clear_foot_plant(scene_handle_or_throw(scene),
                                    actor_handle_or_throw(actor_id, scene), bone.c_str()),
          "clear_foot_plant");
    return DynamicValue{};
}

DynamicValue do_actor_play_animation(std::uint32_t scene, std::uint32_t actor_id,
                                     const std::string& clip, double blend_seconds) {
    check(ce_actor_play_animation(scene_handle_or_throw(scene),
                                  actor_handle_or_throw(actor_id, scene), clip.c_str(),
                                  static_cast<float>(blend_seconds)),
          "play_animation");
    return DynamicValue{};
}

DynamicValue do_actor_pause_animation(std::uint32_t scene, std::uint32_t actor_id, bool paused) {
    check(ce_actor_pause_animation(scene_handle_or_throw(scene),
                                   actor_handle_or_throw(actor_id, scene), paused ? 1 : 0),
          "pause_animation");
    return DynamicValue{};
}

DynamicValue do_actor_stop_animation(std::uint32_t scene, std::uint32_t actor_id) {
    check(ce_actor_stop_animation(scene_handle_or_throw(scene),
                                  actor_handle_or_throw(actor_id, scene)),
          "stop_animation");
    return DynamicValue{};
}

DynamicValue do_actor_set_animation_speed(std::uint32_t scene, std::uint32_t actor_id,
                                          double speed) {
    check(ce_actor_set_animation_speed(scene_handle_or_throw(scene),
                                       actor_handle_or_throw(actor_id, scene),
                                       static_cast<float>(speed)),
          "set_animation_speed");
    return DynamicValue{};
}

DynamicValue do_actor_set_animation_loop(std::uint32_t scene, std::uint32_t actor_id, bool loop) {
    check(ce_actor_set_animation_loop(scene_handle_or_throw(scene),
                                      actor_handle_or_throw(actor_id, scene), loop ? 1 : 0),
          "set_animation_loop");
    return DynamicValue{};
}

DynamicValue do_camera_list(std::uint32_t scene_id) {
    ce_scene scene = scene_handle_or_throw(scene_id);
    std::size_t count = 0;
    check(ce_scene_camera_count(scene, &count), "camera_count");
    ce_camera active{};
    const ce_status active_status = ce_scene_active_camera(scene, &active);
    const std::uint32_t active_id =
        active_status == CE_OK && active.bits != 0 ? camera_id_for(scene_id, active) : 0;
    if (active_status != CE_OK && active_status != CE_NOT_FOUND) {
        check(active_status, "active_camera");
    }
    Json list = Json::array();
    for (std::size_t index = 0; index < count; ++index) {
        ce_camera camera{};
        check(ce_scene_camera_at(scene, index, &camera), "camera_at");
        if (camera.bits == 0) continue;
        const std::uint32_t id = camera_id_for(scene_id, camera);
        ce_pose pose{};
        ce_view view{};
        ce_projection projection{};
        check(ce_camera_get_pose(scene, camera, &pose), "camera pose");
        check(ce_camera_get_view(scene, camera, &view), "camera view");
        check(ce_camera_get_projection(scene, camera, &projection), "camera projection");
        list.push_back(Json{{"id", id},
                            {"active", id == active_id},
                            {"pose", to_json(pose)},
                            {"view", to_json(view)},
                            {"projection", to_json(projection)}});
    }
    return json_result(list);
}

DynamicValue do_camera_create(std::uint32_t scene_id, const Json& value) {
    const ce_camera_desc desc = camera_desc_from(value);
    ce_camera camera{};
    check(ce_camera_create(scene_handle_or_throw(scene_id), &desc, &camera), "create_camera");
    return DynamicValue{static_cast<std::int64_t>(camera_id_for(scene_id, camera))};
}

DynamicValue do_camera_destroy(std::uint32_t scene, std::uint32_t camera_id) {
    check(ce_camera_destroy(scene_handle_or_throw(scene), camera_handle_or_throw(camera_id)),
          "destroy_camera");
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.cameras.erase(camera_id);
    return DynamicValue{};
}

DynamicValue do_camera_info(std::uint32_t scene, std::uint32_t camera_id) {
    ce_scene scene_handle = scene_handle_or_throw(scene);
    ce_camera camera = camera_handle_or_throw(camera_id);
    ce_pose pose{};
    ce_view view{};
    ce_projection projection{};
    check(ce_camera_get_pose(scene_handle, camera, &pose), "camera pose");
    check(ce_camera_get_view(scene_handle, camera, &view), "camera view");
    check(ce_camera_get_projection(scene_handle, camera, &projection), "camera projection");
    return json_result(Json{{"pose", to_json(pose)},
                            {"view", to_json(view)},
                            {"projection", to_json(projection)}});
}

DynamicValue do_camera_set_pose(std::uint32_t scene, std::uint32_t camera_id, const Json& value) {
    const ce_pose pose = pose_from(value);
    check(ce_camera_set_pose(scene_handle_or_throw(scene), camera_handle_or_throw(camera_id), &pose),
          "set_pose");
    return DynamicValue{};
}

DynamicValue do_camera_set_view(std::uint32_t scene, std::uint32_t camera_id, const Json& value) {
    const ce_view view = view_from(value);
    check(ce_camera_set_view(scene_handle_or_throw(scene), camera_handle_or_throw(camera_id), &view),
          "set_view");
    return DynamicValue{};
}

DynamicValue do_camera_set_projection(std::uint32_t scene, std::uint32_t camera_id,
                                      const Json& value) {
    const ce_projection projection = projection_from(value);
    check(ce_camera_set_projection(scene_handle_or_throw(scene), camera_handle_or_throw(camera_id),
                                   &projection),
          "set_projection");
    return DynamicValue{};
}

DynamicValue do_camera_vision(std::uint32_t scene, std::uint32_t camera_id) {
    ce_scene scene_handle = scene_handle_or_throw(scene);
    ce_camera camera = camera_handle_or_throw(camera_id);
    const std::string render_mode = read_text([&](char* buffer, std::size_t* size) {
        return ce_camera_vision_render_mode(scene_handle, camera, buffer, size);
    }, "camera render_mode");
    const std::string denoiser = read_text([&](char* buffer, std::size_t* size) {
        return ce_camera_vision_denoiser(scene_handle, camera, buffer, size);
    }, "camera denoiser");
    std::uint8_t denoise = 0;
    check(ce_camera_vision_denoise(scene_handle, camera, &denoise), "camera denoise");
    return json_result(Json{{"render_mode", render_mode},
                            {"denoiser", denoiser},
                            {"denoise", denoise != 0}});
}

DynamicValue do_camera_set_vision(std::uint32_t scene, std::uint32_t camera_id, const Json& desc) {
    if (!desc.is_object()) fail("vision settings must be an object");
    ce_scene scene_handle = scene_handle_or_throw(scene);
    ce_camera camera = camera_handle_or_throw(camera_id);
    std::string render_mode = read_text([&](char* buffer, std::size_t* size) {
        return ce_camera_vision_render_mode(scene_handle, camera, buffer, size);
    }, "camera render_mode");
    std::string denoiser = read_text([&](char* buffer, std::size_t* size) {
        return ce_camera_vision_denoiser(scene_handle, camera, buffer, size);
    }, "camera denoiser");
    std::uint8_t denoise = 0;
    check(ce_camera_vision_denoise(scene_handle, camera, &denoise), "camera denoise");
    if (const auto it = desc.find("render_mode"); it != desc.end()) {
        render_mode = it->get<std::string>();
    }
    if (const auto it = desc.find("denoiser"); it != desc.end()) denoiser = it->get<std::string>();
    if (const auto it = desc.find("denoise"); it != desc.end()) {
        denoise = it->get<bool>() ? 1 : 0;
    }
    const auto overrides = [&](const char* key) {
        const auto it = desc.find(key);
        return it == desc.end() ? std::string{} : it->dump();
    };
    const ce_vision_settings settings{render_mode.c_str(), denoiser.c_str(), denoise};
    const std::string restir = overrides("restir_settings");
    const std::string reblur = overrides("reblur_settings");
    check(ce_camera_set_vision_with_overrides(scene_handle, camera, &settings, restir.c_str(),
                                              reblur.c_str()),
          "set_vision");
    return DynamicValue{};
}

DynamicValue do_camera_set_active(std::uint32_t scene, std::uint32_t camera_id) {
    check(ce_scene_set_active_camera(scene_handle_or_throw(scene),
                                     camera_handle_or_throw(camera_id)),
          "set_active_camera");
    return DynamicValue{};
}

DynamicValue do_model_import(std::uint32_t scene_id, const std::string& path, const Json& desc) {
    GeometryDescJson geometry = geometry_from(desc);
    geometry.value.model = geometry.strings.hold(path);
    ce_model model{};
    check(ce_model_import(scene_handle_or_throw(scene_id), path.c_str(), &geometry.value, &model),
          "import_model");
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const std::uint32_t id = state.allocate();
    state.models.emplace(id, ModelEntry{scene_id, model, {}});
    return DynamicValue{static_cast<std::int64_t>(id)};
}

DynamicValue do_model_state(std::uint32_t scene, std::uint32_t model_id) {
    ce_asset_state state = CE_ASSET_QUEUED;
    check(ce_model_state(scene_handle_or_throw(scene), model_handle_or_throw(scene, model_id),
                         &state),
          "model_state");
    return json_result(asset_state_string(state));
}

DynamicValue do_model_release(std::uint32_t scene, std::uint32_t model_id) {
    check(ce_model_release(scene_handle_or_throw(scene), model_handle_or_throw(scene, model_id)),
          "release_model");
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.models.erase(model_id);
    return DynamicValue{};
}

}  // namespace

void install() {
    static bool installed = false;
    if (installed) {
        return;
    }
    installed = true;

    // ---- engine ---------------------------------------------------------------
    add_typed("engine.info", {}, &do_engine_info);
    add_typed("engine.exit", {}, &do_engine_exit);
    add_typed("engine.flush", {}, &do_engine_flush);
    add_typed("texture.import", {param<std::string>("path")}, &do_texture_import);

    // ---- scene ----------------------------------------------------------------
    add_typed("scene.list", {}, &do_scene_list);
    add_typed("scene.create", {param<std::string>("name", "")}, &do_scene_create);
    add_typed("scene.destroy", {param<std::int64_t>("scene")}, &do_scene_destroy);
    add_typed("scene.info", {param<std::int64_t>("scene")}, &do_scene_info);
    add_typed("scene.create_trigger",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<double>("radius"), param<std::string>("name")},
              &do_scene_create_trigger);
    add_typed("scene.destroy_trigger",
              {param<std::int64_t>("scene"), param<std::int64_t>("id")},
              &do_scene_destroy_trigger);
    add_typed("scene.poll_triggers",
              {param<std::int64_t>("scene"), param<std::int64_t>("observer")},
              &do_scene_poll_triggers);
    add_typed("scene.set_name", {param<std::int64_t>("scene"), param<std::string>("name")},
              &do_scene_set_name);
    add_typed("scene.set_enabled", {param<std::int64_t>("scene"), param<bool>("enabled")},
              &do_scene_set_enabled);
    add_typed("scene.set_simulation_enabled",
              {param<std::int64_t>("scene"), param<bool>("enabled")},
              &do_scene_set_simulation_enabled);
    add_typed("scene.assets", {param<std::int64_t>("scene")}, &do_scene_assets);
    add_typed("scene.set_environment",
              {param<std::int64_t>("scene"), param<JsonText>("environment")},
              &do_scene_set_environment);
    add_typed("scene.environment", {param<std::int64_t>("scene")}, &do_scene_environment);
    add_typed("scene.play_sound",
              {param<std::int64_t>("scene"), param<JsonText>("desc")},
              &do_scene_play_sound);
    add_typed("scene.stop_sound",
              {param<std::int64_t>("scene"), param<std::int64_t>("sound")},
              &do_scene_stop_sound);
    add_typed("scene.sound_count", {param<std::int64_t>("scene")}, &do_scene_sound_count);
    add_typed("scene.request_screenshot",
              {param<std::int64_t>("scene"), param<JsonText>("desc")},
              &do_scene_request_screenshot);
    add_typed("scene.screenshot_state",
              {param<std::int64_t>("scene"), param<std::int64_t>("screenshot")},
              &do_scene_screenshot_state);

    // ---- actor ----------------------------------------------------------------
    add_typed("scene.poll_actor_events", {param<std::int64_t>("scene")},
              &do_scene_poll_actor_events);
    add_typed("actor.list", {param<std::int64_t>("scene")}, &do_actor_list);
    add_typed("actor.create", {param<std::int64_t>("scene"), param<JsonText>("desc")},
              &do_actor_create);
    add_typed("actor.destroy", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
              &do_actor_destroy);
    add_typed("actor.info", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
              &do_actor_info);
    add_typed("actor.set_transform",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<JsonText>("transform")},
              &do_actor_set_transform);
    add_typed("actor.set_matrix",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<JsonText>("matrix")},
              &do_actor_set_matrix);
    add_typed("actor.transform", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
              &do_actor_transform);
    add_typed("actor.set_visible",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"), param<bool>("visible")},
              &do_actor_set_visible);
    add_typed("actor.set_name",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<std::string>("name")},
              &do_actor_set_name);
    add_typed("actor.set_materials",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<JsonText>("materials")},
              &do_actor_set_materials);
    add_typed("actor.bounds", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
              &do_actor_bounds);
    add_typed("actor.asset_state", {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
              &do_actor_asset_state);
    add_typed("actor.animation_state",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
              &do_actor_animation_state);
    add_typed("actor.mechanics",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
              &do_actor_mechanics);
    add_typed("actor.set_mechanics",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<JsonText>("state")},
              &do_actor_set_mechanics);
    add_typed("actor.move",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<JsonText>("input")},
              &do_actor_move);
    add_typed("actor.move_state",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
              &do_actor_move_state);
    add_typed("actor.set_foot_plant",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<std::string>("bone"), param<std::int64_t>("chain_length", 3),
               param<double>("damping", 0.88), param<double>("weight_decay", 0.8)},
              &do_actor_set_foot_plant);
    add_typed("actor.clear_foot_plant",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<std::string>("bone")},
              &do_actor_clear_foot_plant);
    add_typed("actor.play_animation",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"),
               param<std::string>("clip"), param<double>("blend_seconds", 0.2)},
              &do_actor_play_animation);
    add_typed("actor.pause_animation",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"), param<bool>("paused")},
              &do_actor_pause_animation);
    add_typed("actor.stop_animation",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor")},
              &do_actor_stop_animation);
    add_typed("actor.set_animation_speed",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"), param<double>("speed")},
              &do_actor_set_animation_speed);
    add_typed("actor.set_animation_loop",
              {param<std::int64_t>("scene"), param<std::int64_t>("actor"), param<bool>("loop")},
              &do_actor_set_animation_loop);

    // ---- camera ---------------------------------------------------------------
    add_typed("camera.list", {param<std::int64_t>("scene")}, &do_camera_list);
    add_typed("camera.create",
              {param<std::int64_t>("scene"), param<JsonText>("desc", JsonText{"{}"})},
              &do_camera_create);
    add_typed("camera.destroy", {param<std::int64_t>("scene"), param<std::int64_t>("camera")},
              &do_camera_destroy);
    add_typed("camera.info", {param<std::int64_t>("scene"), param<std::int64_t>("camera")},
              &do_camera_info);
    add_typed("camera.set_pose",
              {param<std::int64_t>("scene"), param<std::int64_t>("camera"),
               param<JsonText>("pose")},
              &do_camera_set_pose);
    add_typed("camera.set_view",
              {param<std::int64_t>("scene"), param<std::int64_t>("camera"),
               param<JsonText>("view")},
              &do_camera_set_view);
    add_typed("camera.set_projection",
              {param<std::int64_t>("scene"), param<std::int64_t>("camera"),
               param<JsonText>("projection")},
              &do_camera_set_projection);
    add_typed("camera.vision",
              {param<std::int64_t>("scene"), param<std::int64_t>("camera")},
              &do_camera_vision);
    add_typed("camera.set_vision",
              {param<std::int64_t>("scene"), param<std::int64_t>("camera"),
               param<JsonText>("settings")},
              &do_camera_set_vision);
    add_typed("camera.set_active", {param<std::int64_t>("scene"), param<std::int64_t>("camera")},
              &do_camera_set_active);

    // ---- model ----------------------------------------------------------------
    add_typed("model.import",
              {param<std::int64_t>("scene"), param<std::string>("path"),
               param<JsonText>("desc", JsonText{"{}"})},
              &do_model_import);
    add_typed("model.state", {param<std::int64_t>("scene"), param<std::int64_t>("model")},
              &do_model_state);
    add_typed("model.release", {param<std::int64_t>("scene"), param<std::int64_t>("model")},
              &do_model_release);
}

void uninstall() {
    for (const std::string& name : g_registered) {
        unregister_dynamic_function(name);
    }
    g_registered.clear();
}

}  // namespace Corona::Host::EngineBridge
