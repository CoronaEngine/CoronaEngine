#include "ce_internal.h"

using namespace Corona::Sdk;

ce_status ce_scene_request_screenshot(ce_scene scene_handle, const ce_screenshot_desc* desc,
                                      ce_screenshot* out_screenshot) {
    return CApi::guarded([&]() -> ce_status {
        if (desc == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "screenshot descriptor is required");
        }
        if (out_screenshot == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "screenshot output is required");
        }
        *out_screenshot = ce_screenshot{0};
        const ce_status header_status =
            CApi::check_header(&desc->header, sizeof(ce_screenshot_desc));
        if (header_status != CE_OK) return header_status;
        if (desc->path == nullptr || desc->timings_path == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "screenshot strings are required");
        }

        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;

        ScreenshotDesc screenshot{};
        corona_screenshot_desc_default(&screenshot);
        screenshot.path = desc->path;
        screenshot.render_frames = desc->render_frames;
        screenshot.warmup_frames = desc->warmup_frames;
        screenshot.timings_path = desc->timings_path;
        if (desc->camera.bits != 0) {
            std::uint64_t sdk_camera = 0;
            if (!CApi::object_registry().find_camera(desc->camera.bits, scene_handle.bits,
                                                     sdk_camera)) {
                return CApi::fail(CE_NOT_FOUND,
                                  "screenshot camera was not found in this scene");
            }
            screenshot.camera = CameraId{sdk_camera};
        }

        Result<ScreenshotId> created = scene.request_screenshot(screenshot);
        if (!created) return CApi::fail_status(created.status(), "request_screenshot");
        const ScreenshotId id = created.value();
        out_screenshot->bits =
            CApi::object_registry().add_screenshot(scene_handle.bits, id.bits);
        return CE_OK;
    });
}

ce_status ce_scene_screenshot_state(ce_scene scene_handle, ce_screenshot screenshot_handle,
                                    ce_screenshot_state* out_state) {
    return CApi::guarded([&]() -> ce_status {
        if (out_state == nullptr) {
            return CApi::fail(CE_INVALID_ARGUMENT, "screenshot state output is required");
        }
        if (screenshot_handle.bits == 0) {
            return CApi::fail(CE_INVALID_ARGUMENT, "screenshot handle is invalid");
        }
        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;
        std::uint64_t sdk_screenshot = 0;
        if (!CApi::object_registry().find_screenshot(screenshot_handle.bits,
                                                     scene_handle.bits, sdk_screenshot)) {
            return CApi::fail(CE_NOT_FOUND,
                              "screenshot handle was not found in this scene");
        }
        const ScreenshotState state = scene.screenshot_state(ScreenshotId{sdk_screenshot});
        out_state->done = state.done ? 1 : 0;
        out_state->ok = state.ok ? 1 : 0;
        out_state->status = static_cast<ce_status>(state.status);
        return CE_OK;
    });
}

ce_status ce_scene_screenshot_path(ce_scene scene_handle, ce_screenshot screenshot_handle,
                                   char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> ce_status {
        if (screenshot_handle.bits == 0) {
            return CApi::fail(CE_INVALID_ARGUMENT, "screenshot handle is invalid");
        }
        Scene scene;
        const ce_status scene_status = CApi::lookup_scene(scene_handle, scene);
        if (scene_status != CE_OK) return scene_status;
        std::uint64_t sdk_screenshot = 0;
        if (!CApi::object_registry().find_screenshot(screenshot_handle.bits,
                                                     scene_handle.bits, sdk_screenshot)) {
            return CApi::fail(CE_NOT_FOUND,
                              "screenshot handle was not found in this scene");
        }
        return CApi::copy_text(scene.screenshot_state(ScreenshotId{sdk_screenshot}).path,
                               buffer, inout_size);
    });
}
