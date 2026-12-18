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

ce_status find_camera(ce_scene scene_handle, ce_camera camera_handle, Scene& out_scene,
                      Camera& out_camera) {
    const ce_status status = CApi::lookup_scene(scene_handle, out_scene);
    if (status != CE_OK) return status;
    if (camera_handle.bits == 0) {
        return CApi::fail(CE_INVALID_ARGUMENT, "camera handle is invalid");
    }
    out_camera = out_scene.camera(CameraId{camera_handle.bits});
    if (!out_camera) return CApi::fail(CE_NOT_FOUND, "camera handle was not found");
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
        out_camera->bits = camera.id().bits;
        return CE_OK;
    });
}

ce_status ce_camera_destroy(ce_scene scene_handle, ce_camera camera_handle) {
    return CApi::guarded([&]() -> ce_status {
        Scene scene;
        Camera camera;
        const ce_status status = find_camera(scene_handle, camera_handle, scene, camera);
        if (status != CE_OK) return status;
        return CApi::fail_status(scene.destroy_camera(camera), "destroy_camera");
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
