// A minimal consumer of the scene SDK: create an engine, build a scene with one actor and one
// camera, run a few ticks, then tear everything down.
//
// This file is also the packaging smoke test: it includes only <corona/sdk/corona_sdk.h> and
// links only corona::sdk.

#include <corona/sdk/corona_sdk.h>

#include <cstdio>

namespace {

const char* asset_state_name(Corona::Sdk::AssetState state) {
    using Corona::Sdk::AssetState;
    switch (state) {
        case AssetState::Queued: return "queued";
        case AssetState::Loading: return "loading";
        case AssetState::Ready: return "ready";
        case AssetState::Failed: return "failed";
    }
    return "unknown";
}

}  // namespace

int main(int argc, char** argv) {
    using namespace Corona::Sdk;

    EngineDesc engine_desc{};
    corona_engine_desc_default(&engine_desc);
    engine_desc.systems = kSystemsScene;

    auto engine_result = Engine::create(engine_desc);
    if (!engine_result) {
        std::fprintf(stderr, "engine create failed: %s\n", to_string(engine_result.status()));
        return 1;
    }
    Engine engine = std::move(engine_result).value();

    auto scene_result = engine.create_scene();
    if (!scene_result) {
        std::fprintf(stderr, "scene create failed: %s\n", to_string(scene_result.status()));
        return 1;
    }
    Scene scene = std::move(scene_result).value();

    ActorDesc actor_desc{};
    corona_actor_desc_default(&actor_desc);
    actor_desc.name = "box";
    actor_desc.transform.position = ktm::fvec3{1.0f, 2.0f, 3.0f};

    auto actor_result = scene.create_actor(actor_desc);
    if (!actor_result) {
        std::fprintf(stderr, "actor create failed: %s\n", to_string(actor_result.status()));
        return 1;
    }
    Actor actor = std::move(actor_result).value();

    CameraDesc camera_desc{};
    corona_camera_desc_default(&camera_desc);
    camera_desc.view.width = 1280;
    camera_desc.view.height = 720;

    auto camera_result = scene.create_camera(camera_desc);
    if (!camera_result) {
        std::fprintf(stderr, "camera create failed: %s\n", to_string(camera_result.status()));
        return 1;
    }
    Camera camera = std::move(camera_result).value();

    // Writes are queued and land on the next tick; reads reflect them immediately.
    Transform moved = actor.transform();
    moved.position = ktm::fvec3{4.0f, 5.0f, 6.0f};
    if (actor.set_transform(moved) != Status::Ok) return 1;

    MaterialOverride tint{};
    tint.base_color = Color4{0.8f, 0.2f, 0.2f, 1.0f};
    if (actor.set_material_overrides({&tint, 1}) != Status::Ok) return 1;

    for (int frame = 0; frame < 5; ++frame) {
        engine.tick(1.0 / 60.0);
    }
    if (engine.flush() != Status::Ok) return 1;

    const auto live = actor.transform();
    const auto state = actor.asset_state();
    std::printf("frame=%d position=(%.1f, %.1f, %.1f) asset=%s actors=%zu cameras=%zu\n", 5,
                static_cast<double>(live.position.x), static_cast<double>(live.position.y),
                static_cast<double>(live.position.z), asset_state_name(state), scene.actor_count(),
                scene.camera_count());

    // Optional: an actor backed by a model, to show the asynchronous import lifecycle.
    if (argc > 1) {
        ActorDesc model_desc{};
        corona_actor_desc_default(&model_desc);
        model_desc.name = "model";
        model_desc.transform.position = ktm::fvec3{-2.0f, 0.0f, 0.0f};
        model_desc.geometry = GeometryDesc{};
        // desc_default resets the struct, so fill it first and assign fields afterwards.
        corona_geometry_desc_default(&*model_desc.geometry);
        model_desc.geometry->model = argv[1];
        auto model_actor_result = scene.create_actor(model_desc);
        if (!model_actor_result) {
            std::fprintf(stderr, "model actor create failed: %s\n",
                         to_string(model_actor_result.status()));
            return 1;
        }
        Actor model_actor = std::move(model_actor_result).value();

        AssetState previous = model_actor.asset_state();
        std::printf("model import: %s\n", asset_state_name(previous));
        for (int frame = 0; frame < 900 && previous != AssetState::Ready &&
                            previous != AssetState::Failed;
             ++frame) {
            engine.tick(1.0 / 60.0);
            const auto state = model_actor.asset_state();
            if (state != previous) {
                std::printf("model import frame %d: %s\n", frame, asset_state_name(state));
                previous = state;
            }
        }
        if (previous != AssetState::Ready) {
            std::fprintf(stderr, "model never became ready: %s\n", asset_state_name(previous));
            return 1;
        }
        const auto box = model_actor.bounds();
        std::printf("model bounds min=(%.2f, %.2f, %.2f) max=(%.2f, %.2f, %.2f)\n",
                    static_cast<double>(box.min.x), static_cast<double>(box.min.y),
                    static_cast<double>(box.min.z), static_cast<double>(box.max.x),
                    static_cast<double>(box.max.y), static_cast<double>(box.max.z));
    }

    const auto pose = camera.pose();
    std::printf("camera fov=%.1f near=%.2f far=%.1f\n", static_cast<double>(pose.fov),
                static_cast<double>(camera.projection().near_plane),
                static_cast<double>(camera.projection().far_plane));

    if (engine.destroy_scene(scene) != Status::Ok) return 1;

    // The engine's process-wide services are not safe to tear down at exit yet (the shipped
    // app calls TerminateProcess for the same reason), so leave without running the static
    // destructors. This goes away with the instance-scoped runtime.
    std::fflush(stdout);
    std::_Exit(0);
    return 0;
}