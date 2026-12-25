// Model reuse: one asynchronous import, several actors. The handle is known before the parse
// finishes, actors created from it skip the import entirely (their geometry is built from the
// shared resource), and the resource stays pinned until the last reference goes away.

#include <CoronaEngine.h>
#include <resource/resource_manager.h>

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

bool near(float lhs, float rhs) { return std::fabs(lhs - rhs) < 1e-4f; }

}  // namespace

int main(int argc, char** argv) {
    using namespace Corona::Sdk;

    if (argc < 2) {
        std::printf("SdkModelReuseTests: no model path given, skipped\n");
        return 0;
    }

    Engine& engine = Engine::instance();
    if (engine.initialize() != Status::Ok) return 1;

    auto scene_result = engine.create_scene();
    if (!scene_result) return 1;
    Scene scene = std::move(scene_result).value();

    // Asynchronous import: the handle is usable immediately, the parse happens in the background.
    auto model_result = scene.import_model(argv[1]);
    CHECK(static_cast<bool>(model_result));
    if (!model_result) return 1;
    const ModelId model = model_result.value();

    // An actor cannot be built from a model that is not ready yet.
    ActorDesc early{};
    corona_actor_desc_default(&early);
    early.geometry = GeometryDesc{};
    corona_geometry_desc_default(&*early.geometry);
    early.geometry->model_id = model.bits;
    const auto early_result = scene.create_actor(early);
    CHECK(!early_result);
    CHECK(early_result.status() == Status::NotReady);

    // Poll until the background import finishes.
    AssetState state = scene.model_state(model);
    for (int frame = 0; frame < 900 && state != AssetState::Ready && state != AssetState::Failed;
         ++frame) {
        engine.tick(1.0 / 120.0);
        state = scene.model_state(model);
    }
    CHECK(state == AssetState::Ready);
    auto& resources = Corona::Resource::ResourceManager::get_instance();
    const auto pinned = [&] {
        const auto info = resources.entry_info(model.bits);
        return info && info->pinned;
    };
    CHECK(pinned());

    // The scene aggregates its actors: no actors yet, so nothing is loading.
    CHECK(scene.assets().ready == 0);
    CHECK(scene.assets().loading == 0);
    CHECK(scene.assets().failed == 0);
    if (state != AssetState::Ready) return 1;

    // Two actors share the same imported model.
    ActorDesc first_desc{};
    corona_actor_desc_default(&first_desc);
    first_desc.name = "first";
    first_desc.transform.position = ktm::fvec3{1.0f, 0.0f, 0.0f};
    first_desc.geometry = GeometryDesc{};
    corona_geometry_desc_default(&*first_desc.geometry);
    first_desc.geometry->model_id = model.bits;

    ActorDesc second_desc = first_desc;
    second_desc.name = "second";
    second_desc.transform.position = ktm::fvec3{-3.0f, 0.0f, 0.0f};

    auto first_result = scene.create_actor(first_desc);
    auto second_result = scene.create_actor(second_desc);
    CHECK(static_cast<bool>(first_result));
    CHECK(static_cast<bool>(second_result));
    if (!first_result || !second_result) return 1;
    Actor first = std::move(first_result).value();
    Actor second = std::move(second_result).value();

    CHECK(first.name() == "first");
    CHECK(second.name() == "second");

    // Both reach Ready from the same resource, with their own transforms.
    for (int frame = 0; frame < 300; ++frame) {
        engine.tick(1.0 / 120.0);
        if (first.asset_state() == AssetState::Ready && second.asset_state() == AssetState::Ready) {
            break;
        }
    }
    CHECK(first.asset_state() == AssetState::Ready);
    CHECK(second.asset_state() == AssetState::Ready);

    // Both actors are ready, so the scene reports two ready and nothing loading.
    const AssetSummary summary = scene.assets();
    CHECK(summary.ready == 2);
    CHECK(summary.loading == 0);
    CHECK(summary.failed == 0);
    CHECK(near(first.transform().position.x, 1.0f));
    CHECK(near(second.transform().position.x, -3.0f));

    // Destroying one actor leaves the shared model usable for the other.
    CHECK(scene.destroy_actor(first) == Status::Ok);
    engine.tick(1.0 / 120.0);
    CHECK(second.asset_state() == AssetState::Ready);

    // After destroying one actor the scene reports a single ready actor.
    const AssetSummary after_destroy = scene.assets();
    CHECK(after_destroy.ready == 1);
    CHECK(after_destroy.loading == 0);
    CHECK(scene.release_model(model) == Status::Ok);
    CHECK(scene.model_state(model) == AssetState::Ready);

    // Model storage is shared across scenes. Each scene holds its own pin even after
    // releasing the public model id while a live actor is still referencing it.
    auto other_result = engine.create_scene();
    if (!other_result) return 1;
    auto other = std::move(other_result).value();
    auto shared = other.import_model(argv[1]);
    CHECK(shared && shared.value().bits == model.bits);
    auto third = other.create_actor(first_desc);
    CHECK(static_cast<bool>(third));
    CHECK(other.release_model(model) == Status::Ok);
    CHECK(engine.destroy_scene(scene) == Status::Ok);
    CHECK(!second);
    CHECK(pinned());
    CHECK(!resources.try_evict(model.bits).success);
    for (int i = 0; i < 60 && third && third.value().asset_state() != AssetState::Ready; ++i) {
        engine.tick(1.0 / 120.0);
    }
    CHECK(third && third.value().asset_state() == AssetState::Ready);
    CHECK(engine.destroy_scene(other) == Status::Ok);
    CHECK(!pinned());
    engine.shutdown();

    if (g_failures == 0) std::printf("SdkModelReuseTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
