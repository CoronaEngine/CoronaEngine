#include <corona/sdk/corona_sdk.h>

#include <cstdio>

namespace {

int g_failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

}  // namespace

int main() {
    using namespace Corona::Sdk;

    const Status engine_status = Engine::instance().initialize();
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    Engine& engine = Engine::instance();

    // An empty scene is valid but holds nothing.
    SceneDesc scene_desc{};
    corona_scene_desc_default(&scene_desc);
    scene_desc.name = "main";
    auto scene_result = engine.create_scene(scene_desc);
    CHECK(static_cast<bool>(scene_result));
    if (!scene_result) return 1;
    Scene scene = std::move(scene_result).value();
    CHECK(static_cast<bool>(scene));
    CHECK(scene.name() == "main");

    // Renaming is SDK-side metadata: it takes effect immediately and bumps the revision.
    CHECK(scene.set_name("renamed") == Status::Ok);
    CHECK(scene.name() == "renamed");
    CHECK(scene.actor_count() == 0);

    // Create one actor; the proxy is valid immediately, the entity settles on the next tick.
    ActorDesc actor_desc{};
    corona_actor_desc_default(&actor_desc);
    actor_desc.name = "cube";
    actor_desc.guid = "guid-cube";
    actor_desc.transform.position = ktm::fvec3{1.0f, 2.0f, 3.0f};

    auto actor_result = scene.create_actor(actor_desc);
    CHECK(static_cast<bool>(actor_result));
    if (!actor_result) return 1;
    Actor actor = std::move(actor_result).value();
    CHECK(static_cast<bool>(actor));
    CHECK(actor.name() == "cube");
    CHECK(actor.set_name("crate") == Status::Ok);
    CHECK(actor.name() == "crate");
    CHECK(actor.guid() == "guid-cube");

    engine.tick(0.0);
    engine.tick(0.0);

    CHECK(scene.actor_count() == 1);
    // Answer from the published snapshot, never from the live registry: the caller thread does
    // not own it. An actor with no model is Ready once Geometry has published.
    CHECK(actor.asset_state() == AssetState::Ready);

    // Scene flags are readable straight after the write and stay after a tick.
    CHECK(scene.enabled());
    CHECK(scene.set_enabled(false) == Status::Ok);
    CHECK(!scene.enabled());
    CHECK(scene.set_simulation_enabled(true) == Status::Ok);
    CHECK(scene.simulation_enabled());
    engine.tick(0.0);
    CHECK(!scene.enabled());
    CHECK(scene.simulation_enabled());
    CHECK(scene.revision() >= 2);

    const auto by_guid = scene.actor_by_guid("guid-cube");
    CHECK(static_cast<bool>(by_guid));
    CHECK(by_guid.id().bits == actor.id().bits);

    const auto listed = scene.actors();
    CHECK(listed.size() == 1);
    CHECK(static_cast<bool>(listed.front()));

    // A transform write is one value, and it reads back after the tick that lands it.
    Transform moved = actor.transform();
    moved.position = ktm::fvec3{4.0f, 5.0f, 6.0f};
    CHECK(actor.set_transform(moved) == Status::Ok);
    engine.tick(0.0);
    const auto read_back = actor.transform();
    CHECK(read_back.position.x == 4.0f);
    CHECK(read_back.position.z == 6.0f);

    // Visibility is a render switch on the actor, not a material property.
    CHECK(actor.visible());
    CHECK(actor.set_visible(false) == Status::Ok);
    engine.tick(0.0);
    CHECK(!actor.visible());

    // Destruction invalidates every proxy that pointed at the actor.
    CHECK(scene.destroy_actor(actor) == Status::Ok);
    engine.tick(0.0);
    CHECK(!static_cast<bool>(actor));
    CHECK(scene.actor_count() == 0);
    CHECK(!static_cast<bool>(scene.actor_by_guid("guid-cube")));
    CHECK(scene.destroy_actor(actor) == Status::StaleHandle);

    // Scenes are owned by the engine.
    CHECK(engine.scenes().size() == 1);
    CHECK(engine.destroy_scene(scene) == Status::Ok);
    CHECK(engine.scenes().empty());
    CHECK(!static_cast<bool>(scene));

    if (g_failures == 0) std::printf("SdkSceneTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}