// Concurrent SDK calls on one scene: writers, readers and camera churn at the same time.
//
// The SDK keeps its own scene/actor/camera bookkeeping (ids, guid map, mirrors). Those tables are
// guarded by one recursive mutex per scene, and no lock is held across a call that waits for the
// DAG boundary. This test is the regression: without the lock, concurrent create/destroy corrupts
// the vectors and the guid map, and a reader can walk a record while it is being freed.
//
// The engine is a process singleton, so `tick()` stays on the thread that initialized it (main);
// every other thread only calls the SDK.

#include <CoronaEngine.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<int> g_failures{0};

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

constexpr int kIterations = 40;
constexpr int kSurvivorsPerThread = 20;

}  // namespace

int main() {
    using namespace Corona::Sdk;

    EngineDesc desc{};
    corona_engine_desc_default(&desc);
    desc.systems = kSystemsScene;

    const Status status = Engine::instance().initialize(desc);
    CHECK(status == Status::Ok);
    if (status != Status::Ok) return 1;
    Engine& engine = Engine::instance();

    SceneDesc scene_desc{};
    corona_scene_desc_default(&scene_desc);
    scene_desc.name = "stress";
    auto scene_result = engine.create_scene(scene_desc);
    CHECK(static_cast<bool>(scene_result));
    if (!scene_result) return 1;
    Scene scene = std::move(scene_result).value();

    // ---- phase 1: two writers, one camera churn, two readers -------------------------------
    std::atomic<int> writers_left{3};
    std::atomic<int> created{0};
    std::atomic<int> destroyed{0};
    std::atomic<int> reads{0};
    std::atomic<bool> stop_readers{false};

    const auto writer = [&](const char* prefix) {
        CHECK(exchange_operation_id(prefix).empty());
        for (int i = 0; i < kIterations; ++i) {
            ActorDesc actor_desc{};
            corona_actor_desc_default(&actor_desc);
            actor_desc.name = std::string{prefix} + std::to_string(i);
            actor_desc.guid = actor_desc.name;
            actor_desc.transform.position = ktm::fvec3{static_cast<float>(i), 1.0f, 2.0f};
            auto result = scene.create_actor(actor_desc);
            CHECK(static_cast<bool>(result));
            if (!result) continue;
            created.fetch_add(1);
            Actor actor = std::move(result).value();
            (void)actor.name();
            (void)actor.transform();
            CHECK(scene.destroy_actor(actor) == Status::Ok);
            destroyed.fetch_add(1);
        }
        CHECK(exchange_operation_id("") == prefix);
        writers_left.fetch_sub(1);
    };

    const auto camera_churn = [&]() {
        for (int i = 0; i < kIterations; ++i) {
            CameraDesc camera_desc{};
            corona_camera_desc_default(&camera_desc);
            camera_desc.pose.fov = 40.0f + static_cast<float>(i);
            auto result = scene.create_camera(camera_desc);
            CHECK(static_cast<bool>(result));
            if (!result) continue;
            Camera camera = std::move(result).value();
            CHECK(scene.set_active_camera(camera) == Status::Ok);
            CHECK(static_cast<bool>(scene.active_camera()) || scene.camera_count() == 0);
            (void)scene.cameras();
            CHECK(scene.destroy_camera(camera) == Status::Ok);
        }
        writers_left.fetch_sub(1);
    };

    const auto reader = [&]() {
        std::uint64_t cursor = 0;
        while (!stop_readers.load(std::memory_order_acquire)) {
            const auto snapshot = scene.snapshot();
            CHECK(snapshot.has_value());
            if (snapshot) {
                for (const auto& row : snapshot->actors) {
                    CHECK(!row.guid.empty() && row.guid == row.name);
                    CHECK(!row.mechanics);
                }
                if (snapshot->active_camera) {
                    CHECK(snapshot->cameras.size() == 1 &&
                          snapshot->cameras.front().id == *snapshot->active_camera);
                }
            }
            const auto actors = scene.actors();
            for (const auto& actor : actors) {
                if (!actor) continue;
                (void)actor.name();
                (void)actor.guid();
                (void)actor.transform();
                (void)actor.bounds();
                (void)actor.asset_state();
                (void)actor.material_count();
                (void)actor.material_overrides();
                (void)actor.visible();
            }
            (void)scene.actor_count();
            (void)scene.assets();
            (void)scene.bounds();
            (void)scene.camera_count();
            (void)scene.cameras();
            (void)scene.active_camera();
            (void)scene.enabled();
            (void)scene.simulation_enabled();
            (void)scene.revision();
            const auto delta = scene.changes_since(cursor);
            for (const auto& event : delta.events) {
                CHECK(event.sequence == cursor + 1);
                cursor = event.sequence;
                if (event.kind == "AssetStateChanged") {
                    CHECK(event.operation_id.empty());
                } else {
                    CHECK(event.operation_id == event.guid.substr(0, 2));
                }
            }
            CHECK(delta.reset_required || cursor == delta.sequence);
            cursor = delta.sequence;
            reads.fetch_add(1, std::memory_order_relaxed);
        }
    };

    std::thread writer_a(writer, "a-");
    std::thread writer_b(writer, "b-");
    std::thread cameras(camera_churn);
    std::thread reader_one(reader);
    std::thread reader_two(reader);

    while (writers_left.load() > 0) {
        engine.tick(0.0);
    }
    writer_a.join();
    writer_b.join();
    cameras.join();
    stop_readers.store(true, std::memory_order_release);
    reader_one.join();
    reader_two.join();

    engine.tick(0.0);
    CHECK(created.load() == kIterations * 2);
    CHECK(destroyed.load() == kIterations * 2);
    CHECK(reads.load() > 0);

    // ---- phase 2: concurrent creates survive together --------------------------------------
    std::atomic<int> creators_left{4};
    const auto creator = [&](const char* prefix) {
        for (int i = 0; i < kSurvivorsPerThread; ++i) {
            ActorDesc actor_desc{};
            corona_actor_desc_default(&actor_desc);
            actor_desc.name = std::string{prefix} + std::to_string(i);
            actor_desc.guid = actor_desc.name;
            auto result = scene.create_actor(actor_desc);
            CHECK(static_cast<bool>(result));
        }
        creators_left.fetch_sub(1);
    };

    std::thread c1(creator, "c1-");
    std::thread c2(creator, "c2-");
    std::thread c3(creator, "c3-");
    std::thread c4(creator, "c4-");
    while (creators_left.load() > 0) {
        engine.tick(0.0);
    }
    c1.join();
    c2.join();
    c3.join();
    c4.join();
    engine.tick(0.0);

    const auto survivors = scene.actors();
    const std::size_t expected = static_cast<std::size_t>(kSurvivorsPerThread) * 4;
    CHECK(survivors.size() == expected);
    CHECK(scene.actor_count() == expected);

    // Every guid is unique and reachable: the concurrent inserts into the map did not lose one.
    bool guids_ok = true;
    for (const auto& actor : survivors) {
        if (!actor) {
            guids_ok = false;
            break;
        }
        const auto guid = actor.guid();
        const auto found = scene.actor_by_guid(guid);
        if (!found || found.id().bits != actor.id().bits) {
            std::fprintf(stderr, "FAIL: guid %s did not round-trip\n", guid.c_str());
            guids_ok = false;
        }
    }
    CHECK(guids_ok);

    // ---- teardown --------------------------------------------------------------------------
    for (const auto& actor : survivors) {
        (void)scene.destroy_actor(actor);
    }
    engine.tick(0.0);
    CHECK(scene.actor_count() == 0);
    CHECK(scene.actors().empty());
    CHECK(scene.camera_count() == 0);

    CHECK(engine.destroy_scene(scene) == Status::Ok);
    CHECK(!scene.snapshot());

    if (g_failures == 0) std::printf("SdkSceneThreadsTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}
