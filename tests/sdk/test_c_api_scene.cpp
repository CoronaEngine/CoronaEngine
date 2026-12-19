// C++-created scenes must be visible through the engine-authoritative C ABI scene list,
// and engine-side destruction must invalidate existing C ABI scene handles.
#include <CoronaEngine.h>
#include <CoronaEngineC.h>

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

bool name_is(ce_scene scene, const char* expected) {
    char name[64];
    std::size_t size = sizeof name;
    if (ce_scene_name(scene, name, &size) != CE_OK) return false;
    return std::strcmp(name, expected) == 0;
}

}  // namespace

int main() {
    using namespace Corona::Sdk;

    ce_engine_desc engine;
    ce_engine_desc_default(&engine, sizeof engine);
    engine.systems = CE_SYSTEM_GEOMETRY | CE_SYSTEM_MECHANICS;
    if (ce_initialize(&engine) != CE_OK) {
        std::fprintf(stderr, "initialize failed: %s\n", ce_last_error());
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
    CHECK(ce_engine_scene_count(&count) == CE_OK);
    CHECK(count == 1);

    ce_scene cpp_handle = {0};
    CHECK(ce_engine_scene_at(0, &cpp_handle) == CE_OK);
    CHECK(cpp_handle.bits != 0);
    CHECK(name_is(cpp_handle, "cpp-owned"));

    ce_scene same_handle = {0};
    CHECK(ce_engine_scene_at(0, &same_handle) == CE_OK);
    CHECK(same_handle.bits == cpp_handle.bits);

    ce_actor_desc stale_actor_desc;
    ce_actor_desc_default(&stale_actor_desc, sizeof stale_actor_desc);
    stale_actor_desc.name = "stale-actor";
    ce_actor stale_actor = {0};
    CHECK(ce_actor_create(cpp_handle, &stale_actor_desc, &stale_actor) == CE_OK);

    CHECK(Engine::instance().destroy_scene(cpp_scene) == Status::Ok);
    CHECK(ce_engine_scene_count(&count) == CE_OK);
    CHECK(count == 0);
    {
        char name[64];
        std::size_t size = sizeof name;
        CHECK(ce_scene_name(cpp_handle, name, &size) == CE_NOT_FOUND);
        CHECK(ce_scene_actor_count(cpp_handle, &count) == CE_NOT_FOUND);
        ce_transform transform;
        CHECK(ce_actor_get_transform(cpp_handle, stale_actor, &transform) == CE_NOT_FOUND);
    }

    // One C ABI scene and one C++ scene coexist; both must be enumerated and handles
    // must be stable and distinct.
    ce_scene_desc cabi_desc;
    ce_scene_desc_default(&cabi_desc, sizeof cabi_desc);
    cabi_desc.name = "cabi-owned";
    ce_scene cabi_scene = {0};
    CHECK(ce_scene_create(&cabi_desc, &cabi_scene) == CE_OK);

    SceneDesc cpp_desc2{};
    corona_scene_desc_default(&cpp_desc2);
    cpp_desc2.name = "cpp-owned-2";
    auto cpp_result2 = Engine::instance().create_scene(cpp_desc2);
    CHECK(static_cast<bool>(cpp_result2));
    if (!cpp_result2) return 1;
    Scene cpp_scene2 = std::move(cpp_result2).value();

    CHECK(ce_engine_scene_count(&count) == CE_OK);
    CHECK(count == 2);

    ce_scene seen[2] = {{0}, {0}};
    for (std::size_t index = 0; index < 2; ++index) {
        CHECK(ce_engine_scene_at(index, &seen[index]) == CE_OK);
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
    CHECK(ce_scene_actor_count(cabi_scene, &actor_count) == CE_OK);
    CHECK(actor_count == 1);
    ce_actor actor = {0};
    CHECK(ce_scene_actor_at(cabi_scene, 0, &actor) == CE_OK);
    CHECK(actor.bits != 0);

    CHECK(Engine::instance().destroy_scene(cpp_scene2) == Status::Ok);
    CHECK(ce_engine_scene_count(&count) == CE_OK);
    CHECK(count == 1);

    CHECK(ce_scene_destroy(cabi_scene) == CE_OK);
    CHECK(ce_engine_scene_count(&count) == CE_OK);
    CHECK(count == 0);
    CHECK(ce_scene_actor_count(cabi_scene, &actor_count) == CE_NOT_FOUND);

    CHECK(ce_shutdown() == CE_OK);
    CHECK(ce_engine_scene_count(&count) == CE_OK);
    CHECK(count == 0);

    if (failures != 0) {
        std::fprintf(stderr, "SdkCApiSceneTests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("SdkCApiSceneTests: all checks passed\n");
    return 0;
}
