#pragma once

#include <corona/shared_data_hub.h>

#include <algorithm>
#include <utility>

namespace Corona::Systems {

// Called by the Optics owner. A retained authority also rejects a drained
// command if its numeric storage address has since been reused by a new scene.
inline bool apply_camera_viewport_update(SharedDataHub& hub, const CameraStateUpdateCommand& update) {
    std::unique_lock<std::mutex> lease;
    if (update.authority) {
        lease = std::unique_lock(update.authority->mutex);
        if (!update.authority->active) return false;
    }
    auto storage = Corona::Ecs::all_components<Corona::CameraDevice>();
    {
        auto camera = Corona::Ecs::try_get<Corona::CameraDevice>(update.camera_handle);
        if (!camera) return false;
        camera->surface = update.surface;
        camera->follows_default_surface = false;
        camera->view_open = update.view_open;
        camera->viewport_rect_active = true;
        camera->view_x = update.view_x;
        camera->view_y = update.view_y;
        camera->view_width = update.view_width;
        camera->view_height = update.view_height;
        camera->width = static_cast<std::uint32_t>(std::max(update.render_width, 1));
        camera->height = static_cast<std::uint32_t>(std::max(update.render_height, 1));
        camera->aspect = static_cast<float>(camera->width) / static_cast<float>(camera->height);
    }
    if (update.surface && !update.view_open) {
        // The live embedded viewport owns this surface. A retired command must
        // never detach another camera, even when its old handle no longer exists.
        std::vector<std::uintptr_t> obsolete;
        for (auto camera_it = storage.cbegin(); camera_it != storage.cend(); ++camera_it) {
            const auto handle = camera_it.id();
            const auto& camera = *camera_it;
            if (handle != update.camera_handle && camera.surface == update.surface && !camera.view_open)
                obsolete.push_back(handle);
        }
        for (const auto handle : obsolete) {
            if (auto camera = Corona::Ecs::try_get<Corona::CameraDevice>(handle)) {
                if (camera->surface == update.surface && !camera->view_open) {
                    camera->surface = nullptr;
                    camera->follows_default_surface = false;
                }
            }
        }
    }
    return true;
}

}  // namespace Corona::Systems
