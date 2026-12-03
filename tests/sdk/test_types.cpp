#include <corona/sdk/corona_sdk.h>

#include <cstdio>
#include <type_traits>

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

    // A handle is one 64-bit word: 32 bits of generation over 32 bits of index.
    static_assert(sizeof(ActorId) == 8);
    static_assert(sizeof(CameraId) == 8);
    static_assert(sizeof(SoundId) == 8);
    static_assert(std::is_trivially_copyable_v<ActorId>);

    CHECK(!is_valid(ActorId{}));
    CHECK(is_valid(ActorId{make_handle(1, 0)}));
    CHECK(handle_index(ActorId{make_handle(7, 3)}) == 7);
    CHECK(handle_generation(ActorId{make_handle(7, 3)}) == 3);

    // Every desc starts with a header the default helper fills in.
    ActorDesc actor{};
    corona_actor_desc_default(&actor);
    CHECK(actor.header.size == sizeof(ActorDesc));
    CHECK(actor.header.version == kStructVersion);

    SceneDesc scene{};
    corona_scene_desc_default(&scene);
    CHECK(scene.header.size == sizeof(SceneDesc));

    EngineDesc world{};
    corona_engine_desc_default(&world);
    CHECK(world.header.size == sizeof(EngineDesc));

    // The default helpers stamp the header only: a field set before the call must survive.
    GeometryDesc geometry{};
    geometry.model = "wolf.fbx";
    corona_geometry_desc_default(&geometry);
    CHECK(geometry.model == "wolf.fbx");
    CHECK(geometry.header.size == sizeof(GeometryDesc));
    CHECK(geometry.header.version == kStructVersion);

    // Result carries either a value or a status, never both.
    Result<int> ok{42};
    CHECK(static_cast<bool>(ok));
    CHECK(ok.status() == Status::Ok);
    CHECK(ok.value() == 42);

    Result<int> bad{Status::NotFound};
    CHECK(!static_cast<bool>(bad));
    CHECK(bad.status() == Status::NotFound);
    CHECK(bad.value_or(7) == 7);

    // Rotation is radians with named axes.
    EulerRadians rotation{};
    rotation.pitch = 0.5f;
    CHECK(rotation.yaw == 0.0f);

    Transform transform{};
    CHECK(transform.scale.x == 1.0f);

    if (g_failures == 0) {
        std::printf("SdkTypesTests: all checks passed\n");
    }
    return g_failures == 0 ? 0 : 1;
}