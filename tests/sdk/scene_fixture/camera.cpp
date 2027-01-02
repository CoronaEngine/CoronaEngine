#include <abi/bindings/data.h>
#include "internal.h"

#include <utility>

using namespace Corona::Sdk;

namespace {

pose_data to_abi_pose(const Pose& value) {
    return pose_data{
        vec3{value.position.x, value.position.y, value.position.z},
        vec3{value.forward.x, value.forward.y, value.forward.z},
        vec3{value.world_up.x, value.world_up.y, value.world_up.z},
        value.fov,
    };
}

Pose to_cpp_pose(const pose_data& value) {
    Pose pose{};
    pose.position = ktm::fvec3{value.position.x, value.position.y, value.position.z};
    pose.forward = ktm::fvec3{value.forward.x, value.forward.y, value.forward.z};
    pose.world_up = ktm::fvec3{value.world_up.x, value.world_up.y, value.world_up.z};
    pose.fov = value.fov;
    return pose;
}

VisionSettings to_cpp_vision(const vision_settings& value) {
    VisionSettings settings{};
    settings.render_mode = value.render_mode;
    settings.denoiser = value.denoiser;
    settings.denoise = value.denoise != 0;
    return settings;
}

abi_status find_camera(scene_handle scene_id, camera_handle camera_id, Scene& out_scene,
                      Camera& out_camera) {
    const abi_status status = CApi::lookup_scene(scene_id, out_scene);
    if (status != ABI_OK) return status;
    if (camera_id.bits == 0) {
        return CApi::fail(ABI_INVALID_ARGUMENT, "camera handle is invalid");
    }
    std::uint64_t sdk_camera = 0;
    if (!CApi::object_registry().find_camera(camera_id.bits, scene_id.bits, sdk_camera)) {
        return CApi::fail(ABI_NOT_FOUND, "camera handle was not found in this scene");
    }
    out_camera = out_scene.camera(CameraId{sdk_camera});
    if (!out_camera) {
        CApi::object_registry().remove_camera(camera_id.bits);
        return CApi::fail(ABI_NOT_FOUND, "camera handle is stale");
    }
    return ABI_OK;
}

}  // namespace

abi_status camera_create(scene_handle scene_id, const camera_desc* desc,
                           camera_handle* out_camera) {
    return CApi::guarded([&]() -> abi_status {
        if (desc == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera descriptor is required");
        }
        if (out_camera == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera output is required");
        }
        *out_camera = camera_handle{0};
        const abi_status header_status =
            CApi::check_header(&desc->header, sizeof(camera_desc));
        if (header_status != ABI_OK) return header_status;

        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;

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
            handle = CApi::object_registry().get_or_add_camera(scene_id.bits,
                                                              camera.id().bits);
        } catch (...) {
            (void)scene.destroy_camera(camera);
            return CApi::fail(ABI_INTERNAL, "camera registry allocation failed");
        }
        out_camera->bits = handle;
        return ABI_OK;
    });
}

abi_status camera_destroy(scene_handle scene_id, camera_handle camera_id) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        const Status destroyed = scene.destroy_camera(camera);
        if (destroyed == Status::Ok || destroyed == Status::StaleHandle ||
            destroyed == Status::NotFound) {
            CApi::object_registry().remove_camera(camera_id.bits);
        }
        return CApi::fail_status(destroyed, "destroy_camera");
    });
}

abi_status camera_get_pose(scene_handle scene_id, camera_handle camera_id,
                             pose_data* out_pose) {
    return CApi::guarded([&]() -> abi_status {
        if (out_pose == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera pose output is required");
        }
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        *out_pose = to_abi_pose(camera.pose());
        return ABI_OK;
    });
}

abi_status camera_set_pose(scene_handle scene_id, camera_handle camera_id,
                             const pose_data* pose) {
    return CApi::guarded([&]() -> abi_status {
        if (pose == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera pose is required");
        }
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        return CApi::fail_status(camera.set_pose(to_cpp_pose(*pose)), "camera set_pose");
    });
}

abi_status camera_get_view(scene_handle scene_id, camera_handle camera_id,
                             view_data* out_view) {
    return CApi::guarded([&]() -> abi_status {
        if (out_view == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera view output is required");
        }
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        const View view = camera.view();
        out_view->open = view.open ? 1 : 0;
        out_view->width = view.width;
        out_view->height = view.height;
        return ABI_OK;
    });
}

abi_status camera_set_view(scene_handle scene_id, camera_handle camera_id,
                             const view_data* view) {
    return CApi::guarded([&]() -> abi_status {
        if (view == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera view is required");
        }
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        View value{};
        value.open = view->open != 0;
        value.width = view->width;
        value.height = view->height;
        return CApi::fail_status(camera.set_view(value), "camera set_view");
    });
}

abi_status camera_get_projection(scene_handle scene_id, camera_handle camera_id,
                                   projection_data* out_projection) {
    return CApi::guarded([&]() -> abi_status {
        if (out_projection == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera projection output is required");
        }
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        const Projection projection = camera.projection();
        out_projection->near_plane = projection.near_plane;
        out_projection->far_plane = projection.far_plane;
        out_projection->mirrored = projection.mirrored ? 1 : 0;
        return ABI_OK;
    });
}

abi_status camera_set_projection(scene_handle scene_id, camera_handle camera_id,
                                   const projection_data* projection) {
    return CApi::guarded([&]() -> abi_status {
        if (projection == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "camera projection is required");
        }
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        Projection value{};
        value.near_plane = projection->near_plane;
        value.far_plane = projection->far_plane;
        value.mirrored = projection->mirrored != 0;
        return CApi::fail_status(camera.set_projection(value), "camera set_projection");
    });
}

abi_status camera_set_vision(scene_handle scene_id, camera_handle camera_id,
                               const vision_settings* settings) {
    return CApi::guarded([&]() -> abi_status {
        if (settings == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "vision settings are required");
        }
        if (settings->render_mode == nullptr || settings->denoiser == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "vision strings are required");
        }
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        return CApi::fail_status(camera.set_vision(to_cpp_vision(*settings)),
                                 "camera set_vision");
    });
}

abi_status camera_set_vision_with_overrides(scene_handle scene_id, camera_handle camera_id,
                                              const vision_settings* settings,
                                              const reflection_value* restir_settings,
                                              const reflection_value* reblur_settings) {
    return CApi::guarded([&]() -> abi_status {
        if (settings == nullptr || settings->render_mode == nullptr ||
            settings->denoiser == nullptr || restir_settings == nullptr ||
            reblur_settings == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "vision arguments are required");
        }
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        return CApi::fail_status(camera.set_vision(to_cpp_vision(*settings), Corona::Abi::settings(*restir_settings),
                                                  Corona::Abi::settings(*reblur_settings)),
                                 "camera set_vision");
    });
}

abi_status camera_vision_render_mode(scene_handle scene_id, camera_handle camera_id,
                                       char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        return CApi::copy_text(camera.vision().render_mode, buffer, inout_size);
    });
}

abi_status camera_vision_denoiser(scene_handle scene_id, camera_handle camera_id,
                                    char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        return CApi::copy_text(camera.vision().denoiser, buffer, inout_size);
    });
}

abi_status camera_vision_denoise(scene_handle scene_id, camera_handle camera_id,
                                   uint8_t* out_denoise) {
    return CApi::guarded([&]() -> abi_status {
        if (out_denoise == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "denoise output is required");
        }
        Scene scene;
        Camera camera;
        const abi_status status = find_camera(scene_id, camera_id, scene, camera);
        if (status != ABI_OK) return status;
        *out_denoise = camera.vision().denoise ? 1 : 0;
        return ABI_OK;
    });
}
