#include "vision_camera_adapter.h"
#include "vision_camera_state.h"

#include <cstdlib>

#include "base/mgr/pipeline.h"
#include "base/sensor/sensor.h"
#include "base/sensor/light_field_types.h"

namespace Corona::Systems::Vision {

void sync_vision_camera(::vision::Pipeline& pipeline, const CameraDevice& camera) {
    sync_vision_camera(pipeline, camera, camera.width, camera.height);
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
    if (auto* lf = dynamic_cast<::vision::ILightFieldFrameBuffer*>(pipeline.frame_buffer())) {
        lf->set_camera_projection(state.fov_y, camera.projection_x_sign < 0.f);
    }

    // Realtime denoisers reproject pose changes using the previous full camera
    // matrices. Accumulation averages fixed pixels and must start over. Every
    // projection change (including a reflected X axis or clip range) invalidates
    // both histories, even when the field of view itself has not changed.
    invalidate |= change.projection ||
        (change.pose && pipeline.frame_buffer()->enable_accumulation());
    sensor->update_device_data();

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
