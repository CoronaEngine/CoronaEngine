#pragma once

// Internal scene state. Not installed, not included from any public header.
//
// The scene keeps handles, not objects: every entity lives in the engine's ECS, and writes go
// through the single-writer command channels.

#include <corona/sdk/actor.h>
#include <corona/sdk/camera.h>
#include <corona/sdk/scene.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace Corona::Sdk::detail {

struct ActorRecord {
    std::uintptr_t model_resource_handle = 0;
    std::uint64_t model_uid = 0;   ///< 复用的模型句柄（0 = 走路径导入）
    std::uintptr_t transform_handle = 0;
    std::uintptr_t geometry_handle = 0;
    std::uintptr_t optics_handle = 0;
    std::uintptr_t actor_handle = 0;
    std::uintptr_t profile_handle = 0;
    std::vector<Corona::Sdk::MaterialOverride> materials;
    std::string name;
    std::string guid;
    bool visible = true;
    std::uint32_t generation = 1;
    bool alive = false;
};

struct ModelRecord {
    std::uint64_t uid = 0;
    std::uint32_t references = 0;   ///< 句柄 + 使用它的 actor
};

struct SoundRecord {
    std::uint64_t resource_id = 0;
    float volume = 1.0f;
    std::uint32_t generation = 1;
    bool alive = false;
};

struct CameraRecord {
    std::uintptr_t handle = 0;
    // The engine keeps the clip range as a local mirror on the owner side, not in the slot, so
    // the SDK mirrors it the same way.
    Corona::Sdk::Projection projection;
    std::uint32_t generation = 1;
    bool alive = false;
};

struct SceneState {
    std::uintptr_t scene_handle = 0;
    std::uintptr_t environment_handle = 0;
    // Writes are queued and land on the next tick; these mirrors give the read side the
    // same read-your-writes behaviour the camera pose gets from the hub view.
    bool enabled{true};
    bool enabled_mirrored{false};
    bool simulation_enabled{false};
    bool simulation_mirrored{false};
    std::uintptr_t active_camera{0};
    bool active_camera_mirrored{false};
    std::vector<std::unique_ptr<ActorRecord>> actors;    ///< index 0 is ActorId index 1
    std::vector<std::unique_ptr<CameraRecord>> cameras;  ///< index 0 is CameraId index 1
    std::vector<std::unique_ptr<SoundRecord>> sounds;    ///< index 0 is SoundId index 1
    std::unordered_map<std::uint64_t, ModelRecord> models;
    std::unordered_map<std::string, std::uint64_t> by_guid;
    std::string name;
    std::uint64_t revision = 1;
    bool alive = true;
};

}  // namespace Corona::Sdk::detail

namespace Corona::Sdk {

struct Scene::Impl final : detail::SceneState {};

}  // namespace Corona::Sdk