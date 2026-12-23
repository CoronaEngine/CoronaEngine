// C++-created scenes must be visible through the engine-authoritative C ABI scene list,
// and engine-side destruction must invalidate existing C ABI scene handles.
#include <CoronaEngine.h>
#include "scene_fixture/scene.h"

#include <cstdio>
#include <cstring>

namespace {

int failures = 0;

void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(expr) check(!!(expr), #expr, __LINE__)

bool name_is(scene_handle scene, const char* expected) {
    char name[64];
    std::size_t size = sizeof name;
    if (scene_name(scene, name, &size) != ABI_OK) return false;
    return std::strcmp(name, expected) == 0;
}

}  // namespace

int main() {
    using namespace Corona::Sdk;

    engine_desc engine;
    engine_desc_default(&engine, sizeof engine);
    engine.systems = SYSTEM_GEOMETRY | SYSTEM_MECHANICS;
    if (engine_initialize(&engine) != ABI_OK) {
        std::fprintf(stderr, "initialize failed: %s\n", engine_last_error());
        return 1;
    }

    SceneDesc cpp_desc{};
    corona_scene_desc_default(&cpp_desc);
    cpp_desc.name = "cpp-owned";
    auto cpp_result = Engine::instance().create_scene(cpp_desc);
    CHECK(static_cast<bool>(cpp_result));
    if (!cpp_result) return 1;
    Scene cpp_scene = std::move(cpp_result).value();

    std::size_t count = 0;
    CHECK(engine_scene_count(&count) == ABI_OK);
    CHECK(count == 1);

    scene_handle cpp_handle = {0};
    CHECK(engine_scene_at(0, &cpp_handle) == ABI_OK);
    CHECK(cpp_handle.bits != 0);
    CHECK(name_is(cpp_handle, "cpp-owned"));

    scene_handle same_handle = {0};
    CHECK(engine_scene_at(0, &same_handle) == ABI_OK);
    CHECK(same_handle.bits == cpp_handle.bits);

    actor_desc stale_actor_desc;
    actor_desc_default(&stale_actor_desc, sizeof stale_actor_desc);
    stale_actor_desc.name = "stale-actor";
    actor_handle stale_actor = {0};
    CHECK(actor_create(cpp_handle, &stale_actor_desc, &stale_actor) == ABI_OK);

    CHECK(Engine::instance().destroy_scene(cpp_scene) == Status::Ok);
    CHECK(engine_scene_count(&count) == ABI_OK);
    CHECK(count == 0);
    {
        char name[64];
        std::size_t size = sizeof name;
        CHECK(scene_name(cpp_handle, name, &size) == ABI_NOT_FOUND);
        CHECK(scene_actor_count(cpp_handle, &count) == ABI_NOT_FOUND);
        transform_data transform;
        CHECK(actor_get_transform(cpp_handle, stale_actor, &transform) == ABI_NOT_FOUND);
    }

    // One C ABI scene and one C++ scene coexist; both must be enumerated and handles
    // must be stable and distinct.
    scene_desc cabi_desc;
    scene_desc_default(&cabi_desc, sizeof cabi_desc);
    cabi_desc.name = "cabi-owned";
    scene_handle cabi_scene = {0};
    CHECK(scene_create(&cabi_desc, &cabi_scene) == ABI_OK);

    SceneDesc cpp_desc2{};
    corona_scene_desc_default(&cpp_desc2);
    cpp_desc2.name = "cpp-owned-2";
    auto cpp_result2 = Engine::instance().create_scene(cpp_desc2);
    CHECK(static_cast<bool>(cpp_result2));
    if (!cpp_result2) return 1;
    Scene cpp_scene2 = std::move(cpp_result2).value();

    CHECK(engine_scene_count(&count) == ABI_OK);
    CHECK(count == 2);

    scene_handle seen[2] = {{0}, {0}};
    for (std::size_t index = 0; index < 2; ++index) {
        CHECK(engine_scene_at(index, &seen[index]) == ABI_OK);
        CHECK(seen[index].bits != 0);
    }
    CHECK(seen[0].bits != seen[1].bits);
    CHECK((name_is(seen[0], "cabi-owned") && name_is(seen[1], "cpp-owned-2")) ||
          (name_is(seen[0], "cpp-owned-2") && name_is(seen[1], "cabi-owned")));

    // C++ creates an actor inside the C ABI scene; C ABI actor enumeration must see it.
    Scene cabi_cpp_scene;
    for (Scene candidate : Engine::instance().scenes()) {
        if (candidate.name() == "cabi-owned") {
            cabi_cpp_scene = candidate;
            break;
        }
    }
    CHECK(static_cast<bool>(cabi_cpp_scene));
    if (!cabi_cpp_scene) return 1;

    ActorDesc actor_desc{};
    corona_actor_desc_default(&actor_desc);
    actor_desc.name = "cpp-actor";
    actor_desc.guid = "cpp-actor";
    auto actor_result = cabi_cpp_scene.create_actor(actor_desc);
    CHECK(static_cast<bool>(actor_result));
    if (!actor_result) return 1;

    std::size_t actor_count = 0;
    CHECK(scene_actor_count(cabi_scene, &actor_count) == ABI_OK);
    CHECK(actor_count == 1);
    actor_handle actor = {0};
    CHECK(scene_actor_at(cabi_scene, 0, &actor) == ABI_OK);
    CHECK(actor.bits != 0);

    CHECK(Engine::instance().destroy_scene(cpp_scene2) == Status::Ok);
    CHECK(engine_scene_count(&count) == ABI_OK);
    CHECK(count == 1);

    CHECK(scene_destroy(cabi_scene) == ABI_OK);
    CHECK(engine_scene_count(&count) == ABI_OK);
    CHECK(count == 0);
    CHECK(scene_actor_count(cabi_scene, &actor_count) == ABI_NOT_FOUND);

    CHECK(engine_shutdown() == ABI_OK);
    CHECK(engine_scene_count(&count) == ABI_OK);
    CHECK(count == 0);

    if (failures != 0) {
        std::fprintf(stderr, "SdkCApiSceneTests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("SdkCApiSceneTests: all checks passed\n");
    return 0;
}
