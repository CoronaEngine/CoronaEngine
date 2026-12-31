#include <CoronaEngine.h>
#include <scene_events.h>
#include <core/shared_data_hub.h>
#include <ecs/structural_commands.h>
#include <systems/geometry/scene_commands.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>
#include <stdexcept>

namespace {

int g_failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

// Sample only on the registry owner, after structural creates and deferred destroys.
std::atomic<std::size_t> bundle_components{0};
std::atomic<Corona::EntityId> actor_handle{0}, transform_handle{0};
std::atomic<bool> pause_owner{false}, owner_paused{false};

bool wait_for(auto ready) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!ready()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

void observe_bundles() {
    using namespace Corona;
    for (auto e : Ecs::view<ActorDevice>()) actor_handle = Ecs::to_handle(e);
    for (auto e : Ecs::view<ModelTransform>()) transform_handle = Ecs::to_handle(e);
    bundle_components = Ecs::view<ActorDevice>().size() + Ecs::view<ProfileDevice>().size() +
                        Ecs::view<GeometryDevice>().size() + Ecs::view<MechanicsDevice>().size() +
                        Ecs::view<OpticsDevice>().size() + Ecs::view<AcousticsDevice>().size() +
                        Ecs::view<ModelResource>().size() + Ecs::view<ModelTransform>().size() +
                        Ecs::view<Ecs::ActorTag>().size();
    if (pause_owner) {
        owner_paused = true;
        (void)wait_for([] { return !pause_owner; });
        owner_paused = false;
    }
}

void test_scene_subscriptions(Corona::Sdk::Engine& engine) {
    using namespace Corona::Sdk;
    auto created = engine.create_scene();
    CHECK(static_cast<bool>(created));
    if (!created) return;
    Scene scene = std::move(created).value();
    ActorDesc desc{};
    corona_actor_desc_default(&desc);
    auto result = scene.create_actor(desc);
    CHECK(static_cast<bool>(result));
    if (!result) {
        CHECK(engine.destroy_scene(scene) == Status::Ok);
        return;
    }
    auto actor = std::move(result).value();
    const auto host = std::this_thread::get_id();
    SceneSubscription first, cancelled, late;
    int first_calls = 0, later_calls = 0, deliveries = 0;
    first = subscribe_scene(scene, [&](const SceneChanges&) {
        ++first_calls;
        CHECK(std::this_thread::get_id() == host);
        first.reset();
        cancelled.reset();
        late = subscribe_scene(scene, [&](const SceneChanges&) { ++later_calls; });
        engine.poll_host();
        CHECK(deliveries == 0);
    });
    cancelled = subscribe_scene(scene, [&](const SceneChanges&) { CHECK(false); });
    auto faulty = subscribe_scene(scene, [](const SceneChanges&) {
        throw std::runtime_error("listener failure");
    });
    auto keep = subscribe_scene(scene, [&](const SceneChanges& delta) {
        ++deliveries;
        CHECK(std::this_thread::get_id() == host);
        CHECK(!delta.events.empty());
    });
    Status write = Status::Internal;
    std::thread producer([&] { write = actor.set_name("from worker"); });
    producer.join();
    CHECK(write == Status::Ok && deliveries == 0 && first_calls == 0);
    engine.tick(0.0);
    CHECK(first_calls == 1 && deliveries == 1 && later_calls == 0);
    CHECK(actor.set_name("next") == Status::Ok);
    engine.poll_host();
    CHECK(first_calls == 1 && deliveries == 2 && later_calls == 1);
    keep.reset();
    late.reset();
    faulty.reset();

    // A consumer that fell behind must still get the terminal event exactly once.
    int resets = 0;
    auto terminal = subscribe_scene(scene, [&](const SceneChanges& batch) {
        CHECK(batch.reset_required);
        CHECK(batch.events.size() == 1 && batch.events.front().kind == "SceneReset");
        ++resets;
    });
    for (int i = 0; i < 1025; ++i) CHECK(actor.set_name(std::to_string(i)) == Status::Ok);
    CHECK(engine.destroy_scene(scene) == Status::Ok);
    engine.tick(0.0);
    engine.poll_host();
    CHECK(resets == 1);
}

void test_scene_queue_rejection(Corona::Sdk::Engine& engine) {
    using namespace Corona::Sdk;
    auto created = engine.create_scene();
    CHECK(static_cast<bool>(created));
    if (!created) return;
    auto scene = std::move(created).value();
    ActorDesc desc{};
    corona_actor_desc_default(&desc);
    desc.guid = "guid-cube";
    auto result = scene.create_actor(desc);
    CHECK(static_cast<bool>(result));
    if (!result) {
        CHECK(engine.destroy_scene(scene) == Status::Ok);
        return;
    }
    auto actor = std::move(result).value();
    CameraDesc camera_desc{};
    corona_camera_desc_default(&camera_desc);
    auto camera = scene.create_camera(camera_desc);
    CHECK(static_cast<bool>(camera));
    engine.tick(0.0);

    // Hold the owner at a boundary so the queue cannot drain during the checks.
    pause_owner = true;
    CHECK(wait_for([] { return owner_paused.load(); }));
    auto& queue = Corona::SceneCommandChannel::instance().commands();
    std::vector<Corona::SceneCommand> filler(queue.capacity() - queue.size());
    CHECK(queue.push_batch(filler));
    const auto revision = scene.revision();
    const bool simulation = scene.simulation_enabled();
    CHECK(scene.set_enabled(false) == Status::NotReady);
    CHECK(scene.set_simulation_enabled(!simulation) == Status::NotReady);
    if (camera) {
        CHECK(scene.set_active_camera(camera.value()) == Status::NotReady);
        CHECK(scene.destroy_camera(camera.value()) == Status::NotReady);
        CHECK(scene.camera_count() == 1);
    }
    CHECK(scene.destroy_actor(actor) == Status::NotReady);
    CHECK(engine.destroy_scene(scene) == Status::NotReady);
    CHECK(scene.enabled() && scene.simulation_enabled() == simulation);
    CHECK(scene.revision() == revision && scene.actor_count() == 1);
    CHECK(scene.actor_by_guid("guid-cube").id().bits == actor.id().bits);
    pause_owner = false;
    CHECK(wait_for([&] { return queue.empty(); }));
    if (camera) CHECK(scene.destroy_camera(camera.value()) == Status::Ok);

    CHECK(scene.set_enabled(false) == Status::Ok);
    CHECK(scene.destroy_actor(actor) == Status::Ok);
    CHECK(engine.destroy_scene(scene) == Status::Ok);
}

void test_bundle_retirement(Corona::Sdk::Engine& engine) {
    using namespace Corona::Sdk;
    auto& hub = Corona::SharedDataHub::instance();
    ActorDesc desc{};
    corona_actor_desc_default(&desc);
    desc.guid = "retire-me";
    corona_mechanics_desc_default(&desc.mechanics.emplace());
    for (int i = 0; i < 3; ++i) {
        auto result = engine.create_scene();
        CHECK(static_cast<bool>(result));
        if (!result) return;
        Scene scene = std::move(result).value();
        auto created = scene.create_actor(desc);
        CHECK(static_cast<bool>(created));
        if (!created) return;
        auto actor = std::move(created).value();
        CHECK(wait_for([&] {
            return bundle_components == 9 && hub.transform_row(transform_handle.load()).has_value();
        }));
        const auto id = actor_handle.load();
        const auto pose = transform_handle.load();
        CHECK(hub.actor_guid(id) == desc.guid);
        CHECK(actor.set_transform(desc.transform) == Status::Ok);
        if (i == 0) CHECK(scene.destroy_actor(actor) == Status::Ok);
        CHECK(engine.destroy_scene(scene) == Status::Ok);
        CHECK(!actor);
        CHECK(actor.set_transform(desc.transform) == Status::StaleHandle);
        CHECK(hub.actor_guid(id).empty());
        CHECK(wait_for([&] { return bundle_components == 0 && !hub.transform_view(pose); }));
    }

    // Force the scene to go away while a bundle request waits for its owner.
    auto result = engine.create_scene();
    CHECK(static_cast<bool>(result));
    if (!result) return;
    auto scene = std::move(result).value();
    pause_owner = true;
    CHECK(wait_for([] { return owner_paused.load(); }));
    Status status = Status::Internal;
    std::thread creator([&] { status = scene.create_actor(desc).status(); });
    CHECK(wait_for([] {
        return !Corona::Ecs::StructuralCommandChannel::instance().commands().empty();
    }));
    CHECK(engine.destroy_scene(scene) == Status::Ok);
    pause_owner = false;
    creator.join();
    CHECK(status == Status::ShuttingDown);
    for (int i = 0; i < 3; ++i) engine.tick(0.0);
    CHECK(wait_for([] { return bundle_components == 0; }));
}

}  // namespace

int main() {
    using namespace Corona::Sdk;

    const Status engine_status = Engine::instance().initialize();
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    Engine& engine = Engine::instance();
    CHECK(Corona::Ecs::add_tick_boundary_task(observe_bundles));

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

    CHECK(scene.changes_since(0).events.empty());
    CHECK(exchange_operation_id("create-1").empty());
    auto actor_result = scene.create_actor(actor_desc);
    CHECK(exchange_operation_id("") == "create-1");
    CHECK(static_cast<bool>(actor_result));
    if (!actor_result) return 1;
    Actor actor = std::move(actor_result).value();
    CHECK(static_cast<bool>(actor));
    CHECK(actor.name() == "cube");
    CHECK(actor.set_name("crate") == Status::Ok);
    CHECK(actor.name() == "crate");
    CHECK(actor.guid() == "guid-cube");

    const auto initial = scene.changes_since(0);
    CHECK(!initial.reset_required && initial.events.size() >= 2);
    if (initial.events.size() >= 2) {
        CHECK(initial.events[0].kind == "ActorCreated");
        CHECK(initial.events[0].operation_id == "create-1");
        CHECK(initial.events[0].guid == "guid-cube");
        CHECK(initial.events[1].property == "name");
        CHECK(initial.events[1].operation_id.empty());
        CHECK(initial.events[1].revision > initial.events[0].revision);
    }
    engine.tick(0.0);
    engine.tick(0.0);

    CHECK(scene.actor_count() == 1);
    // Answer from the published snapshot, never from the live registry: the caller thread does
    // not own it. An actor with no model is Ready once Geometry has published.
    CHECK(actor.asset_state() == AssetState::Ready);
    bool asset_event = false;
    for (const auto& event : scene.changes_since(0).events) {
        if (event.kind == "AssetStateChanged" && event.operation_id.empty()) asset_event = true;
    }
    CHECK(asset_event);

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

    auto delta = scene.changes_since(initial.sequence);
    CHECK(!delta.reset_required);
    std::vector<std::string> properties;
    for (const auto& event : delta.events) {
        CHECK(event.guid == "guid-cube");
        if (event.kind == "ActorPropertyChanged") properties.push_back(event.property);
    }
    CHECK((properties == std::vector<std::string>{"transform", "visible"}));
    CHECK(!delta.events.empty() && delta.events.back().kind == "ActorDestroyed");
    CHECK(scene.changes_since(0).events.size() == delta.sequence);
    CHECK(scene.changes_since(delta.sequence).events.empty());
    CHECK(scene.changes_since(delta.sequence + 1).reset_required);

    auto extra = scene.create_actor(actor_desc);
    CHECK(static_cast<bool>(extra));
    if (extra) {
        auto writer = std::move(extra).value();
        for (int i = 0; i < 1025; ++i) CHECK(writer.set_name(std::to_string(i)) == Status::Ok);
        const auto gap = scene.changes_since(delta.sequence);
        CHECK(gap.reset_required && gap.events.empty());
        CHECK(scene.changes_since(gap.sequence - 1).events.size() >= 1);
        delta = scene.changes_since(gap.sequence);
    }
    // Scenes are owned by the engine.
    CHECK(engine.scenes().size() == 1);
    CHECK(engine.destroy_scene(scene) == Status::Ok);
    CHECK(engine.scenes().empty());
    CHECK(!static_cast<bool>(scene));
    const auto reset = scene.changes_since(delta.sequence);
    CHECK(!reset.events.empty() && reset.events.back().kind == "SceneReset");
    test_bundle_retirement(engine);
    test_scene_queue_rejection(engine);
    test_scene_subscriptions(engine);

    if (g_failures == 0) std::printf("SdkSceneTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}
