#include <services/reflection/reflection.h>
#include <host/host_dynamic.h>
#include "sdk_json.h"
#include <host/scene_bridge/scene_bridge.h>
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
using Corona::Sdk::Bridge::Json;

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

Json json_of(const Value& value) {
    const auto* text = value.get_if<Json>();
    if (text == nullptr) {
        throw std::runtime_error("expected json result");
    }
    return *text;
}

std::uint32_t id_of(const Value& value) { return static_cast<std::uint32_t>(value.get<std::int64_t>()); }

bool throws(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace Corona::Sdk;

    test_numeric_arguments();
    auto& registry = runtime_registry();
    auto host = Corona::Host::register_host_dynamic_functions(registry);
    const auto ping = registry.find_function("ping");
    const auto string_type = registry.find_type("string");
    check(host.ok() && ping && ping->params.size() == 1 && string_type &&
              ping->params[0].name == "message" && ping->params[0].type == string_type->id &&
              ping->return_type == string_type->id,
          "production ping signature");

    Registration conflict;
    conflict.function("model.release", +[] {});
    auto existing = registry.commit(std::move(conflict));
    check(existing.ok() && !Bridge::register_scene_bridge(registry), "reject duplicate name");
    check(!registry.find_function("engine.info") && registry.find_function("model.release"),
          "failed registration leaves existing entries intact");
    existing.reset();
    check(Bridge::register_scene_bridge(registry), "register scene functions");
    check(!Bridge::register_scene_bridge(), "reject second scene owner");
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
    const auto sound = registry.find_type("SoundDesc", {Access::Api});
    check(sound && sound->fields.size() == 3 && sound->fields[0].name == "path" &&
              sound->fields[1].name == "volume" && sound->fields[2].name == "loop",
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
    const auto invalid = registry.invoke("scene.info", {std::int64_t{-1}}, {Access::Api});
    check(invalid.code() == ErrorCode::Exception && invalid.error() == "id is out of range",
          "out-of-range scene ID preserves the script runtime error");
    const auto camera = registry.find_function("camera.create", CallContext{Access::Api});
    check(camera && camera->metadata.contains("js.async") && camera->metadata.at("js.async").get<bool>(),
          "camera creation opts into asynchronous JavaScript dispatch");
    check(camera && camera->params.size() == 2 && camera->params[0].name == "scene" &&
              camera->params[1].name == "desc" && camera->params[1].default_value &&
              camera->params[1].default_value->get<Json>() == Json::object(),
          "script-visible camera signature preserves descriptor default");

    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemsScene;
    desc.tick_rate = 60;
    if (Engine::instance().initialize(desc) != Status::Ok) {
        std::fprintf(stderr, "FAIL: engine initialize\n");
        return 1;
    }

    // engine.info
    {
        const Json info = json_of(call("engine.info"));
        check(info["version"] == "0.5.0", "engine.info version");
        check(info["initialized"] == true, "engine.info initialized");
    }

    // scene.create / list / info
    const std::uint32_t scene = id_of(call("scene.create", {std::string{"main"}}));
    {
        const Json list = json_of(call("scene.list"));
        check(list.size() == 1, "scene.list has one entry");
        check(list[0]["name"] == "main", "scene.list name");
        check(list[0]["id"].get<std::uint32_t>() == scene, "scene.list id matches");
    }
    {
        const Json info = json_of(call("scene.info", {std::int64_t{scene}}));
        check(info["name"] == "main", "scene.info name");
        check(info["enabled"] == true, "scene.info enabled");
        check(info["actors"] == 0, "scene.info actors");
        check(info["assets"]["ready"] == 0, "scene.info assets");
    }

    // 结构命令要等 DAG 结算，查询前推进几帧。
    auto settle = [] { for (int i = 0; i < 4; ++i) Engine::instance().tick(1.0 / 60.0); };

    {
        // Authored lighting and scalar settings travel in one environment update.
        auto set_environment = [&](const Json& desc) {
            call("scene.set_environment", {std::int64_t{scene}, desc});
        };
        Json desc = Json::parse(R"({
            "sun_intensity":0, "sky_intensity":0,
            "authored_lighting":{
                "directionals":[{"direction":[0,-1,0],"color":[10,10,10]}],
                "environments":[{"color":[0.3,0.3,0.3],"projection":"latlong",
                    "matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]}]
            }
        })");
        set_environment(desc);
        settle();
        const auto before = json_of(call("scene.environment", {std::int64_t{scene}}));
        check(before["sun_intensity"] == 0 && before["sky_intensity"] == 0,
              "scene.set_environment applies imported light settings");
        desc["sun_intensity"] = 91;
        auto& lighting = desc["authored_lighting"];
        lighting["directionals"][0]["direction"] = {0, 0, 0};
        check(throws([&] { set_environment(desc); }), "rejects a zero light direction");
        lighting["directionals"] = Json::array();
        auto& layer = lighting["environments"][0];
        layer["color"] = Json{{"kind", "image"}, {"path", "relative.pfm"}};
        check(throws([&] { set_environment(desc); }), "rejects relative environment paths");
        layer["color"] = 0.3;
        layer["matrix"] = {1, 0, 0};
        check(throws([&] { set_environment(desc); }), "rejects incomplete environment transforms");
        layer["matrix"] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
        check(throws([&] { set_environment(desc); }), "rejects singular environment transforms");
        settle();
        check(json_of(call("scene.environment", {std::int64_t{scene}})) == before,
              "invalid lighting leaves the previous environment intact");
        set_environment(Json::parse(R"({"authored_lighting":{"directionals":[],"environments":[]}})"));
        settle();
    }

    const std::uint32_t actor = id_of(call(
        "actor.create", {std::int64_t{scene},
                         Json::parse(R"({"name":"box","transform":{"position":[1,2,3]},"visible":true})")}));
    settle();
    {
        const Json info = json_of(call("actor.info", {std::int64_t{scene}, std::int64_t{actor}}));
        check(info["name"] == "box", "actor.info name");
        check(info["transform"]["position"][1] == 2.0, "actor.info transform");
        check(info["visible"] == true, "actor.info visible");
        check(info["asset"] == "ready", "actor.info asset (no model)");
    }
    {
        settle();
        call("actor.set_transform",
             {std::int64_t{scene}, std::int64_t{actor},
              Json::parse(R"({"position":[4,5,6]})")});
        const Json transform = json_of(
            call("actor.transform", {std::int64_t{scene}, std::int64_t{actor}}));
        check(transform["position"][0] == 4.0, "actor.set_transform reflected");
    }
    {
        // A source matrix includes translation and can contain shear, not just TRS.
        const Actor box = Engine::instance().scenes().front().actors().front();
        const bool accepted = !throws([&] {
            call("actor.set_matrix",
                 {std::int64_t{scene}, std::int64_t{actor},
                  Json::parse("[0,2,0,0, -3,0,0,0, 0.5,0,1,0, 7,8,9,1]")});
        });
        check(accepted, "actor.set_matrix accepts a column-major affine transform");
        check(box.transform().position.x == 7.f, "pending matrix retains translation");
        settle();
        const auto matrix = box.matrix();
        check(matrix[0][1] == 2.f && matrix[1][0] == -3.f && matrix[2][0] == 0.5f,
              "matrix preserves rotation, scale and shear");
        check(matrix[3][0] == 7.f && matrix[3][1] == 8.f && matrix[3][2] == 9.f,
              "applied matrix retains translation");
        check(throws([&] {
                  call("actor.set_matrix", {std::int64_t{scene}, std::int64_t{actor},
                                            Json::parse("[1,2,3]")});
              }), "actor.set_matrix rejects a truncated matrix");
        check(throws([&] {
                  call("actor.set_matrix", {std::int64_t{scene}, std::int64_t{actor},
                        Json::parse("[1,0,0,1, 0,1,0,0, 0,0,1,0, 0,0,0,1]")});
              }), "actor.set_matrix rejects projective transforms");
    }
    {
        call("actor.set_visible", {std::int64_t{scene}, std::int64_t{actor}, false});
        const Json info = json_of(call("actor.info", {std::int64_t{scene}, std::int64_t{actor}}));
        check(info["visible"] == false, "actor.set_visible reflected");
    }
    {
        const Json bounds = json_of(call("actor.bounds", {std::int64_t{scene}, std::int64_t{actor}}));
        check(bounds.contains("min") && bounds.contains("max"), "actor.bounds shape");
    }
    {
        const Json assets = json_of(call("scene.assets", {std::int64_t{scene}}));
        check(assets["ready"].get<std::uint32_t>() >= 1, "scene.assets counts the actor");
    }
    {
        // Audio surface: count works without an audio device; a missing file is a hard error.
        const auto count = call("scene.sound_count", {std::int64_t{scene}}).get<std::int64_t>();
        check(count == 0, "scene.sound_count starts at zero");
        check(throws([&] {
                  (void)call("scene.play_sound",
                             {std::int64_t{scene},
                              Json::parse(R"({"path":"definitely-not-audio.wav"})")});
              }),
              "scene.play_sound fails for a missing file");
        check(throws([&] {
                  (void)call("scene.stop_sound", {std::int64_t{scene}, std::int64_t{0}});
              }),
              "scene.stop_sound rejects an unknown id");
    }
    {
        // 动画命令：无动画的 actor 仍返回完整 JSON；控制命令在片段就绪前报告错误。
        const Json state =
            json_of(call("actor.animation_state", {std::int64_t{scene}, std::int64_t{actor}}));
        check(state.contains("clips") && state["clips"].is_array(),
              "actor.animation_state has clips");
        check(state["clips"].empty(), "actor.animation_state empty without a model");
        check(state.contains("load_status"), "actor.animation_state has load_status");
        check(throws([&] {
                  (void)call("actor.play_animation",
                             {std::int64_t{scene}, std::int64_t{actor}, std::string{"walk"}});
              }),
              "actor.play_animation reports NotReady before clips load");
        check(throws([&] {
                  (void)call("actor.pause_animation",
                             {std::int64_t{scene}, std::int64_t{actor}, true});
              }),
              "actor.pause_animation reports NotReady before clips load");
    }
    {
        // 力学参数：无刚体的 actor 返回默认值，set 报 NotFound；有刚体的 actor 可运行期修改。
        const Json defaults = json_of(
            call("actor.mechanics", {std::int64_t{scene}, std::int64_t{actor}}));
        check(defaults["body"] == "dynamic", "actor.mechanics defaults to dynamic");
        check(defaults["mass"] == 1.0, "actor.mechanics default mass");
        check(throws([&] {
                  (void)call("actor.set_mechanics",
                             {std::int64_t{scene}, std::int64_t{actor},
                              Json::parse(R"({"body":"dynamic","mass":2})")});
              }),
              "actor.set_mechanics rejects an actor without a body");

        const std::uint32_t body_actor = id_of(call(
            "actor.create",
            {std::int64_t{scene},
             Json::parse(R"({"name":"body","mechanics":{"body":"dynamic","mass":2}})")}));
        settle();
        call("actor.set_mechanics",
             {std::int64_t{scene}, std::int64_t{body_actor},
              Json::parse(R"({"body":"kinematic","mass":3,"restitution":0.2,"damping":0.5,"lock_linear":[false,true,false],"lock_angular":[true,false,false]})")});
        settle();
        const Json updated = json_of(
            call("actor.mechanics", {std::int64_t{scene}, std::int64_t{body_actor}}));
        check(updated["body"] == "kinematic", "actor.set_mechanics updates body type");
        check(updated["mass"] == 3.0, "actor.set_mechanics updates mass");
        check(updated["lock_linear"][1] == true, "actor.set_mechanics updates linear lock");
        call("actor.destroy", {std::int64_t{scene}, std::int64_t{body_actor}});
        settle();
    }
    {
        // 角色控制/IK：没有活动相机与蒙皮模型时必须给出明确错误，而不是静默排队。
        const Json movement = json_of(
            call("actor.move_state", {std::int64_t{scene}, std::int64_t{actor}}));
        check(movement["valid"] == false, "actor.move_state starts invalid");
        check(throws([&] {
                  (void)call("actor.move",
                             {std::int64_t{scene}, std::int64_t{actor},
                              Json::parse(R"({"velocity":[1,0,0]})")});
              }),
              "actor.move requires an active camera");
        check(throws([&] {
                  (void)call("actor.set_foot_plant",
                             {std::int64_t{scene}, std::int64_t{actor},
                              std::string{""}});
              }),
              "actor.set_foot_plant rejects an empty bone");
        check(throws([&] {
                  (void)call("actor.clear_foot_plant",
                             {std::int64_t{scene}, std::int64_t{actor},
                              std::string{"foot"}});
              }),
              "actor.clear_foot_plant rejects an actor without a skinned model");
    }

    // 模型复用：import_model 得到的桥接 id 必须回译成引擎 ModelId，否则 actor.create 会
    // 抛 NotReady（曾经的闪退根因）。
    if (argc > 1) {
        const std::uint32_t model = id_of(call(
            "model.import", {std::int64_t{scene}, std::string{argv[1]}}));
        std::string state;
        for (int frame = 0; frame < 900; ++frame) {
            state = json_of(call("model.state", {std::int64_t{scene}, std::int64_t{model}}))
                        .get<std::string>();
            if (state == "ready" || state == "failed") break;
            Engine::instance().tick(1.0 / 120.0);
        }
        check(state == "ready", "model import reaches ready");

        const std::string desc =
            R"({"name":"reuse","geometry":{"model_id":)" + std::to_string(model) + "}}";
        const bool created = !throws([&] {
            (void)call("actor.create", {std::int64_t{scene}, Json::parse(desc)});
        });
        check(created, "actor.create accepts the bridge model id");

        check(throws([&] {
                  (void)call("actor.create",
                             {std::int64_t{scene},
                              Json::parse(R"({"name":"bad","geometry":{"model_id":99999}})")});
              }),
              "unknown bridge model id raises instead of crashing");
    }
    {
        // 相机渲染设置：默认 ReSTIR + RELAX，写入经 camera 命令队列，读取走快照。
        const std::uint32_t vision_camera =
            id_of(call("camera.create", {std::int64_t{scene}}));
        settle();
        const Json defaults =
            json_of(call("camera.vision", {std::int64_t{scene}, std::int64_t{vision_camera}}));
        check(defaults["render_mode"] == "restir" && defaults["denoiser"] == "relax" &&
                  defaults["denoise"] == true, "camera.vision defaults to ReSTIR with RELAX enabled");
        call("camera.set_vision",
             {std::int64_t{scene}, std::int64_t{vision_camera},
              Json::parse(R"({"accumulation":true,"restir_settings":{"indirect":{"spatial":{"sample_num":4}}},"reblur_settings":{"max_history":63}})")});
        call("camera.set_vision",
             {std::int64_t{scene}, std::int64_t{vision_camera},
              Json::parse(R"({"render_mode":"path_tracing","denoiser":"reblur","denoise":true})")});
        settle();
        const Json updated =
            json_of(call("camera.vision", {std::int64_t{scene}, std::int64_t{vision_camera}}));
        check(updated["render_mode"] == "path_tracing", "camera.set_vision updates mode");
        check(updated["denoiser"] == "reblur", "camera.set_vision updates denoiser");
        check(updated["denoise"] == true, "camera.set_vision updates denoise");
        const auto restir = Json::parse(Corona::API::get_requested_vision_restir_settings());
        const auto reblur = Json::parse(Corona::API::get_requested_vision_reblur_settings());
        check(restir == Json::parse(R"({"indirect":{"spatial":{"sample_num":4}}})"),
              "camera.set_vision forwards GI sampling and preserves it across mode changes");
        check(reblur == Json{{"max_history", 63}}, "camera.set_vision forwards REBLUR history");
        const auto parameters =
            json_of(call("camera.vision_parameters", {std::int64_t{scene}, std::int64_t{vision_camera}}));
        check(parameters["accumulation"] == true, "mode changes keep the camera accumulation request");
        check(parameters["reblur_settings"] == reblur &&
              parameters["restir_settings"]["indirect"]["spatial"]["sample_num"] == 4,
              "camera.vision_parameters reads back both per-camera overrides");
        const auto set_switch = [&](const char* key, bool enabled) {
            call("camera.set_vision", {std::int64_t{scene}, std::int64_t{vision_camera}, Json{{key, enabled}}});
        };
        const auto check_switches = [&](bool sr, bool fg) {
            const auto state =
                json_of(call("camera.vision_parameters", {std::int64_t{scene}, std::int64_t{vision_camera}}));
            check(state["super_resolution"] == sr && state["frame_generation"] == fg &&
                  state["accumulation"] == true && state["restir_settings"] == restir,
                  "independent display switches preserve accumulation and sampling");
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
        check(throws([&] {
                  call("camera.set_vision", {std::int64_t{scene}, std::int64_t{vision_camera},
                        Json::parse(R"({"restir_settings":{"indirect":{"spatial":{"sample_num":0}}}})")});
              }), "camera.set_vision rejects invalid GI settings");
        call("camera.set_vision", {std::int64_t{scene}, std::int64_t{vision_camera},
                                  Json::parse(R"({"reblur_settings":{},"accumulation":false})")});
        check(json_of(call("camera.vision_parameters", {std::int64_t{scene}, std::int64_t{vision_camera}}))["accumulation"] == false,
              "camera.vision_parameters reports pending accumulation changes");
        settle();
        check(Json::parse(Corona::API::get_requested_vision_reblur_settings()) == Json::object(),
              "an empty object restores the default REBLUR settings");
        check(Json::parse(Corona::API::get_requested_vision_restir_settings()) == restir,
              "resetting REBLUR keeps the GI settings");
        call("camera.destroy", {std::int64_t{scene}, std::int64_t{vision_camera}});
        settle();
    }

    // 错误路径
    check(throws([] { (void)call("scene.info", {std::int64_t{9999}}); }), "unknown scene throws");
    check(throws([&] {
              (void)call("actor.create", {std::int64_t{scene}, Json::parse(R"({"name":5})")});
          }),
          "wrong-typed field throws");
    check(throws([] {
              (void)call("model.state", {std::int64_t{1}, std::int64_t{2}});
          }),
          "unknown model throws");

    {
        // 截图：参数/未知句柄同步报错；真实捕获需要渲染管线，测试只覆盖入口形状。
        check(throws([&] {
                  (void)call("scene.request_screenshot",
                             {std::int64_t{scene}, Json::parse(R"({"path":""})")});
              }),
              "scene.request_screenshot rejects an empty path");
        check(throws([&] {
                  (void)call("scene.screenshot_state",
                             {std::int64_t{scene}, std::int64_t{0}});
              }),
              "scene.screenshot_state rejects an unknown id");
    }

    // 销毁
    call("actor.destroy", {std::int64_t{scene}, std::int64_t{actor}});
    check(throws([&] {
              (void)call("actor.info", {std::int64_t{scene}, std::int64_t{actor}});
          }),
          "destroyed actor is unknown");
    call("scene.destroy", {std::int64_t{scene}});
    check(json_of(call("scene.list")).empty(), "scene.destroy removes it");

    Corona::Sdk::Bridge::unregister_scene_bridge();
    check(!registry.find_function("scene.create") && call("ping", {"hi"}).get<std::string>() == "pong: hi",
          "uninstall removes only scene functions");
    {
        Registry temporary;
        check(Bridge::register_scene_bridge(temporary), "temporary context owns scene registrations");
    }
    check(Bridge::register_scene_bridge(), "reinstall after registry destruction");
    Bridge::unregister_scene_bridge();
    host.reset();
    check(registry.names().empty(), "uninstall clears the registry");

    Engine::instance().shutdown();
    if (g_failures == 0) {
        std::printf("SdkBridgeDispatchTests: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}
