#include "vision_camera_adapter.h"
#include "vision_camera_state.h"

#include <cstdlib>

#include "base/mgr/pipeline.h"
#include "base/sensor/sensor.h"

namespace Corona::Systems::Vision {

void sync_vision_camera(::vision::Pipeline& pipeline, const CameraDevice& camera) {
    sync_vision_camera(pipeline, camera, camera.width, camera.height);
    // Scene setup may use the sensor before the first render submission.
    pipeline.scene().sensor()->update_device_data();
}

void sync_vision_camera(::vision::Pipeline& pipeline, const CameraDevice& camera, unsigned width, unsigned height) {
    auto& sensor = pipeline.scene().sensor();
    auto state = make_vision_camera_state(camera);
    state.resolution = ocarina::make_uint2(std::max(width, 1u), std::max(height, 1u));
    bool invalidate = false;
    if (ocarina::any(pipeline.resolution() != state.resolution)) {
        pipeline.change_resolution(state.resolution);
        invalidate = true;
    }

    const auto change = sensor->set_external_camera(
        state.camera_to_world, state.camera_to_screen, state.resolution,
        state.fov_y, state.near_plane, state.far_plane);

    // Realtime denoisers reproject pose changes using the previous full camera
    // matrices. Accumulation averages fixed pixels and must start over. Every
    // projection change (including a reflected X axis or clip range) invalidates
    // both histories, even when the field of view itself has not changed.
    invalidate |= change.projection ||
        (change.pose && pipeline.frame_buffer()->enable_accumulation());
    // Pipeline::upload_data stages the current and previous matrices together
    // on the render stream before each real frame, including offline subframes.

    if ((change.pose || change.projection || invalidate) &&
        std::getenv("CORONA_VISION_CAMERA_LOG") != nullptr) {
        OC_INFO_FORMAT("Vision camera synchronized frame_index={} resolution=({}, {}) "
                       "position=({}, {}, {}) fov={} projection_x_sign={} clip=({}, {}) "
                       "pose_changed={} invalidated={}",
                       pipeline.frame_index(), state.resolution.x, state.resolution.y,
                       camera.position.x, camera.position.y, camera.position.z,
                       state.fov_y, camera.projection_x_sign,
                       state.near_plane, state.far_plane, change.pose, invalidate);
    }
    if (invalidate) pipeline.invalidate();
}

}  // namespace Corona::Systems::Vision
