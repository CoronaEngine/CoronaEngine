#include "internal.h"

using namespace Corona::Sdk;

abi_status scene_request_screenshot(scene_handle scene_id, const screenshot_desc* desc,
                                      screenshot_handle* out_screenshot) {
    return CApi::guarded([&]() -> abi_status {
        if (desc == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "screenshot descriptor is required");
        }
        if (out_screenshot == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "screenshot output is required");
        }
        *out_screenshot = screenshot_handle{0};
        const abi_status header_status =
            CApi::check_header(&desc->header, sizeof(screenshot_desc));
        if (header_status != ABI_OK) return header_status;
        if (desc->path == nullptr || desc->timings_path == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "screenshot strings are required");
        }

        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;

        ScreenshotDesc screenshot{};
        corona_screenshot_desc_default(&screenshot);
        screenshot.path = desc->path;
        screenshot.render_frames = desc->render_frames;
        screenshot.warmup_frames = desc->warmup_frames;
        screenshot.timings_path = desc->timings_path;
        if (desc->camera.bits != 0) {
            std::uint64_t sdk_camera = 0;
            if (!CApi::object_registry().find_camera(desc->camera.bits, scene_id.bits,
                                                     sdk_camera)) {
                return CApi::fail(ABI_NOT_FOUND,
                                  "screenshot camera was not found in this scene");
            }
            screenshot.camera = CameraId{sdk_camera};
        }

        Result<ScreenshotId> created = scene.request_screenshot(screenshot);
        if (!created) return CApi::fail_status(created.status(), "request_screenshot");
        const ScreenshotId id = created.value();
        out_screenshot->bits =
            CApi::object_registry().add_screenshot(scene_id.bits, id.bits);
        return ABI_OK;
    });
}

abi_status scene_screenshot_state(scene_handle scene_id, screenshot_handle screenshot_id,
                                    screenshot_state* out_state) {
    return CApi::guarded([&]() -> abi_status {
        if (out_state == nullptr) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "screenshot state output is required");
        }
        if (screenshot_id.bits == 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "screenshot handle is invalid");
        }
        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;
        std::uint64_t sdk_screenshot = 0;
        if (!CApi::object_registry().find_screenshot(screenshot_id.bits,
                                                     scene_id.bits, sdk_screenshot)) {
            return CApi::fail(ABI_NOT_FOUND,
                              "screenshot handle was not found in this scene");
        }
        const ScreenshotState state = scene.screenshot_state(ScreenshotId{sdk_screenshot});
        out_state->done = state.done ? 1 : 0;
        out_state->ok = state.ok ? 1 : 0;
        out_state->status = static_cast<abi_status>(state.status);
        return ABI_OK;
    });
}

abi_status scene_screenshot_path(scene_handle scene_id, screenshot_handle screenshot_id,
                                   char* buffer, size_t* inout_size) {
    return CApi::guarded([&]() -> abi_status {
        if (screenshot_id.bits == 0) {
            return CApi::fail(ABI_INVALID_ARGUMENT, "screenshot handle is invalid");
        }
        Scene scene;
        const abi_status scene_status = CApi::lookup_scene(scene_id, scene);
        if (scene_status != ABI_OK) return scene_status;
        std::uint64_t sdk_screenshot = 0;
        if (!CApi::object_registry().find_screenshot(screenshot_id.bits,
                                                     scene_id.bits, sdk_screenshot)) {
            return CApi::fail(ABI_NOT_FOUND,
                              "screenshot handle was not found in this scene");
        }
        return CApi::copy_text(scene.screenshot_state(ScreenshotId{sdk_screenshot}).path,
                               buffer, inout_size);
    });
}
