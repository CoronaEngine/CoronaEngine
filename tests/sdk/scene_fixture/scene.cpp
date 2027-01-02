#include <abi/bindings/data.h>
#include "internal.h"

#include <cstring>
#include <utility>
#include <vector>

using namespace Corona::Sdk;

namespace {

vec3 to_abi_vec3(const ktm::fvec3& value) {
    return vec3{value.x, value.y, value.z};
}

ktm::fvec3 to_cpp_vec3(const vec3& value) {
    return ktm::fvec3{value.x, value.y, value.z};
}

EnvironmentDesc to_cpp_environment(const environment_desc& desc) {
    EnvironmentDesc environment{};
    corona_environment_desc_default(&environment);
    environment.sun_direction = to_cpp_vec3(desc.sun_direction);
    environment.sun_intensity = desc.sun_intensity;
    environment.sky_intensity = desc.sky_intensity;
    environment.gravity = to_cpp_vec3(desc.gravity);
    environment.floor_y = desc.floor_y;
    environment.floor_restitution = desc.floor_restitution;
    environment.fixed_dt = desc.fixed_dt;
    return environment;
}

environment_desc to_abi_environment(const EnvironmentState& state) {
    environment_desc desc{};
    desc.header.size = static_cast<uint32_t>(sizeof desc);
    desc.header.version = STRUCT_VERSION;
    desc.sun_direction = to_abi_vec3(state.sun_direction);
    desc.sun_intensity = state.sun_intensity;
    desc.sky_intensity = state.sky_intensity;
    desc.gravity = to_abi_vec3(state.gravity);
    desc.floor_y = state.floor_y;
    desc.floor_restitution = state.floor_restitution;
    desc.fixed_dt = state.fixed_dt;
    return desc;
}

}  // namespace

abi_status engine_scene_count(size_t* out_count) {
    return CApi::guarded([&]() -> abi_status {
        if (out_count == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "scene count output is required");
        }
        *out_count = Engine::instance().scenes().size();
        return ABI_OK;
    });
}

abi_status engine_scene_at(size_t index, scene_handle* out_scene) {
    return CApi::guarded([&]() -> abi_status {
        if (out_scene == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "scene output is required");
        }
        *out_scene = scene_handle{0};
        const std::vector<Scene> scenes = Engine::instance().scenes();
        if (index >= scenes.size()) {
            return CApi::fail(ABI_NOT_FOUND, "scene index is out of range");
        }
        const std::uint64_t handle = CApi::scene_registry().get_or_add(scenes[index]);
        if (handle == 0) {
            return CApi::fail(ABI_NOT_FOUND, "scene is no longer alive");
        }
        out_scene->bits = handle;
        return ABI_OK;
    });
}

abi_status scene_create(const scene_desc* desc, scene_handle* out_scene) {
    return CApi::guarded([&]() -> abi_status {
        if (desc == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "scene descriptor is required");
        }
        if (out_scene == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "scene output is required");
        }
        *out_scene = scene_handle{0};
        const abi_status header_status = CApi::check_header(&desc->header, sizeof(scene_desc));
        if (header_status != ABI_OK) return header_status;
        if (desc->name == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "scene name is required");
        }

        SceneDesc scene_desc{};
        corona_scene_desc_default(&scene_desc);
        scene_desc.name = desc->name;

        Result<Scene> created = Engine::instance().create_scene(scene_desc);
        if (!created) return CApi::fail_status(created.status(), "create_scene");

        Scene scene = std::move(created).value();
        std::uint64_t handle = 0;
        try {
            handle = CApi::scene_registry().get_or_add(scene);
        } catch (...) {
            (void)Engine::instance().destroy_scene(scene);
            return CApi::fail(ABI_INTERNAL, "scene registry allocation failed");
        }
        if (handle == 0) {
            (void)Engine::instance().destroy_scene(scene);
            return CApi::fail(ABI_INTERNAL, "scene handle could not be assigned");
        }
        out_scene->bits = handle;
        return ABI_OK;
    });
}

abi_status scene_destroy(scene_handle scene) {
    return CApi::guarded([&]() -> abi_status {
        Scene target;
        const abi_status lookup = CApi::lookup_scene(scene, target);
        if (lookup != ABI_OK) return lookup;
        const Status status = Engine::instance().destroy_scene(target);
        if (status != Status::Ok) return CApi::fail_status(status, "destroy_scene");
        Scene removed;
        (void)CApi::scene_registry().remove(scene.bits, removed);
        CApi::object_registry().remove_scene(scene.bits);
        return ABI_OK;
    });
}

abi_status scene_name(scene_handle scene, char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        return CApi::copy_text(target.name(), buffer, inout_size);
    });
}

abi_status scene_set_name(scene_handle scene, const char* name) {
    return CApi::guarded([&]() -> abi_status {
        if (name == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "scene name is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        return CApi::fail_status(target.set_name(name), "scene set_name");
    });
}

abi_status scene_revision(scene_handle scene, uint64_t* out_revision) {
    return CApi::guarded([&]() -> abi_status {
        if (out_revision == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "revision output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        *out_revision = target.revision();
        return ABI_OK;
    });
}

abi_status scene_set_enabled(scene_handle scene, uint8_t enabled) {
    return CApi::guarded([&]() -> abi_status {
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        return CApi::fail_status(target.set_enabled(enabled != 0), "scene set_enabled");
    });
}

abi_status scene_enabled(scene_handle scene, uint8_t* out_enabled) {
    return CApi::guarded([&]() -> abi_status {
        if (out_enabled == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "enabled output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        *out_enabled = target.enabled() ? 1 : 0;
        return ABI_OK;
    });
}

abi_status scene_set_simulation_enabled(scene_handle scene, uint8_t enabled) {
    return CApi::guarded([&]() -> abi_status {
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        return CApi::fail_status(target.set_simulation_enabled(enabled != 0),
                                 "scene set_simulation_enabled");
    });
}

abi_status scene_simulation_enabled(scene_handle scene, uint8_t* out_enabled) {
    return CApi::guarded([&]() -> abi_status {
        if (out_enabled == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "simulation enabled output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        *out_enabled = target.simulation_enabled() ? 1 : 0;
        return ABI_OK;
    });
}

abi_status scene_bounds(scene_handle scene, aabb* out_bounds) {
    return CApi::guarded([&]() -> abi_status {
        if (out_bounds == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "bounds output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        const Aabb bounds = target.bounds();
        out_bounds->min = to_abi_vec3(bounds.min);
        out_bounds->max = to_abi_vec3(bounds.max);
        return ABI_OK;
    });
}

abi_status scene_assets(scene_handle scene, asset_summary* out_summary) {
    return CApi::guarded([&]() -> abi_status {
        if (out_summary == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "asset summary output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        const AssetSummary summary = target.assets();
        out_summary->ready = summary.ready;
        out_summary->loading = summary.loading;
        out_summary->failed = summary.failed;
        return ABI_OK;
    });
}

abi_status scene_actor_count(scene_handle scene, size_t* out_count) {
    return CApi::guarded([&]() -> abi_status {
        if (out_count == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "actor count output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        *out_count = target.actor_count();
        return ABI_OK;
    });
}

abi_status scene_actor_at(scene_handle scene, size_t index, actor_handle* out_actor) {
    return CApi::guarded([&]() -> abi_status {
        if (out_actor == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "actor output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        const std::vector<Actor> actors = target.actors();
        if (index >= actors.size()) {
            return CApi::fail(ABI_NOT_FOUND, "actor index is out of range");
        }
        out_actor->bits =
            CApi::object_registry().get_or_add_actor(scene.bits, actors[index].id().bits);
        return ABI_OK;
    });
}

abi_status scene_actor_by_guid(scene_handle scene, const char* guid, actor_handle* out_actor) {
    return CApi::guarded([&]() -> abi_status {
        if (guid == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "actor guid is required");
        }
        if (out_actor == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "actor output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        const Actor actor = target.actor_by_guid(guid);
        if (!actor) return CApi::fail(ABI_NOT_FOUND, "actor guid was not found");
        out_actor->bits =
            CApi::object_registry().get_or_add_actor(scene.bits, actor.id().bits);
        return ABI_OK;
    });
}

abi_status scene_camera_count(scene_handle scene, size_t* out_count) {
    return CApi::guarded([&]() -> abi_status {
        if (out_count == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera count output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        *out_count = target.camera_count();
        return ABI_OK;
    });
}

abi_status scene_camera_at(scene_handle scene, size_t index, camera_handle* out_camera) {
    return CApi::guarded([&]() -> abi_status {
        if (out_camera == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        const std::vector<Camera> cameras = target.cameras();
        if (index >= cameras.size()) {
            return CApi::fail(ABI_NOT_FOUND, "camera index is out of range");
        }
        out_camera->bits =
            CApi::object_registry().get_or_add_camera(scene.bits, cameras[index].id().bits);
        return ABI_OK;
    });
}

abi_status scene_active_camera(scene_handle scene, camera_handle* out_camera) {
    return CApi::guarded([&]() -> abi_status {
        if (out_camera == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera output is required");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        const Camera active = target.active_camera();
        if (!active) return CApi::fail(ABI_NOT_FOUND, "no active camera");
        out_camera->bits =
            CApi::object_registry().get_or_add_camera(scene.bits, active.id().bits);
        return ABI_OK;
    });
}

abi_status scene_set_environment(scene_handle scene, const environment_desc* desc) {
    return CApi::guarded([&]() -> abi_status {
        if (desc == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "environment descriptor is required");
        }
        const abi_status header_status =
            CApi::check_header(&desc->header, sizeof(environment_desc));
        if (header_status != ABI_OK) return header_status;
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        return CApi::fail_status(target.set_environment(to_cpp_environment(*desc)),
                                 "scene set_environment");
    });
}

abi_status scene_set_environment_with_lighting(scene_handle scene,
                                                const environment_desc* desc,
                                                const reflection_value* authored_lighting) {
    return CApi::guarded([&]() -> abi_status {
        if (desc == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "environment descriptor is required");
        }
        if (authored_lighting == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "authored lighting value is required");
        }
        const abi_status header_status =
            CApi::check_header(&desc->header, sizeof(environment_desc));
        if (header_status != ABI_OK) return header_status;
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        return CApi::fail_status(
            target.set_environment(to_cpp_environment(*desc), Corona::Abi::settings(*authored_lighting)),
            "scene set_environment");
    });
}

abi_status scene_get_environment(scene_handle scene, environment_desc* out) {
    return CApi::guarded([&]() -> abi_status {
        if (out == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "environment output is required");
        }
        if (out->header.size < sizeof(struct_header)) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "environment output is too small");
        }
        if (out->header.version == 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "environment output version is invalid");
        }
        if (out->header.version > STRUCT_VERSION) {
            return CApi::fail(ABI_UNSUPPORTED, "environment output version is unsupported");
        }
        if (out->header.size < sizeof(environment_desc)) {
            out->header.size = static_cast<uint32_t>(sizeof(environment_desc));
            out->header.version = STRUCT_VERSION;
            return CApi::fail(ABI_BUFFER_TOO_SMALL, "environment output is too small");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        const environment_desc full = to_abi_environment(target.environment());
        std::memcpy(out, &full, sizeof full);
        out->header.size = static_cast<uint32_t>(sizeof full);
        out->header.version = STRUCT_VERSION;
        return ABI_OK;
    });
}

abi_status scene_set_active_camera(scene_handle scene, camera_handle camera_id) {
    return CApi::guarded([&]() -> abi_status {
        if (camera_id.bits == 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera handle is invalid");
        }
        Scene target;
        const abi_status status = CApi::lookup_scene(scene, target);
        if (status != ABI_OK) return status;
        std::uint64_t sdk_camera = 0;
        if (!CApi::object_registry().find_camera(camera_id.bits, scene.bits, sdk_camera)) {
            return CApi::fail(ABI_NOT_FOUND, "camera handle was not found in this scene");
        }
        Camera camera = target.camera(CameraId{sdk_camera});
        if (!camera) {
            CApi::object_registry().remove_camera(camera_id.bits);
            return CApi::fail(ABI_NOT_FOUND, "camera handle is stale");
        }
        return CApi::fail_status(target.set_active_camera(camera), "set_active_camera");
    });
}
