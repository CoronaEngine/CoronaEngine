#include "ce_internal.h"

#include <utility>
#include <vector>

using namespace Corona::Sdk;

namespace {

ce_vec3 to_ce_vec3(const ktm::fvec3& value) {
    return ce_vec3{value.x, value.y, value.z};
}

}  // namespace

ce_status ce_engine_scene_count(size_t* out_count) {
    return CApi::guarded([&]() -> ce_status {
        if (out_count == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "scene count output is required");
        }
        *out_count = CApi::scene_registry().count();
        return CE_OK;
    });
}

ce_status ce_engine_scene_at(size_t index, ce_scene* out_scene) {
    return CApi::guarded([&]() -> ce_status {
        if (out_scene == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "scene output is required");
        }
        std::uint64_t handle = 0;
        if (!CApi::scene_registry().at(index, handle)) {
            return CApi::fail(CE_NOT_FOUND, "scene index is out of range");
        }
        out_scene->bits = handle;
        return CE_OK;
    });
}

ce_status ce_scene_create(const ce_scene_desc* desc, ce_scene* out_scene) {
    return CApi::guarded([&]() -> ce_status {
        if (desc == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "scene descriptor is required");
        }
        if (out_scene == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "scene output is required");
        }
        *out_scene = ce_scene{0};
        const ce_status header_status = CApi::check_header(&desc->header, sizeof(ce_scene_desc));
        if (header_status != CE_OK) return header_status;
        if (desc->name == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "scene name is required");
        }

        SceneDesc scene_desc{};
        corona_scene_desc_default(&scene_desc);
        scene_desc.name = desc->name;

        Result<Scene> created = Engine::instance().create_scene(scene_desc);
        if (!created) return CApi::fail_status(created.status(), "create_scene");

        Scene scene = std::move(created).value();
        std::uint64_t handle = 0;
        try {
            handle = CApi::scene_registry().add(scene);
        } catch (...) {
            (void)Engine::instance().destroy_scene(scene);
            return CApi::fail(CE_INTERNAL, "scene registry allocation failed");
        }
        out_scene->bits = handle;
        return CE_OK;
    });
}

ce_status ce_scene_destroy(ce_scene scene) {
    return CApi::guarded([&]() -> ce_status {
        Scene target;
        const ce_status lookup = CApi::lookup_scene(scene, target);
        if (lookup != CE_OK) return lookup;
        const Status status = Engine::instance().destroy_scene(target);
        if (status != Status::Ok) return CApi::fail_status(status, "destroy_scene");
        Scene removed;
        (void)CApi::scene_registry().remove(scene.bits, removed);
        CApi::object_registry().remove_scene(scene.bits);
        return CE_OK;
    });
}

ce_status ce_scene_name(ce_scene scene, char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        return CApi::copy_text(target.name(), buffer, inout_size);
    });
}

ce_status ce_scene_set_name(ce_scene scene, const char* name) {
    return CApi::guarded([&]() -> ce_status {
        if (name == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "scene name is required");
        }
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        return CApi::fail_status(target.set_name(name), "scene set_name");
    });
}

ce_status ce_scene_revision(ce_scene scene, uint64_t* out_revision) {
    return CApi::guarded([&]() -> ce_status {
        if (out_revision == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "revision output is required");
        }
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        *out_revision = target.revision();
        return CE_OK;
    });
}

ce_status ce_scene_set_enabled(ce_scene scene, uint8_t enabled) {
    return CApi::guarded([&]() -> ce_status {
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        return CApi::fail_status(target.set_enabled(enabled != 0), "scene set_enabled");
    });
}

ce_status ce_scene_enabled(ce_scene scene, uint8_t* out_enabled) {
    return CApi::guarded([&]() -> ce_status {
        if (out_enabled == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "enabled output is required");
        }
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        *out_enabled = target.enabled() ? 1 : 0;
        return CE_OK;
    });
}

ce_status ce_scene_set_simulation_enabled(ce_scene scene, uint8_t enabled) {
    return CApi::guarded([&]() -> ce_status {
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        return CApi::fail_status(target.set_simulation_enabled(enabled != 0),
                                 "scene set_simulation_enabled");
    });
}

ce_status ce_scene_simulation_enabled(ce_scene scene, uint8_t* out_enabled) {
    return CApi::guarded([&]() -> ce_status {
        if (out_enabled == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "simulation enabled output is required");
        }
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        *out_enabled = target.simulation_enabled() ? 1 : 0;
        return CE_OK;
    });
}

ce_status ce_scene_bounds(ce_scene scene, ce_aabb* out_bounds) {
    return CApi::guarded([&]() -> ce_status {
        if (out_bounds == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "bounds output is required");
        }
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        const Aabb bounds = target.bounds();
        out_bounds->min = to_ce_vec3(bounds.min);
        out_bounds->max = to_ce_vec3(bounds.max);
        return CE_OK;
    });
}

ce_status ce_scene_assets(ce_scene scene, ce_asset_summary* out_summary) {
    return CApi::guarded([&]() -> ce_status {
        if (out_summary == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "asset summary output is required");
        }
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        const AssetSummary summary = target.assets();
        out_summary->ready = summary.ready;
        out_summary->loading = summary.loading;
        out_summary->failed = summary.failed;
        return CE_OK;
    });
}

ce_status ce_scene_actor_count(ce_scene scene, size_t* out_count) {
    return CApi::guarded([&]() -> ce_status {
        if (out_count == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "actor count output is required");
        }
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        *out_count = target.actor_count();
        return CE_OK;
    });
}

ce_status ce_scene_actor_at(ce_scene scene, size_t index, ce_actor* out_actor) {
    return CApi::guarded([&]() -> ce_status {
        if (out_actor == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "actor output is required");
        }
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        const std::vector<Actor> actors = target.actors();
        if (index >= actors.size()) {
            return CApi::fail(CE_NOT_FOUND, "actor index is out of range");
        }
        out_actor->bits =
            CApi::object_registry().get_or_add_actor(scene.bits, actors[index].id().bits);
        return CE_OK;
    });
}

ce_status ce_scene_set_active_camera(ce_scene scene, ce_camera camera_handle) {
    return CApi::guarded([&]() -> ce_status {
        if (camera_handle.bits == 0) {
            return CApi::fail(CE_INVALID_ARGUMENT, "camera handle is invalid");
        }
        Scene target;
        const ce_status status = CApi::lookup_scene(scene, target);
        if (status != CE_OK) return status;
        std::uint64_t sdk_camera = 0;
        if (!CApi::object_registry().find_camera(camera_handle.bits, scene.bits, sdk_camera)) {
            return CApi::fail(CE_NOT_FOUND, "camera handle was not found in this scene");
        }
        Camera camera = target.camera(CameraId{sdk_camera});
        if (!camera) {
            CApi::object_registry().remove_camera(camera_handle.bits);
            return CApi::fail(CE_NOT_FOUND, "camera handle is stale");
        }
        return CApi::fail_status(target.set_active_camera(camera), "set_active_camera");
    });
}
