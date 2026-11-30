#pragma once

// Internal scene state. Not installed, not included from any public header.

#include <corona/engine/engine_runtime_api.h>
#include <corona/kernel/entity_id.h>
#include <corona/sdk/actor.h>
#include <corona/sdk/camera.h>
#include <corona/sdk/scene.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Corona::Sdk::detail {

/// One live entity. The API objects are the current implementation; the SDK surface is what the
/// consumer sees and what the packaging task will keep when these go away.
struct ActorRecord {
    std::unique_ptr<Corona::API::Geometry> geometry;
    std::uintptr_t optics_handle = 0;
    std::vector<Corona::Sdk::MaterialOverride> materials;
    std::unique_ptr<Corona::API::Actor> actor;
    std::string name;
    std::string guid;
    bool visible = true;
    std::uint32_t generation = 1;
    bool alive = false;
};

struct SoundRecord {
    std::uint64_t resource_id = 0;
    float volume = 1.0f;
    std::uint32_t generation = 1;
    bool alive = false;
};

struct CameraRecord {
    std::unique_ptr<Corona::API::Camera> camera;
    std::uint32_t generation = 1;
    bool alive = false;
};

struct SceneState {
    std::unique_ptr<Corona::API::Scene> scene;
    std::vector<std::unique_ptr<ActorRecord>> actors;    ///< index 0 is ActorId index 1
    std::vector<std::unique_ptr<CameraRecord>> cameras;  ///< index 0 is CameraId index 1
    std::vector<std::unique_ptr<SoundRecord>> sounds;    ///< index 0 is SoundId index 1
    std::unique_ptr<Corona::API::Environment> environment;
    std::unordered_map<std::string, std::uint64_t> by_guid;
    std::string name;
    std::uint64_t revision = 1;
    bool alive = true;
};

}  // namespace Corona::Sdk::detail

namespace Corona::Sdk {

struct Scene::Impl final : detail::SceneState {};

}  // namespace Corona::Sdk
