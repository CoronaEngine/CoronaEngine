// ============================================================================
// SDK 力学组件接线回归（P0）
//
// 不依赖模型导入或 GPU：证明 `ActorDesc::mechanics` 真的会创建一个
// MechanicsDevice，并通过 profile 挂到 actor 上；参数映射、实体生命周期和
// 已发布的力学快照都走通。
// ============================================================================
#include <corona/sdk/corona_sdk.h>

#include <corona/ecs/access.h>
#include <corona/ecs/structural_commands.h>
#include <corona/shared_data_hub.h>
#include <corona/systems/mechanics/mechanics_commands.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

/// Profiles carrying a body. The SDK does not expose the handle; the profile is the link the
/// rest of the engine reads.
std::vector<Corona::EntityId> body_profiles() {
    std::vector<Corona::EntityId> result;
    for (const auto entity : Corona::Ecs::view<Corona::ProfileDevice>()) {
        const auto handle = Corona::Ecs::to_handle(entity);
        const auto* profile = Corona::find_profile(handle);
        if (profile != nullptr && profile->mechanics_handle != 0) {
            result.push_back(handle);
        }
    }
    return result;
}

Corona::Sdk::ActorDesc actor_with_body(const char* name, Corona::Sdk::BodyType type) {
    Corona::Sdk::ActorDesc desc{};
    corona_actor_desc_default(&desc);
    desc.name = name;
    desc.guid = std::string{"guid-"} + name;
    Corona::Sdk::MechanicsDesc body{};
    corona_mechanics_desc_default(&body);
    body.body = type;
    desc.mechanics = body;
    return desc;
}

}  // namespace

int main() {
    using namespace Corona::Sdk;

    const Status engine_status = Engine::instance().initialize();
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    Engine& engine = Engine::instance();

    auto scene_result = engine.create_scene();
    CHECK(static_cast<bool>(scene_result));
    if (!scene_result) return 1;
    Scene scene = std::move(scene_result).value();

    // ---- dynamic body: parameters map one-to-one ------------------------------------
    ActorDesc desc = actor_with_body("body", BodyType::Dynamic);
    desc.mechanics->mass = 2.5f;
    desc.mechanics->restitution = 0.3f;
    desc.mechanics->damping = 0.9f;
    desc.mechanics->lock_linear[0] = true;
    desc.mechanics->lock_angular[1] = true;

    // Creating one actor must be a single bundled structural request, not one per component.
    auto& structural = Corona::Ecs::StructuralCommandChannel::instance();
    const auto requested_before = structural.stats().requested;

    auto actor_result = scene.create_actor(desc);
    CHECK(static_cast<bool>(actor_result));
    if (!actor_result) return 1;
    Actor actor = std::move(actor_result).value();

    const auto requested_after = structural.stats().requested;
    CHECK(requested_after - requested_before == 1);

    engine.tick(0.0);
    engine.tick(0.0);
    engine.tick(0.0);
    engine.tick(0.0);

    const auto profiles = body_profiles();
    CHECK(profiles.size() == 1);
    if (profiles.size() != 1) return 1;

    const auto* profile = Corona::find_profile(profiles.front());
    CHECK(profile != nullptr);
    if (profile == nullptr) return 1;
    const Corona::EntityId mechanics_handle = profile->mechanics_handle;

    const auto* mechanics = Corona::find_mechanics(mechanics_handle);
    CHECK(mechanics != nullptr);
    if (mechanics != nullptr) {
        CHECK(mechanics->geometry_handle != 0);
        CHECK(mechanics->mass == 2.5f);
        CHECK(mechanics->restitution == 0.3f);
        CHECK(mechanics->damping == 0.9f);
        CHECK(mechanics->body_type == Corona::BodyType::Dynamic);
        CHECK(mechanics->linear_lock_mask == 0b001);
        CHECK(mechanics->angular_lock_mask == 0b010);
    }
    // The published snapshot is the read path external threads use.
    const auto row = Corona::mechanics_view(mechanics_handle);
    CHECK(row.has_value());
    if (row) CHECK(row->mass == 2.5f);

    // ---- runtime parameters go through MechanicsUpdateCommand ------------------------
    MechanicsState runtime = actor.mechanics();
    CHECK(actor.has_body());
    CHECK(runtime.body == BodyType::Dynamic);
    CHECK(runtime.mass == 2.5f);
    CHECK(runtime.restitution == 0.3f);
    CHECK(runtime.damping == 0.9f);
    CHECK(runtime.lock_linear[0] && !runtime.lock_linear[1]);
    CHECK(!runtime.lock_angular[0] && runtime.lock_angular[1]);

    MechanicsState updated = runtime;
    updated.mass = 4.25f;
    updated.restitution = 0.1f;
    updated.damping = 0.5f;
    updated.body = BodyType::Kinematic;
    updated.lock_linear[0] = false;
    updated.lock_linear[2] = true;
    CHECK(actor.set_mechanics(updated) == Status::Ok);
    engine.tick(0.0);
    engine.tick(0.0);
    const auto read_back = actor.mechanics();
    CHECK(read_back.body == BodyType::Kinematic);
    CHECK(read_back.mass == 4.25f);
    CHECK(read_back.restitution == 0.1f);
    CHECK(read_back.damping == 0.5f);
    CHECK(!read_back.lock_linear[0] && read_back.lock_linear[2]);

    // ---- foot plant and character movement ------------------------------------------
    // No active camera yet: movement must report NotFound instead of queueing silently.
    MoveInput move{};
    move.velocity = ktm::fvec3{1.0f, 0.0f, 0.0f};
    move.dt = 1.0f / 60.0f;
    CHECK(actor.move(move) == Status::NotFound);
    CHECK(actor.move_state().valid == false);

    // FootPlant validates its arguments before touching the model.
    CHECK(actor.set_foot_plant("", 3, 0.88f, 0.8f) == Status::InvalidArgument);
    CHECK(actor.set_foot_plant("foot", 1, 0.88f, 0.8f) == Status::InvalidArgument);
    CHECK(actor.set_foot_plant("foot", 3, 1.5f, 0.8f) == Status::InvalidArgument);
    CHECK(actor.set_foot_plant("foot", 3, 0.88f, -1.0f) == Status::InvalidArgument);
    // The test actor has no skinned model, so both edits report NotReady.
    CHECK(actor.set_foot_plant("foot", 3, 0.88f, 0.8f) == Status::NotReady);
    CHECK(actor.clear_foot_plant("foot") == Status::NotReady);

    CameraDesc camera_desc{};
    corona_camera_desc_default(&camera_desc);
    camera_desc.pose.position = ktm::fvec3{0.0f, 0.0f, -5.0f};
    auto camera_result = scene.create_camera(camera_desc);
    CHECK(static_cast<bool>(camera_result));
    if (camera_result) {
        Camera camera = std::move(camera_result).value();
        CHECK(scene.set_active_camera(camera) == Status::Ok);
        engine.tick(0.0);
        engine.tick(0.0);

        CHECK(actor.move(move) == Status::Ok);
        for (int i = 0; i < 6; ++i) engine.tick(1.0 / 60.0);
        const auto movement = actor.move_state();
        CHECK(movement.valid == false);  // unresolved geometry is unavailable, not a crash
        CHECK(movement.status == Status::NotReady);
        CHECK(scene.destroy_camera(std::move(camera)) == Status::Ok);
    }

    // ---- body_type mapping ----------------------------------------------------------
    struct Case {
        BodyType sdk;
        Corona::BodyType engine;
    };
    for (const auto& [sdk_type, engine_type] :
         {Case{BodyType::Static, Corona::BodyType::Static},
          Case{BodyType::Phantom, Corona::BodyType::Phantom},
          Case{BodyType::Kinematic, Corona::BodyType::Kinematic}}) {
        const char* name = engine_type == Corona::BodyType::Static    ? "static"
                           : engine_type == Corona::BodyType::Phantom ? "phantom"
                                                                      : "kinematic";
        auto extra = scene.create_actor(actor_with_body(name, sdk_type));
        CHECK(static_cast<bool>(extra));
        if (!extra) continue;
        engine.tick(0.0);
        engine.tick(0.0);

        const auto all = body_profiles();
        // The first actor's profile is still present; the new one must be the extra entry.
        CHECK(all.size() == 2);
        Corona::EntityId extra_profile = 0;
        for (const auto candidate : all) {
            const auto* entry = Corona::find_profile(candidate);
            if (entry != nullptr && entry->mechanics_handle != mechanics_handle) {
                extra_profile = candidate;
            }
        }
        CHECK(extra_profile != 0);
        const auto* found_profile = Corona::find_profile(extra_profile);
        CHECK(found_profile != nullptr);
        if (found_profile != nullptr) {
            const auto* body = Corona::find_mechanics(found_profile->mechanics_handle);
            CHECK(body != nullptr);
            if (body != nullptr) CHECK(body->body_type == engine_type);
        }
        CHECK(scene.destroy_actor(std::move(extra).value()) == Status::Ok);
        engine.tick(0.0);
        engine.tick(0.0);
    }

    // ---- destroying the actor destroys its body -------------------------------------
    CHECK(scene.destroy_actor(actor) == Status::Ok);
    engine.tick(0.0);
    engine.tick(0.0);
    engine.tick(0.0);
    CHECK(body_profiles().empty());
    CHECK(Corona::find_mechanics(mechanics_handle) == nullptr);

    // ---- an actor without a body reports defaults and rejects the setter -------------
    ActorDesc plain{};
    corona_actor_desc_default(&plain);
    plain.name = "no-body";
    auto plain_result = scene.create_actor(plain);
    CHECK(static_cast<bool>(plain_result));
    if (plain_result) {
        Actor no_body = std::move(plain_result).value();
        MechanicsState state{};
        CHECK(!no_body.has_body());
        CHECK(no_body.set_mechanics(state) == Status::NotFound);
        const auto defaults = no_body.mechanics();
        CHECK(defaults.body == BodyType::Dynamic);
        CHECK(defaults.mass == 1.0f);
        CHECK(scene.destroy_actor(no_body) == Status::Ok);
        engine.tick(0.0);
        engine.tick(0.0);
    }

    if (g_failures == 0) std::printf("SdkMechanicsTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}
