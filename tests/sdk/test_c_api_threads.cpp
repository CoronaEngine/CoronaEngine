// Concurrent C ABI reads + tick + actor destruction must not corrupt registry state.
#include <CoronaEngineC.h>

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(expr) check(!!(expr), #expr, __LINE__)

}  // namespace

int main() {
    ce_engine_desc engine;
    ce_engine_desc_default(&engine, sizeof engine);
    engine.systems = CE_SYSTEM_GEOMETRY | CE_SYSTEM_MECHANICS;
    if (ce_initialize(&engine) != CE_OK) {
        std::fprintf(stderr, "initialize failed: %s\n", ce_last_error());
        return 1;
    }

    ce_scene_desc scene_desc;
    ce_scene_desc_default(&scene_desc, sizeof scene_desc);
    scene_desc.name = "threads";
    ce_scene scene = {0};
    CHECK(ce_scene_create(&scene_desc, &scene) == CE_OK);

    ce_actor_desc actor_desc;
    ce_actor_desc_default(&actor_desc, sizeof actor_desc);
    actor_desc.name = "threaded-actor";
    ce_actor actor = {0};
    CHECK(ce_actor_create(scene, &actor_desc, &actor) == CE_OK);
    CHECK(ce_tick(0.0) == CE_OK);
    CHECK(ce_tick(0.0) == CE_OK);

    std::atomic<bool> stop{false};
    std::atomic<int> unexpected{0};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&] {
            while (!stop.load(std::memory_order_relaxed)) {
                ce_transform transform;
                const ce_status status = ce_actor_get_transform(scene, actor, &transform);
                if (status != CE_OK && status != CE_NOT_FOUND) {
                    unexpected.fetch_add(1, std::memory_order_relaxed);
                }
                size_t count = 0;
                const ce_status count_status = ce_scene_actor_count(scene, &count);
                if (count_status != CE_OK) {
                    unexpected.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (int i = 0; i < 30; ++i) {
        CHECK(ce_tick(0.0) == CE_OK);
        std::this_thread::yield();
    }
    CHECK(ce_actor_destroy(scene, actor) == CE_OK);
    for (int i = 0; i < 10; ++i) {
        CHECK(ce_tick(0.0) == CE_OK);
        std::this_thread::yield();
    }

    stop.store(true, std::memory_order_relaxed);
    for (auto& reader : readers) reader.join();

    CHECK(unexpected.load(std::memory_order_relaxed) == 0);
    ce_transform transform;
    CHECK(ce_actor_get_transform(scene, actor, &transform) == CE_NOT_FOUND);
    CHECK(ce_scene_destroy(scene) == CE_OK);
    CHECK(ce_shutdown() == CE_OK);

    if (failures != 0) {
        std::fprintf(stderr, "SdkCApiThreadsTests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("SdkCApiThreadsTests: all checks passed\n");
    return 0;
}
