#include <CoronaEngine.h>
#include <systems/optics/optics_commands.h>
#include <kernel/core/kernel_context.h>
#include <nlohmann/json.hpp>

#include <chrono>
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
    // This query fills omitted fields with SDK defaults, not model inputs.
    CHECK(near(first.ior, 1.5f));

    // One sparse edit list replaces the previous list as a whole.
    MaterialOverride glass;
    glass.index = 3u;
    glass.roughness = 0.05f;
    glass.transmission = 0.9f;
    glass.anisotropic = 0.4f;
    glass.double_sided = true;
    CHECK(actor.set_material_overrides(std::span<const MaterialOverride>(&glass, 1)) == Status::Ok);

    engine.tick(0.0);

    const auto glass_state = actor.material(0);
    CHECK(near(glass_state.transmission, 0.9f));
    CHECK(near(glass_state.anisotropic, 0.4f));
    CHECK(glass_state.double_sided);

    const auto stored = actor.material_overrides();
    CHECK(stored.size() == 1);
    CHECK(stored.front().index.has_value());
    CHECK(stored.front().index.value() == 3u);
    CHECK(near(stored.front().roughness.value_or(0.0f), 0.05f));

    // An empty list clears the overrides.
    CHECK(actor.set_material_overrides({}) == Status::Ok);
    engine.tick(0.0);
    CHECK(actor.material_count() == 0);

    ActorDesc explicit_desc{};
    corona_actor_desc_default(&explicit_desc);
    explicit_desc.appearance.emplace();
    explicit_desc.appearance->transmission.constant = ktm::fvec3{0.25f, 0.25f, 0.25f};
    MaterialOverride edit;
    edit.transmission = 1.f;
    explicit_desc.materials.push_back(edit);
    auto explicit_result = scene.create_actor(explicit_desc);
    CHECK(static_cast<bool>(explicit_result));
    // tick() may return at the DAG boundary before Optics consumes the
    // appearance. Wait for the handoff, then join the consumer before reading ECS.
    auto& commands = Corona::OpticsCommandChannel::instance().commands();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        engine.tick(0.0);
    } while (!commands.empty() && std::chrono::steady_clock::now() < deadline);
    CHECK(commands.empty());
    // Stop the consumer before inspecting native state/commands; never race
    // the systems thread by stealing its live queue.
    Corona::Kernel::KernelContext::instance().system_manager()->stop_all();
    // Source appearance must not bake in edits, or clearing them cannot restore it.
    bool source_preserved = false;
    const auto optics_view = Corona::Ecs::view<Corona::OpticsDevice>();
    for (const auto entity : optics_view) {
        const auto& optics = optics_view.get<Corona::OpticsDevice>(entity);
        if (optics.principled && optics.principled->expressions) {
            const auto& source = optics.principled->expressions->at("transmission");
            source_preserved = source.is_array() && source.size() == 1 && near(source[0].get<float>(), 0.25f);
        }
    }
    CHECK(source_preserved);

    // Inspect the renderer-bound command, not just the SDK's stored edit list.
    (void)commands.drain();
    CHECK(actor.set_material_overrides(std::span<const MaterialOverride>(&glass, 1)) == Status::Ok);
    auto pending = commands.drain();
    CHECK(pending.size() == 1);
    bool forwarded = false;
    for (const auto& command : pending) {
        if (command.material_overrides && command.material_overrides->size() == 1) {
            Corona::Resource::MaterialParameters resolved;
            command.material_overrides->front().apply(resolved);
            forwarded = near(resolved.transmission, 0.9f) &&
                        near(resolved.anisotropic, 0.4f) && resolved.double_sided;
        }
    }
    CHECK(forwarded);

    if (g_failures == 0) std::printf("SdkMaterialTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}
