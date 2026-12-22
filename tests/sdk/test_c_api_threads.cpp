// Concurrent C ABI reads + tick + actor destruction must not corrupt registry state.
#include "scene_fixture/scene.h"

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
    engine_desc engine;
    engine_desc_default(&engine, sizeof engine);
    engine.systems = SYSTEM_GEOMETRY | SYSTEM_MECHANICS;
    if (engine_initialize(&engine) != ABI_OK) {
        std::fprintf(stderr, "initialize failed: %s\n", engine_last_error());
        return 1;
    }

    scene_desc test_scene_desc;
    scene_desc_default(&test_scene_desc, sizeof test_scene_desc);
    test_scene_desc.name = "threads";
    scene_handle scene = {0};
    CHECK(scene_create(&test_scene_desc, &scene) == ABI_OK);

    actor_desc test_actor_desc;
    actor_desc_default(&test_actor_desc, sizeof test_actor_desc);
    test_actor_desc.name = "threaded-actor";
    actor_handle actor = {0};
    CHECK(actor_create(scene, &test_actor_desc, &actor) == ABI_OK);
    CHECK(engine_tick(0.0) == ABI_OK);
    CHECK(engine_tick(0.0) == ABI_OK);

    std::atomic<bool> stop{false};
    std::atomic<int> unexpected{0};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i) {
        readers.emplace_back([&] {
            while (!stop.load(std::memory_order_relaxed)) {
                transform_data transform;
                const abi_status status = actor_get_transform(scene, actor, &transform);
                if (status != ABI_OK && status != ABI_NOT_FOUND) {
                    unexpected.fetch_add(1, std::memory_order_relaxed);
                }
                size_t count = 0;
                const abi_status count_status = scene_actor_count(scene, &count);
                if (count_status != ABI_OK) {
                    unexpected.fetch_add(1, std::memory_order_relaxed);
                }
            }
        });
    }

    for (int i = 0; i < 30; ++i) {
        CHECK(engine_tick(0.0) == ABI_OK);
        std::this_thread::yield();
    }
    CHECK(actor_destroy(scene, actor) == ABI_OK);
    for (int i = 0; i < 10; ++i) {
        CHECK(engine_tick(0.0) == ABI_OK);
        std::this_thread::yield();
    }

    stop.store(true, std::memory_order_relaxed);
    for (auto& reader : readers) reader.join();

    CHECK(unexpected.load(std::memory_order_relaxed) == 0);
    transform_data transform;
    CHECK(actor_get_transform(scene, actor, &transform) == ABI_NOT_FOUND);
    CHECK(scene_destroy(scene) == ABI_OK);
    CHECK(engine_shutdown() == ABI_OK);

    if (failures != 0) {
        std::fprintf(stderr, "SdkCApiThreadsTests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("SdkCApiThreadsTests: all checks passed\n");
    return 0;
}
