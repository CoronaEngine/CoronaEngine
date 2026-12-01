#include <corona/sdk/corona_sdk.h>

#include <cmath>
#include <cstdio>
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

bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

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

    ActorDesc actor_desc{};
    corona_actor_desc_default(&actor_desc);
    actor_desc.name = "car";

    // A material override list is part of the actor description.
    MaterialOverride paint;
    paint.name = "BodyPaint";
    paint.metallic = 0.9f;
    paint.roughness = 0.2f;
    paint.base_color = Color4{0.8f, 0.1f, 0.1f, 1.0f};
    actor_desc.materials.push_back(paint);

    auto actor_result = scene.create_actor(actor_desc);
    CHECK(static_cast<bool>(actor_result));
    if (!actor_result) return 1;
    Actor actor = std::move(actor_result).value();

    engine.tick(0.0);

    CHECK(actor.material_count() == 1);
    const auto first = actor.material(0);
    CHECK(first.name == "BodyPaint");
    CHECK(near(first.metallic, 0.9f));
    CHECK(near(first.roughness, 0.2f));
    CHECK(near(first.base_color.r, 0.8f));
    // Fields the override did not name keep the model's defaults.
    CHECK(near(first.ior, 1.5f));

    // One sparse edit list replaces the previous list as a whole.
    MaterialOverride glass;
    glass.index = 3u;
    glass.roughness = 0.05f;
    glass.transmission = 0.9f;
    CHECK(actor.set_material_overrides(std::span<const MaterialOverride>(&glass, 1)) == Status::Ok);
    engine.tick(0.0);

    const auto stored = actor.material_overrides();
    CHECK(stored.size() == 1);
    CHECK(stored.front().index.has_value());
    CHECK(stored.front().index.value() == 3u);
    CHECK(near(stored.front().roughness.value_or(0.0f), 0.05f));

    // An empty list clears the overrides.
    CHECK(actor.set_material_overrides({}) == Status::Ok);
    engine.tick(0.0);
    CHECK(actor.material_count() == 0);

    if (g_failures == 0) std::printf("SdkMaterialTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}