#include "ce_internal.h"

#include <utility>

using namespace Corona::Sdk;

namespace {

ce_pose to_ce_pose(const Pose& value) {
    return ce_pose{
        ce_vec3{value.position.x, value.position.y, value.position.z},
        ce_vec3{value.forward.x, value.forward.y, value.forward.z},
        ce_vec3{value.world_up.x, value.world_up.y, value.world_up.z},
        value.fov,
    };
}

Pose to_cpp_pose(const ce_pose& value) {
    Pose pose{};
    pose.position = ktm::fvec3{value.position.x, value.position.y, value.position.z};
    pose.forward = ktm::fvec3{value.forward.x, value.forward.y, value.forward.z};
    pose.world_up = ktm::fvec3{value.world_up.x, value.world_up.y, value.world_up.z};
    pose.fov = value.fov;
    return pose;
}

VisionSettings to_cpp_vision(const ce_vision_settings& value) {
    VisionSettings settings{};
    settings.render_mode = value.render_mode;
    settings.denoiser = value.denoiser;
    settings.denoise = value.denoise != 0;
    return settings;
}

ce_status find_camera(ce_scene scene_handle, ce_camera camera_handle, Scene& out_scene,
                      Camera& out_camera) {
    const ce_status status = CApi::lookup_scene(scene_handle, out_scene);
    if (status != CE_OK) return status;
    if (camera_handle.bits == 0) {
        return CApi::fail(CE_INVALID_ARGUMENT, "camera handle is invalid");
    }
    std::uint64_t sdk_camera = 0;
    if (!CApi::object_registry().find_camera(camera_handle.bits, scene_handle.bits, sdk_camera)) {
        return CApi::fail(CE_NOT_FOUND, "camera handle was not found in this scene");
    }
    out_camera = out_scene.camera(CameraId{sdk_camera});
    if (!out_camera) {
        CApi::object_registry().remove_camera(camera_handle.bits);
        return CApi::fail(CE_NOT_FOUND, "camera handle is stale");
    }
    return CE_OK;
}

}  // namespace

ce_status ce_camera_create(ce_scene scene_handle, const ce_camera_desc* desc,
                           ce_camera* out_camera) {
    return CApi::guarded([&]() -> ce_status {
        if (desc == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "camera descriptor is required");
        }
        if (out_camera == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "camera output is required");
        }
        *out_camera = ce_camera{0};
        const ce_status header_status =
            CApi::check_header(&desc->header, sizeof(ce_camera_desc));
        if (header_status != CE_OK) return header_status;

        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;

        CameraDesc camera_desc{};
        corona_camera_desc_default(&camera_desc);
        camera_desc.pose = to_cpp_pose(desc->pose);
        camera_desc.view.open = desc->view.open != 0;
        camera_desc.view.width = desc->view.width;
        camera_desc.view.height = desc->view.height;
        camera_desc.projection.near_plane = desc->projection.near_plane;
        camera_desc.projection.far_plane = desc->projection.far_plane;
        camera_desc.projection.mirrored = desc->projection.mirrored != 0;

        Result<Camera> created = scene.create_camera(camera_desc);
        if (!created) return CApi::fail_status(created.status(), "create_camera");
        Camera camera = std::move(created).value();
        std::uint64_t handle = 0;
        try {
            handle = CApi::object_registry().get_or_add_camera(scene_handle.bits,
                                                              camera.id().bits);
        } catch (...) {
            (void)scene.destroy_camera(camera);
            return CApi::fail(CE_INTERNAL, "camera registry allocation failed");
        }
        out_camera->bits = handle;
        return CE_OK;
    });
}

ce_status ce_camera_destroy(ce_scene scene_handle, ce_camera camera_handle) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        const Status destroyed = scene.destroy_camera(camera);
        if (destroyed == Status::Ok || destroyed == Status::StaleHandle ||
            destroyed == Status::NotFound) {
            CApi::object_registry().remove_camera(camera_handle.bits);
        }
        return CApi::fail_status(destroyed, "destroy_camera");
    });
}

ce_status ce_camera_get_pose(ce_scene scene_handle, ce_camera camera_handle,
                             ce_pose* out_pose) {
    return CApi::guarded([&]() -> ce_status {
        if (out_pose == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "camera pose output is required");
        }
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        *out_pose = to_ce_pose(camera.pose());
        return CE_OK;
    });
}

ce_status ce_camera_set_pose(ce_scene scene_handle, ce_camera camera_handle,
                             const ce_pose* pose) {
    return CApi::guarded([&]() -> ce_status {
        if (pose == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "camera pose is required");
        }
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        return CApi::fail_status(camera.set_pose(to_cpp_pose(*pose)), "camera set_pose");
    });
}

ce_status ce_camera_get_view(ce_scene scene_handle, ce_camera camera_handle,
                             ce_view* out_view) {
    return CApi::guarded([&]() -> ce_status {
        if (out_view == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "camera view output is required");
        }
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        const View view = camera.view();
        out_view->open = view.open ? 1 : 0;
        out_view->width = view.width;
        out_view->height = view.height;
        return CE_OK;
    });
}

ce_status ce_camera_set_view(ce_scene scene_handle, ce_camera camera_handle,
                             const ce_view* view) {
    return CApi::guarded([&]() -> ce_status {
        if (view == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "camera view is required");
        }
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        View value{};
        value.open = view->open != 0;
        value.width = view->width;
        value.height = view->height;
        return CApi::fail_status(camera.set_view(value), "camera set_view");
    });
}

ce_status ce_camera_get_projection(ce_scene scene_handle, ce_camera camera_handle,
                                   ce_projection* out_projection) {
    return CApi::guarded([&]() -> ce_status {
        if (out_projection == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "camera projection output is required");
        }
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        const Projection projection = camera.projection();
        out_projection->near_plane = projection.near_plane;
        out_projection->far_plane = projection.far_plane;
        out_projection->mirrored = projection.mirrored ? 1 : 0;
        return CE_OK;
    });
}

ce_status ce_camera_set_projection(ce_scene scene_handle, ce_camera camera_handle,
                                   const ce_projection* projection) {
    return CApi::guarded([&]() -> ce_status {
        if (projection == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "camera projection is required");
        }
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        Projection value{};
        value.near_plane = projection->near_plane;
        value.far_plane = projection->far_plane;
        value.mirrored = projection->mirrored != 0;
        return CApi::fail_status(camera.set_projection(value), "camera set_projection");
    });
}

ce_status ce_camera_set_vision(ce_scene scene_handle, ce_camera camera_handle,
                               const ce_vision_settings* settings) {
    return CApi::guarded([&]() -> ce_status {
        if (settings == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "vision settings are required");
        }
        if (settings->render_mode == nullptr || settings->denoiser == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "vision strings are required");
        }
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        return CApi::fail_status(camera.set_vision(to_cpp_vision(*settings)),
                                 "camera set_vision");
    });
}

ce_status ce_camera_set_vision_with_overrides(ce_scene scene_handle, ce_camera camera_handle,
                                              const ce_vision_settings* settings,
                                              const char* restir_settings,
                                              const char* reblur_settings) {
    return CApi::guarded([&]() -> ce_status {
        if (settings == nullptr || settings->render_mode == nullptr ||
            settings->denoiser == nullptr || restir_settings == nullptr ||
            reblur_settings == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "vision arguments are required");
        }
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        return CApi::fail_status(camera.set_vision(to_cpp_vision(*settings), restir_settings,
                                                  reblur_settings),
                                 "camera set_vision");
    });
}

ce_status ce_camera_vision_render_mode(ce_scene scene_handle, ce_camera camera_handle,
                                       char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        return CApi::copy_text(camera.vision().render_mode, buffer, inout_size);
    });
}

ce_status ce_camera_vision_denoiser(ce_scene scene_handle, ce_camera camera_handle,
                                    char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        return CApi::copy_text(camera.vision().denoiser, buffer, inout_size);
    });
}

ce_status ce_camera_vision_denoise(ce_scene scene_handle, ce_camera camera_handle,
                                   uint8_t* out_denoise) {
    return CApi::guarded([&]() -> ce_status {
        if (out_denoise == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "denoise output is required");
        }
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        *out_denoise = camera.vision().denoise ? 1 : 0;
        return CE_OK;
    });
}
