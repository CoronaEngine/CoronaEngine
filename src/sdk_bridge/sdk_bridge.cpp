#include <CoronaEngine.h>

#include <resource/resource_manager.h>

#include <horizon/core/logging.h>

#include <editor_host/editor_signal.h>
#include <host_signals.h>
#include <systems/ui/cef/dynamic_bridge.h>

#include <cmath>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "sdk_bridge.h"
#include "sdk_json.h"
#include "sdk_schema.h"

namespace Corona::Host::Bridge {
namespace {

using Systems::UI::DynamicArgs;
using Systems::UI::DynamicFuncDesc;
using Systems::UI::DynamicValue;
using Systems::UI::JsonText;
using Systems::UI::param;
using Systems::UI::ParamSpec;
using Systems::UI::register_dynamic_function;
using Systems::UI::unregister_dynamic_function;

struct ActorEventState {
    bool asset_ready{false};
    bool animation_finished{false};
};

std::unordered_map<std::uint32_t, ActorEventState> actor_event_states;

struct ActorEntry {
    std::uint32_t scene = 0;
    Actor actor;
};

struct CameraEntry {
    std::uint32_t scene = 0;
    Camera camera;
};

struct ModelEntry {
    std::uint32_t scene = 0;
    ModelId model;
    std::string last_state;  ///< 上一次观察到的状态，用于推送状态变化事件
};

struct Tables {
    std::mutex mutex;
    std::uint32_t next_id = 1;
    std::unordered_map<std::uint32_t, Scene> scenes;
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

DynamicValue json_result(const Json& value) { return JsonText{value.dump()}; }

void emit_scene_changed(std::uint32_t scene_id) {
#if CORONA_ENABLE_CEF
    Corona::Systems::UI::publish_dynamic_event("scene.changed", Json{{"scene", scene_id}}.dump());
#else
    (void)scene_id;  // no UI transport without CEF
#endif
}

[[noreturn]] void fail(const std::string& message) { throw std::runtime_error(message); }

void check(Status status, const char* what) {
    if (status != Status::Ok) {
        fail(std::string(what) + ": " + to_string(status));
    }
}

template <class T>
T unwrap(Result<T>&& result, const char* what) {
    if (!result) {
        fail(std::string(what) + ": " + to_string(result.status()));
    }
    return std::move(result).value();
}

Scene scene_or_throw(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.scenes.find(id);
    if (found == state.scenes.end() || !found->second) {
        fail("unknown scene " + std::to_string(id));
    }
    return found->second;
}

// 外部（宿主直接调 SDK）创建的 actor 也需要 id：按 ActorId 做惰性登记。
// 前端拿到的 model id 是桥接表里的小整数；SDK 要的是引擎的 64 位 ModelId。
std::uint64_t model_bits_or_throw(std::uint32_t scene_id, std::uint32_t bridge_id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.models.find(bridge_id);
    if (found == state.models.end() || found->second.scene != scene_id) {
        fail("unknown model " + std::to_string(bridge_id) + " in scene " +
             std::to_string(scene_id));
    }
    return found->second.model.bits;
}
std::uint32_t actor_id_for(std::uint32_t scene_id, const Actor& actor) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, entry] : state.actors) {
        if (entry.scene == scene_id && entry.actor && actor &&
            entry.actor.id().bits == actor.id().bits) {
            return id;
        }
    }
    const std::uint32_t id = state.allocate();
    state.actors.emplace(id, ActorEntry{scene_id, actor});
    return id;
}

std::uint32_t camera_id_for(std::uint32_t scene_id, const Camera& camera) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, entry] : state.cameras) {
        if (entry.scene == scene_id && entry.camera && camera &&
            entry.camera.id().bits == camera.id().bits) {
            return id;
        }
    }
    const std::uint32_t id = state.allocate();
    state.cameras.emplace(id, CameraEntry{scene_id, camera});
    return id;
}

Actor actor_or_throw(std::uint32_t id, std::optional<std::uint32_t> scene = std::nullopt) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.actors.find(id);
    if (found == state.actors.end() || !found->second.actor ||
        (scene && found->second.scene != *scene)) {
        fail("unknown actor " + std::to_string(id));
    }
    return found->second.actor;
}

Camera camera_or_throw(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.cameras.find(id);
    if (found == state.cameras.end() || !found->second.camera) {
        fail("unknown camera " + std::to_string(id));
    }
    return found->second.camera;
}

ModelId model_or_throw(std::uint32_t id) {
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const auto found = state.models.find(id);
    if (found == state.models.end()) {
        fail("unknown model " + std::to_string(id));
    }
    return found->second.model;
}

void add(std::string name,
         std::vector<ParamSpec> params,
         std::function<DynamicValue(const DynamicArgs&)> callback) {
    const std::string registered_name = name;
    DynamicFuncDesc desc;
    desc.name = std::move(name);
    desc.params = std::move(params);
    desc.callback = std::move(callback);
    if (register_dynamic_function(std::move(desc))) {
        g_registered.push_back(registered_name);
    }
}

// Typed dispatch: the handler's own signature says how each argument is decoded, so the registry
// line carries no JSON plumbing. `arg_decoder<T>` is the bridge from DynamicValue to the C++ type
// a handler asks for.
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

Json actor_json(std::uint32_t scene_id, const Actor& actor) {
    const Json info{{"id", actor_id_for(scene_id, actor)},
                    {"guid", actor.guid()},
                    {"route", actor.model_path()},
                    {"name", actor.name()},
                    {"visible", actor.visible()},
                    {"has_body", actor.has_body()},
                    {"asset", to_json(actor.asset_state())},
                    {"transform", to_json(actor.transform())}};
    return info;
}

// ============================================================================
// Handlers. The registration table below owns names, parameter specs and JSON decoding; these
// functions own the scene semantics.
// ============================================================================

DynamicValue do_engine_info() {
    Engine& engine = Engine::instance();
    return json_result(Json{{"version", "0.5.0"},
                            {"initialized", static_cast<bool>(engine)},
                            {"should_exit", engine.should_exit()}});
}

DynamicValue do_engine_exit() {
    Engine::instance().request_exit();
    return DynamicValue{};
}

DynamicValue do_engine_flush() {
    check(Engine::instance().flush(), "flush");
    return DynamicValue{};
}

DynamicValue do_texture_import(const std::string& path) {
    try {
        const auto id = Corona::Resource::ResourceManager::get_instance().import_sync(
            std::filesystem::u8path(path));
        return DynamicValue{static_cast<std::int64_t>(id)};
    } catch (const std::exception& error) {
        fail(std::string("texture.import: ") + error.what());
    }
}

// The editor page and the runtime talk through one opaque mailbox: the page posts a name plus
// a JSON payload, the runtime settles a result, the page collects results. No signal name is
// known here, so a new editor feature never adds a function to this table.
DynamicValue do_editor_signal(const std::string& name, const std::string& payload) {
    const std::uint64_t id = Corona::Editor::SignalMailbox::instance().post(name, payload);
    CFW_LOG_INFO("[Bridge] editor.signal name={} id={} payload={}B mailbox={}",
                 name, id, payload.size(),
                 reinterpret_cast<std::uintptr_t>(&Corona::Editor::SignalMailbox::instance()));
    return DynamicValue{static_cast<std::int64_t>(id)};
}

DynamicValue do_editor_results() {
    Json list = Json::array();
    for (const auto& result : Corona::Editor::SignalMailbox::instance().drain_results()) {
        list.push_back(Json{{"id", result.id}, {"ok", result.ok}, {"json", result.json}});
    }
    return json_result(list);
}

std::optional<Corona::Host::PendingSignal> take_host_signal() {
    auto request = Corona::Editor::SignalMailbox::instance().take();
    if (!request) return std::nullopt;
    return Corona::Host::PendingSignal{request->id, std::move(request->name),
                                       std::move(request->payload)};
}

void settle_host_signal(std::uint64_t id, bool ok, const std::string& json) {
    Corona::Editor::SignalMailbox::instance().settle(id, ok, json);
}

DynamicValue do_scene_list() {
    Json list = Json::array();
    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    for (const auto& [id, scene] : state.scenes) {
        if (!scene) {
            continue;
        }
        list.push_back(Json{{"id", id},
                            {"name", scene.name()},
                            {"enabled", scene.enabled()},
                            {"simulation", scene.simulation_enabled()}});
    }
    return json_result(list);
}

DynamicValue do_scene_create(const std::string& name) {
    SceneDesc desc{};
    corona_scene_desc_default(&desc);
    desc.name = name;

    Scene scene = unwrap(Engine::instance().create_scene(desc), "create_scene");

    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const std::uint32_t id = state.allocate();
    state.scenes.emplace(id, scene);
    // The editor keeps its own scene list; tell it a scene exists now instead of making the user
    // hit refresh.
    emit_scene_changed(id);
    return DynamicValue{static_cast<std::int64_t>(id)};
}

DynamicValue do_scene_destroy(std::uint32_t id) {
    Scene scene;
    {
        auto& state = tables();
        std::lock_guard<std::mutex> lock(state.mutex);
        const auto found = state.scenes.find(id);
        if (found == state.scenes.end()) {
            fail("unknown scene " + std::to_string(id));
        }
        scene = found->second;

        for (auto it = state.actors.begin(); it != state.actors.end();) {
            it = it->second.scene == id ? state.actors.erase(it) : std::next(it);
        }
        for (auto it = state.cameras.begin(); it != state.cameras.end();) {
            it = it->second.scene == id ? state.cameras.erase(it) : std::next(it);
        }
        for (auto it = state.models.begin(); it != state.models.end();) {
            it = it->second.scene == id ? state.models.erase(it) : std::next(it);
        }
        state.scenes.erase(found);
    }
    check(Engine::instance().destroy_scene(scene), "destroy_scene");
    emit_scene_changed(id);
    return DynamicValue{};
}

DynamicValue do_scene_create_trigger(std::uint32_t scene_id, std::uint32_t actor,
                                        double radius, const std::string& name) {
    Scene scene = scene_or_throw(scene_id);
    Actor target = actor_or_throw(actor);
    const auto id = unwrap(scene.create_trigger(target, static_cast<float>(radius), name),
                           "create_trigger");
    return DynamicValue{static_cast<std::int64_t>(id)};
}

DynamicValue do_scene_destroy_trigger(std::uint32_t scene_id, std::int64_t id) {
    check(scene_or_throw(scene_id).destroy_trigger(static_cast<TriggerId>(id)),
          "destroy_trigger");
    return DynamicValue{};
}

DynamicValue do_scene_poll_triggers(std::uint32_t scene_id, std::uint32_t observer) {
    Scene scene = scene_or_throw(scene_id);
    Actor actor = actor_or_throw(observer);
    Json list = Json::array();
    for (const auto& event : scene.poll_triggers(actor)) {
        list.push_back(Json{{"id", event.id},
                            {"name", event.name},
                            {"target", event.target},
                            {"entered", event.entered}});
    }
    return json_result(list);
}

DynamicValue do_scene_info(std::uint32_t id) {
    Scene scene = scene_or_throw(id);
    const Camera active = scene.active_camera();
    Json info{{"id", id},
              {"name", scene.name()},
              {"enabled", scene.enabled()},
              {"simulation", scene.simulation_enabled()},
              {"assets", to_json(scene.assets())},
              {"bounds", to_json(scene.bounds())},
              {"actors", scene.actor_count()},
              {"cameras", scene.camera_count()},
              {"active_camera", active ? Json(static_cast<std::int64_t>(camera_id_for(id, active)))
                                       : Json(nullptr)}};
    return json_result(info);
}

DynamicValue do_scene_set_name(std::uint32_t scene, const std::string& name) {
    check(scene_or_throw(scene).set_name(name), "set_name");
    return DynamicValue{};
}

DynamicValue do_scene_set_enabled(std::uint32_t scene, bool enabled) {
    check(scene_or_throw(scene).set_enabled(enabled), "set_enabled");
    return DynamicValue{};
}

DynamicValue do_scene_set_simulation_enabled(std::uint32_t scene, bool enabled) {
    check(scene_or_throw(scene).set_simulation_enabled(enabled), "set_simulation_enabled");
    return DynamicValue{};
}

DynamicValue do_scene_assets(std::uint32_t scene) {
    return json_result(to_json(scene_or_throw(scene).assets()));
}

DynamicValue do_scene_set_environment(std::uint32_t scene, const Json& desc) {
    if (!desc.is_object()) fail("environment must be an object");
    const auto lighting = desc.find("authored_lighting");
    const auto text = lighting == desc.end() ? std::string{} : lighting->dump();
    check(scene_or_throw(scene).set_environment(environment_from(desc), text), "set_environment");
    return DynamicValue{};
}

DynamicValue do_scene_environment(std::uint32_t scene) {
    return json_result(to_json(scene_or_throw(scene).environment()));
}

// Audio: the JSON desc mirrors SoundDesc, but `source` is a bridge actor id that must be
// translated to the SDK's ActorId before playback.
DynamicValue do_scene_play_sound(std::uint32_t scene_id, const Json& desc) {
    Scene scene = scene_or_throw(scene_id);
    if (!desc.is_object()) fail("sound desc must be an object");

    SoundDesc sound{};
    corona_sound_desc_default(&sound);
    if (const auto it = desc.find("path"); it != desc.end()) {
        sound.path = it->get<std::string>();
    }
    if (sound.path.empty()) fail("sound.path is required");
    if (const auto it = desc.find("volume"); it != desc.end()) {
        sound.volume = it->get<float>();
    }
    if (const auto it = desc.find("loop"); it != desc.end()) {
        sound.loop = it->get<bool>();
    }
    if (const auto it = desc.find("source"); it != desc.end() && !it->is_null()) {
        const std::int64_t source = it->get<std::int64_t>();
        if (source < 0 || static_cast<std::uint64_t>(source) > 0xFFFFFFFFull) {
            fail("sound.source is out of range");
        }
        if (source != 0) {
            sound.source = actor_or_throw(static_cast<std::uint32_t>(source)).id();
        }
    }

    const SoundId id = unwrap(scene.play_sound(sound), "play_sound");
    return DynamicValue{static_cast<std::int64_t>(id.bits)};
}

DynamicValue do_scene_stop_sound(std::uint32_t scene_id, std::int64_t sound_bits) {
    Scene scene = scene_or_throw(scene_id);
    check(scene.stop_sound(SoundId{static_cast<std::uint64_t>(sound_bits)}), "stop_sound");
    return DynamicValue{};
}

DynamicValue do_scene_sound_count(std::uint32_t scene_id) {
    return DynamicValue{static_cast<std::int64_t>(scene_or_throw(scene_id).sound_count())};
}

DynamicValue do_scene_request_screenshot(std::uint32_t scene_id, const Json& desc) {
    Scene scene = scene_or_throw(scene_id);
    if (!desc.is_object()) fail("screenshot desc must be an object");

    ScreenshotDesc shot{};
    corona_screenshot_desc_default(&shot);
    if (const auto it = desc.find("path"); it != desc.end()) shot.path = it->get<std::string>();
    if (const auto it = desc.find("camera"); it != desc.end() && !it->is_null()) {
        const std::int64_t camera = it->get<std::int64_t>();
        if (camera < 0 || static_cast<std::uint64_t>(camera) > 0xFFFFFFFFull) {
            fail("screenshot.camera is out of range");
        }
        if (camera != 0) {
            shot.camera = camera_or_throw(static_cast<std::uint32_t>(camera)).id();
        }
    }
    if (const auto it = desc.find("render_frames"); it != desc.end()) {
        shot.render_frames = it->get<unsigned>();
    }
    if (const auto it = desc.find("warmup_frames"); it != desc.end()) {
        shot.warmup_frames = it->get<unsigned>();
    }
    if (const auto it = desc.find("timings_path"); it != desc.end()) {
        shot.timings_path = it->get<std::string>();
    }

    const ScreenshotId id = unwrap(scene.request_screenshot(shot), "request_screenshot");
    return DynamicValue{static_cast<std::int64_t>(id.bits)};
}

DynamicValue do_scene_screenshot_state(std::uint32_t scene_id, std::int64_t screenshot_bits) {
    Scene scene = scene_or_throw(scene_id);
    const ScreenshotState state =
        scene.screenshot_state(ScreenshotId{static_cast<std::uint64_t>(screenshot_bits)});
    if (state.status == Status::StaleHandle) fail("screenshot id is stale");
    return json_result(Json{
        {"done", state.done},
        {"ok", state.ok},
        {"status", Corona::Sdk::to_string(state.status)},
        {"path", state.path},
    });
}

DynamicValue do_scene_poll_actor_events(std::uint32_t scene) {
    Json list = Json::array();
    std::lock_guard<std::mutex> lock(tables().mutex);
    for (auto& [id, entry] : tables().actors) {
        if (entry.scene != scene || !entry.actor) continue;
        const std::string guid = entry.actor.guid();
        if (guid.empty()) continue;
        const auto asset = entry.actor.asset_state();
        const auto animation = entry.actor.animation_state();
        auto& state = actor_event_states[id];
        const bool asset_ready = asset == Corona::Sdk::AssetState::Ready;
        if (asset_ready && !state.asset_ready) {
            list.push_back(Json{{"target", guid}, {"kind", "asset_ready"}});
        }
        state.asset_ready = asset_ready;
        if (!animation.current_clip.empty() && animation.finished &&
            !state.animation_finished) {
            list.push_back(Json{{"target", guid},
                                {"kind", "animation_end"},
                                {"clip", animation.current_clip}});
        }
        state.animation_finished = animation.finished;
    }
    return json_result(list);
}

DynamicValue do_actor_list(std::uint32_t scene_id) {
    Scene scene = scene_or_throw(scene_id);
    Json list = Json::array();
    for (const Actor& actor : scene.actors()) {
        if (actor) {
            list.push_back(actor_json(scene_id, actor));
        }
    }
    return json_result(list);
}

DynamicValue do_actor_create(std::uint32_t scene_id, const ActorDesc& actor_desc) {
    Scene scene = scene_or_throw(scene_id);

    ActorDesc desc = actor_desc;
    if (desc.geometry.has_value() && desc.geometry->model_id != 0) {
        // 句柄回译：前端拿到的是桥接表里的小整数，SDK 要引擎的 64 位 ModelId。
        desc.geometry->model_id =
            model_bits_or_throw(scene_id, static_cast<std::uint32_t>(desc.geometry->model_id));
    }
    Actor actor = unwrap(scene.create_actor(desc), "create_actor");
    emit_scene_changed(scene_id);
    return DynamicValue{static_cast<std::int64_t>(actor_id_for(scene_id, actor))};
}

DynamicValue do_actor_destroy(std::uint32_t scene_id, std::uint32_t actor_id) {
    Scene scene = scene_or_throw(scene_id);
    const Actor actor = actor_or_throw(actor_id);
    check(scene.destroy_actor(actor), "destroy_actor");

    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.actors.erase(actor_id);
    return DynamicValue{};
}

DynamicValue do_actor_info(std::uint32_t scene_id, std::uint32_t actor_id) {
    const Actor actor = actor_or_throw(actor_id);
    Json info = actor_json(scene_id, actor);
    info["bounds"] = to_json(actor.bounds());
    info["materials"] = Json::array();
    for (const MaterialOverride& material : actor.material_overrides()) {
        info["materials"].push_back(to_json(material));
    }
    return json_result(info);
}

DynamicValue do_actor_set_transform(std::uint32_t scene, std::uint32_t actor,
                                    const Transform& transform) {
    (void)scene;
    check(actor_or_throw(actor).set_transform(transform), "set_transform");
    return DynamicValue{};
}

DynamicValue do_actor_set_matrix(std::uint32_t scene, std::uint32_t actor, const Json& values) {
    if (!values.is_array() || values.size() != 16) {
        fail("expected a 16-element column-major matrix");
    }
    ktm::fmat4x4 matrix;
    for (int i = 0; i < 16; ++i) {
        if (!values[i].is_number() || !std::isfinite(values[i].get<float>())) {
            fail("matrix entries must be finite numbers");
        }
        matrix[i / 4][i % 4] = values[i].get<float>();
    }
    if (matrix[0][3] != 0.f || matrix[1][3] != 0.f || matrix[2][3] != 0.f || matrix[3][3] != 1.f) {
        fail("expected an affine matrix");
    }
    check(actor_or_throw(actor, scene).set_matrix(matrix), "set_matrix");
    return DynamicValue{};
}

DynamicValue do_actor_transform(std::uint32_t scene, std::uint32_t actor) {
    (void)scene;
    return json_result(to_json(actor_or_throw(actor).transform()));
}

DynamicValue do_actor_set_visible(std::uint32_t scene, std::uint32_t actor, bool visible) {
    (void)scene;
    check(actor_or_throw(actor).set_visible(visible), "set_visible");
    return DynamicValue{};
}

DynamicValue do_actor_set_name(std::uint32_t scene, std::uint32_t actor,
                               const std::string& name) {
    (void)scene;
    check(actor_or_throw(actor).set_name(name), "set_name");
    return DynamicValue{};
}

DynamicValue do_actor_set_materials(std::uint32_t scene, std::uint32_t actor,
                                    const Json& materials) {
    (void)scene;
    if (!materials.is_array()) {
        fail("materials must be an array");
    }
    std::vector<MaterialOverride> overrides;
    overrides.reserve(materials.size());
    for (const Json& entry : materials) {
        overrides.push_back(material_from(entry));
    }
    check(actor_or_throw(actor).set_material_overrides(overrides), "set_material_overrides");
    return DynamicValue{};
}

DynamicValue do_actor_bounds(std::uint32_t scene, std::uint32_t actor) {
    (void)scene;
    return json_result(to_json(actor_or_throw(actor).bounds()));
}

DynamicValue do_actor_asset_state(std::uint32_t scene, std::uint32_t actor) {
    (void)scene;
    return json_result(to_json(actor_or_throw(actor).asset_state()));
}

DynamicValue do_actor_animation_state(std::uint32_t scene, std::uint32_t actor) {
    (void)scene;
    return json_result(to_json(actor_or_throw(actor).animation_state()));
}

DynamicValue do_actor_mechanics(std::uint32_t scene, std::uint32_t actor) {
    (void)scene;
    return json_result(to_json(actor_or_throw(actor).mechanics()));
}

DynamicValue do_actor_set_mechanics(std::uint32_t scene, std::uint32_t actor,
                                    const MechanicsState& state) {
    (void)scene;
    check(actor_or_throw(actor).set_mechanics(state), "set_mechanics");
    return DynamicValue{};
}

DynamicValue do_actor_move(std::uint32_t scene, std::uint32_t actor, const Json& input) {
    (void)scene;
    if (!input.is_object()) fail("move input must be an object");
    MoveInput move{};
    if (const auto it = input.find("velocity"); it != input.end()) {
        if (!it->is_array() || it->size() != 3) fail("move.velocity must be [x,y,z]");
        move.velocity = ktm::fvec3{(*it)[0].get<float>(), (*it)[1].get<float>(),
                                   (*it)[2].get<float>()};
    }
    if (const auto it = input.find("dt"); it != input.end()) move.dt = it->get<float>();
    if (const auto it = input.find("jump"); it != input.end()) move.jump = it->get<bool>();
    if (const auto it = input.find("turn"); it != input.end()) move.turn = it->get<bool>();
    if (const auto it = input.find("facing"); it != input.end()) move.facing = it->get<float>();
    check(actor_or_throw(actor).move(move), "move");
    return DynamicValue{};
}

DynamicValue do_actor_move_state(std::uint32_t scene, std::uint32_t actor) {
    (void)scene;
    const MoveState state = actor_or_throw(actor).move_state();
    return json_result(Json{
        {"valid", state.valid},
        {"in_flight", state.in_flight},
        {"status", Corona::Sdk::to_string(state.status)},
        {"grounded", state.grounded},
        {"ceiling", state.ceiling},
        {"collided", state.collided},
        {"position", {state.position.x, state.position.y, state.position.z}},
        {"normal", {state.normal.x, state.normal.y, state.normal.z}},
        {"rotation", {state.rotation.x, state.rotation.y, state.rotation.z}},
    });
}

DynamicValue do_actor_set_foot_plant(std::uint32_t scene, std::uint32_t actor,
                                     const std::string& bone, std::int64_t chain_length,
                                     double damping, double weight_decay) {
    (void)scene;
    if (chain_length < 0 || chain_length > 64) fail("chain_length is out of range");
    check(actor_or_throw(actor).set_foot_plant(bone, static_cast<int>(chain_length),
                                               static_cast<float>(damping),
                                               static_cast<float>(weight_decay)),
          "set_foot_plant");
    return DynamicValue{};
}

DynamicValue do_actor_clear_foot_plant(std::uint32_t scene, std::uint32_t actor,
                                       const std::string& bone) {
    (void)scene;
    check(actor_or_throw(actor).clear_foot_plant(bone), "clear_foot_plant");
    return DynamicValue{};
}

DynamicValue do_actor_play_animation(std::uint32_t scene, std::uint32_t actor,
                                     const std::string& clip, double blend_seconds) {
    (void)scene;
    check(actor_or_throw(actor).play_animation(clip, static_cast<float>(blend_seconds)),
          "play_animation");
    return DynamicValue{};
}

DynamicValue do_actor_pause_animation(std::uint32_t scene, std::uint32_t actor, bool paused) {
    (void)scene;
    check(actor_or_throw(actor).pause_animation(paused), "pause_animation");
    return DynamicValue{};
}

DynamicValue do_actor_stop_animation(std::uint32_t scene, std::uint32_t actor) {
    (void)scene;
    check(actor_or_throw(actor).stop_animation(), "stop_animation");
    return DynamicValue{};
}

DynamicValue do_actor_set_animation_speed(std::uint32_t scene, std::uint32_t actor, double speed) {
    (void)scene;
    check(actor_or_throw(actor).set_animation_speed(static_cast<float>(speed)),
          "set_animation_speed");
    return DynamicValue{};
}

DynamicValue do_actor_set_animation_loop(std::uint32_t scene, std::uint32_t actor, bool loop) {
    (void)scene;
    check(actor_or_throw(actor).set_animation_loop(loop), "set_animation_loop");
    return DynamicValue{};
}

DynamicValue do_camera_list(std::uint32_t scene_id) {
    Scene scene = scene_or_throw(scene_id);
    const Camera active = scene.active_camera();
    const std::uint32_t active_id = active ? camera_id_for(scene_id, active) : 0;

    // 桥接表记录了这个场景里通过桥创建的相机；Scene 没有公开枚举接口。
    Json list = Json::array();
    {
        auto& state = tables();
        std::lock_guard<std::mutex> lock(state.mutex);
        for (const auto& [id, entry] : state.cameras) {
            if (entry.scene != scene_id || !entry.camera) {
                continue;
            }
            const Camera& camera = entry.camera;
            list.push_back(Json{{"id", id},
                                {"active", id == active_id},
                                {"pose", to_json(camera.pose())},
                                {"view", to_json(camera.view())},
                                {"projection", to_json(camera.projection())}});
        }
    }
    return json_result(list);
}

DynamicValue do_camera_create(std::uint32_t scene_id, const CameraDesc& desc) {
    Scene scene = scene_or_throw(scene_id);
    Camera camera = unwrap(scene.create_camera(desc), "create_camera");
    return DynamicValue{static_cast<std::int64_t>(camera_id_for(scene_id, camera))};
}

DynamicValue do_camera_destroy(std::uint32_t scene, std::uint32_t camera_id) {
    Scene scene_or_fail = scene_or_throw(scene);
    check(scene_or_fail.destroy_camera(camera_or_throw(camera_id)), "destroy_camera");

    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.cameras.erase(camera_id);
    return DynamicValue{};
}

DynamicValue do_camera_info(std::uint32_t scene, std::uint32_t camera) {
    (void)scene;
    const Camera camera_value = camera_or_throw(camera);
    return json_result(Json{{"pose", to_json(camera_value.pose())},
                            {"view", to_json(camera_value.view())},
                            {"projection", to_json(camera_value.projection())}});
}

DynamicValue do_camera_set_pose(std::uint32_t scene, std::uint32_t camera, const Pose& pose) {
    (void)scene;
    check(camera_or_throw(camera).set_pose(pose), "set_pose");
    return DynamicValue{};
}

DynamicValue do_camera_set_view(std::uint32_t scene, std::uint32_t camera, const View& view) {
    (void)scene;
    check(camera_or_throw(camera).set_view(view), "set_view");
    return DynamicValue{};
}

DynamicValue do_camera_set_projection(std::uint32_t scene, std::uint32_t camera,
                                      const Projection& projection) {
    (void)scene;
    check(camera_or_throw(camera).set_projection(projection), "set_projection");
    return DynamicValue{};
}

DynamicValue do_camera_vision(std::uint32_t scene, std::uint32_t camera) {
    (void)scene;
    const VisionSettings settings = camera_or_throw(camera).vision();
    return json_result(Json{
        {"render_mode", settings.render_mode},
        {"denoiser", settings.denoiser},
        {"denoise", settings.denoise},
    });
}

DynamicValue do_camera_set_vision(std::uint32_t scene, std::uint32_t camera, const Json& desc) {
    (void)scene;
    if (!desc.is_object()) fail("vision settings must be an object");
    Camera camera_value = camera_or_throw(camera);
    VisionSettings settings = camera_value.vision();
    if (const auto it = desc.find("render_mode"); it != desc.end()) {
        settings.render_mode = it->get<std::string>();
    }
    if (const auto it = desc.find("denoiser"); it != desc.end()) {
        settings.denoiser = it->get<std::string>();
    }
    if (const auto it = desc.find("denoise"); it != desc.end()) {
        settings.denoise = it->get<bool>();
    }
    const auto overrides = [&](const char* key) {
        const auto it = desc.find(key);
        return it == desc.end() ? std::string{} : it->dump();
    };
    check(camera_value.set_vision(settings, overrides("restir_settings"), overrides("reblur_settings")),
          "set_vision");
    return DynamicValue{};
}

DynamicValue do_camera_set_active(std::uint32_t scene, std::uint32_t camera) {
    Scene scene_value = scene_or_throw(scene);
    check(scene_value.set_active_camera(camera_or_throw(camera)), "set_active_camera");
    return DynamicValue{};
}

DynamicValue do_model_import(std::uint32_t scene_id, const std::string& path,
                             const GeometryDesc& desc) {
    Scene scene = scene_or_throw(scene_id);
    const ModelId model = unwrap(scene.import_model(path, desc), "import_model");

    auto& state = tables();
    std::lock_guard<std::mutex> lock(state.mutex);
    const std::uint32_t id = state.allocate();
    state.models.emplace(id, ModelEntry{scene_id, model});
    return DynamicValue{static_cast<std::int64_t>(id)};
}

DynamicValue do_model_state(std::uint32_t scene, std::uint32_t model) {
    Scene scene_value = scene_or_throw(scene);
    return json_result(to_json(scene_value.model_state(model_or_throw(model))));
}

DynamicValue do_model_release(std::uint32_t scene, std::uint32_t model_id) {
    Scene scene_value = scene_or_throw(scene);
    check(scene_value.release_model(model_or_throw(model_id)), "release_model");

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

    // The embedded Python host drains editor signals through this host service callback,
    // keeping the mailbox itself out of engine code.
    Corona::Host::set_signal_callbacks(
        Corona::Host::SignalCallbacks{&take_host_signal, &settle_host_signal});

    // ---- engine ---------------------------------------------------------------
    add_typed("engine.info", {}, &do_engine_info);
    add_typed("engine.exit", {}, &do_engine_exit);
    add_typed("engine.flush", {}, &do_engine_flush);
    add_typed("texture.import", {param<std::string>("path")}, &do_texture_import);

    // ---- editor signals -------------------------------------------------------
    add_typed("editor.signal",
              {param<std::string>("name", ""), param<std::string>("payload", "")},
              &do_editor_signal);
    add_typed("editor.results", {}, &do_editor_results);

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

}  // namespace Corona::Host::Bridge



