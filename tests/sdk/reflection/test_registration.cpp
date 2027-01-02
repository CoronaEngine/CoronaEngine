#include <reflection/core/reflection.h>
#include "../../reflection_ping.h"
#include <reflection/scene/objects.h>
#include <nlohmann/json.hpp>
#include <reflection/scene/registration.h>
#include <CoronaEngine.h>
#include <systems/optics/vision_settings.h>

#include <cstdio>
#include <functional>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

using namespace Corona::Reflection;
using Json = Corona::Reflection::Data;

Value call(const std::string& name, Arguments args = {}) {
    const auto result = runtime_registry().invoke(name, args, CallContext{Access::Api});
    if (!result.ok()) {
        throw std::runtime_error(result.error());
    }
    return result.value();
}

void test_numeric_arguments() {
    Registration batch{Access::Api};
    batch.function("test.integer", +[](std::int64_t n) { return n; }).param("n");
    batch.function("test.id", +[](std::uint32_t id) { return id; }).param("id");
    auto& registry = runtime_registry();
    auto owner = registry.commit(std::move(batch));
    check(owner.ok(), "register numeric argument tests");
    check(call("test.integer", {7.0}).get<std::int64_t>() == 7, "accept integral doubles");
    check(call("test.integer", {std::int64_t{7}}).get<std::int64_t>() == 7, "accept integers");
    const CallContext script{Access::Api};
    for (double bad : {7.5, -0.25, std::numeric_limits<double>::quiet_NaN(),
                       std::numeric_limits<double>::infinity(), 0x1p63}) {
        check(!registry.invoke("test.integer", {bad}, script).ok(), "reject invalid integers");
    }
    check(!registry.invoke("test.integer", {std::string{"7"}}, script).ok(), "reject numeric strings");
    check(call("test.id", {std::int64_t{0}}).get<std::uint32_t>() == 0, "accept zero id");
    check(call("test.id", {std::int64_t{7}}).get<std::uint32_t>() == 7, "accept integer id");
    check(call("test.id", {3.0}).get<std::uint32_t>() == 3, "accept integral double id");
    for (auto bad : {std::int64_t{-1}, std::int64_t{4294967296}}) {
        check(!registry.invoke("test.id", {bad}, script).ok(), "reject out-of-range ids");
    }
}

}  // namespace

int main(int argc, char** argv) try {
    using namespace Corona::Sdk;

    test_numeric_arguments();
    auto& registry = runtime_registry();
    auto host = Corona::Tests::register_ping(registry);
    const auto ping = registry.find_function("ping");
    const auto string_type = registry.find_type("string");
    check(host.ok() && ping && ping->params.size() == 1 && string_type &&
              ping->params[0].name == "message" && ping->params[0].type == string_type->id &&
              ping->return_type == string_type->id,
          "test ping signature");

    Registration conflict;
    conflict.function("engine.create_scene", +[] {});
    auto existing = registry.commit(std::move(conflict));
    check(existing.ok() && !SceneReflection::install(registry), "reject duplicate name");
    check(!registry.find_function("engine.state") && registry.find_function("engine.create_scene"),
          "failed registration leaves existing entries intact");
    existing.reset();
    check(SceneReflection::install(registry), "register scene functions");
    check(!SceneReflection::install(), "reject second scene owner");
    const auto texture_import = registry.find_function("texture.import", {Access::Api});
    const auto resource_id = registry.find_type("uint64", {Access::Api});
    check(texture_import && resource_id && texture_import->return_type == resource_id->id,
          "texture.import preserves unsigned material resource IDs");
    const auto rotation = registry.find_type("Rotation", {Access::Api});
    check(rotation && rotation->fields.size() == 3 && rotation->fields[1].name == "yaw",
          "inferred rotation keeps the SDK field names");
    if (rotation) {
        for (const auto& field : rotation->fields)
            check(field.metadata.at("unit").get<std::string>() == "radians", "rotation units");
    }
    const auto description = registry.find_type("ActorDesc", {Access::Api});
    check(description && description->fields.size() == 8 && description->fields[0].name == "name" &&
              description->fields[5].name == "mechanics" && description->fields[6].name == "materials",
          "PFR preserves actor descriptor order and skips the SDK header");
    const auto axis = registry.find_type("MechanicsDesc", {Access::Api});
    check(axis && axis->fields.size() == 6 && axis->fields[4].name == "lock_linear" &&
              axis->fields[5].name == "lock_angular", "fixed arrays stay grouped by axis");
    const auto sound_type = registry.find_type("SoundDesc", {Access::Api});
    check(sound_type && sound_type->fields.size() == 3 && sound_type->fields[0].name == "path" &&
              sound_type->fields[1].name == "volume" && sound_type->fields[2].name == "loop",
          "mapped sound descriptor excludes native header and source");
    const auto inspector = registry.find_type("Camera", {Access::Inspector});
    std::set<std::string> properties;
    bool degrees = false;
    if (inspector) {
        for (const auto& property : inspector->properties) {
            properties.insert(property.name);
            if (property.name == "fov")
                degrees = property.metadata.at("unit").get<std::string>() == "degrees";
            if (property.name == "active") check(!property.setter, "active is read only");
        }
    }
    check(inspector && inspector->methods.empty() && degrees &&
              properties == std::set<std::string>{"active", "pose", "view", "projection",
                                                   "vision", "position", "fov"},
          "editor sees camera properties and units but no destructive methods");
    const auto invalid = registry.invoke("scene.get", {std::int64_t{-1}}, {Access::Api});
    check(invalid.code() == ErrorCode::Exception && invalid.error() == "id is out of range",
          "out-of-range scene ID preserves the script runtime error");
    for (const auto* old : {"scene.create", "scene.list", "actor.create", "camera.create",
                            "actor.set_foot_plant", "model.import", "scene.stop_sound", "scene.sound_count"})
        check(!registry.find_function(old, {Access::Api}), "retired scene operation is not published");

    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemsScene;
    desc.tick_rate = 60;
    if (Engine::instance().initialize(desc) != Status::Ok) {
        std::fprintf(stderr, "FAIL: engine initialize\n");
        return 1;
    }

    using namespace Corona::Sdk::SceneReflection;
    auto settle = [] { for (int i = 0; i < 4; ++i) Engine::instance().tick(1.0 / 60.0); };
    const CallContext api{Access::Api};
    auto method = [&](const ObjectRef& ref, const char* name, Arguments args = {}) {
        auto result = registry.invoke(ref, name, args, api);
        if (!result.ok()) throw std::runtime_error(std::string(name) + ": " + result.error());
        return result.value();
    };
    auto get = [&](const ObjectRef& ref, const char* name) {
        auto result = registry.get(ref, name, api);
        if (!result.ok()) throw std::runtime_error(std::string(name) + ": " + result.error());
        return result.value();
    };
    check(call("engine.state").get<EngineState>().initialized, "initialized engine");
    const auto world = call("engine.create_scene", {"main"}).get<ObjectRef>();
    check(get(world, "name").get<std::string>() == "main" && get(world, "enabled").get<bool>(), "scene properties");
    check(get(world, "actor_count").get<uint64_t>() == 0, "new scene is empty");
    auto environment = get(world, "environment").get<EnvironmentDesc>();
    environment.sun_intensity = environment.sky_intensity = 0;
    auto lights = Json::parse(R"({"directionals":[{"direction":[0,-1,0],"color":[10,10,10]}],
      "environments":[{"color":[0.3,0.3,0.3],"projection":"latlong","matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]}]})");
    method(world, "apply_lighting", {environment, lights});
    settle();
    check(get(world, "has_authored_lighting").get<bool>(), "lighting installed");
    environment.sun_intensity = 91;
    auto reject = [&] {
        check(!registry.invoke(world, "apply_lighting", {environment, lights}, api).ok(), "invalid lighting rejected");
    };
    lights["directionals"][0]["direction"] = {0,0,0};
    reject();
    lights["directionals"] = Json::array();
    auto& layer = lights["environments"][0];
    layer["color"] = Json{{"kind", "image"}, {"path", "relative.pfm"}};
    reject();
    layer["color"] = 0.3;
    layer["matrix"] = {1,0,0};
    reject();
    layer["matrix"] = std::vector<int>(16);
    reject();
    settle();
    check(get(world, "environment").get<EnvironmentDesc>().sun_intensity == 0, "invalid updates are atomic");
    lights["environments"] = Json::array();
    method(world, "apply_lighting", {environment, lights});

    auto create = [&](const ActorDesc& desc) {
        return method(world, "create_actor", {"", "", desc}).get<ObjectRef>();
    };
    auto actor_desc = call("actor_desc").get<ActorDesc>();
    actor_desc.name = "box";
    actor_desc.transform.position = {1,2,3};
    const auto actor = create(actor_desc);
    settle();
    check(get(actor, "name").get<std::string>() == "box" && get(actor, "visible").get<bool>(), "actor properties");
    check(get(actor, "position").get<Vec3>().y == 2, "initial position");
    check(get(actor, "asset_state").get<AssetState>() == AssetState::Ready, "empty actor is ready");
    check(get(world, "assets").get<AssetSummary>().ready >= 1, "ready asset count");
    auto transform = get(actor, "transform").get<Transform>();
    transform.position = {4,5,6};
    check(registry.set(actor, "transform", transform, api).ok(), "write transform");
    settle();
    check(get(actor, "position").get<Vec3>().x == 4, "updated position");
    const Actor box = Engine::instance().scenes().front().actors().front();
    method(actor, "set_matrix", {std::vector<double>{0,2,0,0,-3,0,0,0,0.5,0,1,0,7,8,9,1}});
    check(box.transform().position.x == 7.f, "pending matrix retains translation");
    settle();
    const auto matrix = box.matrix();
    check(matrix[0][1] == 2 && matrix[1][0] == -3 && matrix[2][0] == 0.5f, "matrix preserves shear");
    check(matrix[3][0] == 7 && matrix[3][1] == 8 && matrix[3][2] == 9, "matrix retains translation");
    check(!registry.invoke(actor, "set_matrix", {std::vector<double>{1,2,3}}, api).ok(), "reject truncated matrix");
    check(!registry.invoke(actor, "set_matrix", {std::vector<double>{1,0,0,1,0,1,0,0,0,0,1,0,0,0,0,1}}, api).ok(),
          "reject projective matrix");
    check(registry.set(actor, "visible", false, api).ok() && !get(actor, "visible").get<bool>(), "hide actor");
    check(get(actor, "bounds").get_if<Aabb>() != nullptr, "typed bounds");
    check(get(world, "sound_count").get<uint64_t>() == 0, "no playing sounds");
    auto sound = call("sound_desc").get<SoundDesc>();
    sound.path = "missing.wav";
    check(!registry.invoke(world, "play_sound", {sound}, api).ok(), "missing sound");
    check(!registry.invoke(world, "stop_sound", {uint64_t{999}}, api).ok(), "unknown sound");
    check(get(actor, "animation").get<AnimationState>().clips.empty(), "empty clips");
    check(!registry.invoke(actor, "play_animation", {"idle"}, api).ok(), "no clips to play");
    check(!registry.invoke(actor, "pause_animation", {true}, api).ok(), "no clips to pause");
    auto mechanics = get(actor, "mechanics").get<MechanicsState>();
    check(mechanics.body == BodyType::Dynamic && mechanics.mass == 1, "mechanics defaults");
    check(!registry.set(actor, "mechanics", mechanics, api).ok(), "no body");
    auto body_desc = call("actor_desc").get<ActorDesc>();
    body_desc.mechanics = call("mechanics_desc").get<MechanicsDesc>();
    body_desc.mechanics->mass = 2;
    auto body = create(body_desc);
    settle();
    mechanics.body = BodyType::Kinematic;
    mechanics.mass = 3;
    mechanics.lock_linear[1] = true;
    check(registry.set(body, "mechanics", mechanics, api).ok(), "write mechanics");
    settle();
    auto updated = get(body, "mechanics").get<MechanicsState>();
    check(updated.body == BodyType::Kinematic && updated.mass == 3 && updated.lock_linear[1], "updated mechanics");
    method(body, "destroy");
    check(!get(actor, "move_state").get<MoveState>().valid, "initial move state");
    check(!registry.invoke(actor, "move", {MoveInput{}}, api).ok(), "no camera for movement");
    check(!registry.invoke(actor, "set_foot_plant", {""}, api).ok(), "empty bone");
    check(!registry.invoke(actor, "clear_foot_plant", {"foot"}, api).ok(), "no skinned model");
    if (argc > 1) {
        auto model = method(world, "import_model", {std::string(argv[1])}).get<ObjectRef>();
        for (int frame = 0; frame < 900; ++frame) {
            const auto state = get(model, "state").get<AssetState>();
            if (state == AssetState::Ready || state == AssetState::Failed) break;
            Engine::instance().tick(1.0 / 120.0);
        }
        check(get(model, "state").get<AssetState>() == AssetState::Ready, "model import");
        actor_desc.geometry = call("geometry_desc").get<GeometryDesc>();
        actor_desc.geometry->model_id = get(model, "id").get<uint32_t>();
        method(create(actor_desc), "destroy");
        actor_desc.geometry->model_id = 99999;
        check(!registry.invoke(world, "create_actor", {"", "", actor_desc}, api).ok(), "bad model");
    }
    auto camera = method(world, "create_camera").get<ObjectRef>();
    settle();
    auto settings = get(camera, "vision").get<VisionSettings>();
    check(settings.render_mode == "restir" && settings.denoiser == "relax" && settings.denoise,
          "default ReSTIR with RELAX enabled");
    auto overrides = Json::parse(R"({"accumulation":true,"restir_settings":{"indirect":{"resolution_divisor":2,"spatial":{"sample_num":4}}},"reblur_settings":{"max_history":63}})");
    method(camera, "apply_vision", {settings, overrides});
    settings.render_mode = "path_tracing";
    settings.denoiser = "reblur";
    settings.denoise = true;
    check(registry.set(camera, "vision", settings, api).ok(), "change vision mode");
    settle();
    auto vision = get(camera, "vision").get<VisionSettings>();
    check(vision.render_mode == "path_tracing" && vision.denoiser == "reblur" && vision.denoise, "vision settings");
    const auto restir = Json::parse(Corona::API::get_requested_vision_restir_settings());
    check(restir == overrides["restir_settings"], "preserve GI settings");
    check(Json::parse(Corona::API::get_requested_vision_reblur_settings()) == overrides["reblur_settings"], "REBLUR settings");
    const auto parameters = [&] { return method(camera, "vision_parameters").get<Json>(); };
    const auto check_switches = [&](bool sr, bool fg) {
        const auto state = parameters();
        check(state["super_resolution"] == sr && state["frame_generation"] == fg &&
              state["accumulation"] == true && state["restir_settings"] == restir &&
              state["reblur_settings"] == overrides["reblur_settings"], "independent vision switches");
    };
    const auto set_switch = [&](const char* key, bool enabled) {
        method(camera, "apply_vision", {settings, Json{{key, enabled}}});
    };
    check_switches(false, false);
    set_switch("frame_generation", true);
    check_switches(false, true);
    set_switch("super_resolution", true);
    settle();
    check_switches(true, true);
    set_switch("super_resolution", false);
    check_switches(false, true);
    set_switch("frame_generation", false);
    settle();
    check_switches(false, false);
    set_switch("super_resolution", true);
    settle();
    check_switches(true, false);
    set_switch("frame_generation", true);
    check_switches(true, true);
    check(!registry.invoke(camera, "apply_vision", {settings, Json{{"accumulation", 1}}}, api).ok(),
          "reject non-boolean vision switches");
    for (const auto& divisor : Json::array({0, 3, 1.5, true, "2"})) {
        auto invalid = overrides;
        invalid["restir_settings"]["indirect"]["resolution_divisor"] = divisor;
        check(!registry.invoke(camera, "apply_vision", {settings, invalid}, api).ok(), "invalid GI resolution divisor");
    }
    overrides["restir_settings"]["indirect"]["spatial"]["sample_num"] = 0;
    check(!registry.invoke(camera, "apply_vision", {settings, overrides}, api).ok(), "invalid GI settings");
    method(camera, "apply_vision", {settings, Json{{"reblur_settings", Json::object()}, {"accumulation", false}}});
    check(parameters()["accumulation"] == false, "pending accumulation change");
    settle();
    check(Json::parse(Corona::API::get_requested_vision_reblur_settings()).empty(), "reset REBLUR");
    check(Json::parse(Corona::API::get_requested_vision_restir_settings()) == restir, "keep GI settings");
    method(camera, "destroy");
    check(!registry.invoke("scene.get", {9999}, api).ok(), "unknown scene");
    check(!registry.invoke(world, "request_screenshot", {""}, api).ok(), "empty screenshot path");
    check(!registry.invoke(world, "screenshot_state", {uint64_t{0}}, api).ok(), "unknown screenshot");
    method(actor, "destroy");
    check(!registry.get(actor, "name", api).ok(), "expired actor");
    method(world, "destroy");
    check(call("engine.scenes").get<std::vector<std::weak_ptr<SceneEntry>>>().empty(), "no live scenes");

    Corona::Sdk::SceneReflection::uninstall();
    check(!registry.find_function("engine.create_scene") && call("ping", {"hi"}).get<std::string>() == "pong: hi",
          "uninstall removes only scene functions");
    {
        Registry temporary;
        check(SceneReflection::install(temporary), "temporary context owns scene registrations");
    }
    check(SceneReflection::install(), "reinstall after registry destruction");
    SceneReflection::uninstall();
    host.reset();
    check(registry.names().empty(), "uninstall clears the registry");

    Engine::instance().shutdown();
    if (g_failures == 0) {
        std::printf("SdkReflectionTests: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
} catch (const std::exception& error) {
    std::fprintf(stderr, "SDK reflection test failed: %s\n", error.what());
    Corona::Sdk::Engine::instance().shutdown();
    return 1;
}
