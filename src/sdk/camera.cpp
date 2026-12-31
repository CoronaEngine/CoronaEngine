#include <CoronaEngine.h>

#include <ecs/structural_commands.h>
#include <core/shared_data_hub.h>
#include <systems/geometry/scene_commands.h>
#include <systems/optics/vision_settings.h>

#include "scene_state.h"
#include "../systems/common/vision_restir_settings.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <mutex>
#include <string>

namespace Corona::Sdk {

namespace {

/// Short, never held across a call that waits for the DAG boundary.
using detail::SceneGuard;

std::string lowercase(std::string_view text) {
    std::string value{text};
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

bool valid_render_mode(std::string_view mode) {
    const auto value = lowercase(mode);
    return value == "path_tracing" || value == "restir" || value == "ssat" ||
           value == "progressive_path_tracing";
}

bool valid_denoiser(std::string_view denoiser) {
    const auto value = lowercase(denoiser);
    return value == "scene" || value == "reblur" || value == "relax";
}

detail::CameraRecord* live_camera(detail::SceneState& state, CameraId id) {
    if (id.bits == 0) return nullptr;
    const auto index = static_cast<std::uint32_t>(id.bits & 0xffffffffu);
    const auto generation = static_cast<std::uint32_t>(id.bits >> 32);
    if (index == 0 || index > state.cameras.size()) return nullptr;
    auto& record = state.cameras[index - 1];
    if (!record || !record->alive) return nullptr;
    if (record->generation != generation) return nullptr;
    return record.get();
}

CameraId camera_id(std::size_t index, std::uint32_t generation) {
    return CameraId{make_handle(static_cast<std::uint32_t>(index), generation)};
}

Corona::CameraStateUpdateCommand view_command(std::uintptr_t handle, const View& view) {
    Corona::CameraStateUpdateCommand command{};
    command.camera_handle = handle;
    // ViewState also drives the window lifecycle; ViewSettings is the same rectangle without
    // touching it. The SDK's View always carries `open`, so it always takes the first branch.
    command.fields = Corona::CameraStateUpdateField::ViewState;
    command.view_open = view.open;
    command.view_x = 0;
    command.view_y = 0;
    command.view_width = std::max(view.width, 1);
    command.view_height = std::max(view.height, 1);
    command.move_speed = 1.0f;
    return command;
}

Corona::CameraStateUpdateCommand projection_command(std::uintptr_t handle,
                                                    const Projection& projection) {
    Corona::CameraStateUpdateCommand command{};
    command.camera_handle = handle;
    command.fields = Corona::CameraStateUpdateField::Projection;
    command.projection_x_sign = projection.mirrored ? -1.0f : 1.0f;
    command.near_plane = projection.near_plane;
    command.far_plane = projection.far_plane;
    return command;
}

}  // namespace

Result<Camera> Scene::create_camera(const CameraDesc& desc) {
    if (!impl_) return Status::ShuttingDown;
    {
        SceneGuard lock(impl_);
        if (!impl_->alive || impl_->scene_handle == 0) return Status::ShuttingDown;
    }

    auto record = std::make_unique<detail::CameraRecord>();

    Corona::Ecs::CreateCameraPayload payload{};
    const auto& pose = desc.pose;
    payload.camera.position = ktm::fvec3{pose.position.x, pose.position.y, pose.position.z};
    payload.camera.forward = ktm::fvec3{pose.forward.x, pose.forward.y, pose.forward.z};
    payload.camera.world_up = ktm::fvec3{pose.world_up.x, pose.world_up.y, pose.world_up.z};
    payload.camera.fov = pose.fov;
    payload.camera.width = static_cast<std::uint32_t>(std::max(desc.view.width, 1));
    payload.camera.height = static_cast<std::uint32_t>(std::max(desc.view.height, 1));
    payload.camera.aspect = static_cast<float>(std::max(desc.view.width, 1)) /
                            static_cast<float>(std::max(desc.view.height, 1));
    // The SDK has no surface concept: the host owns presentation. A camera follows the host's
    // default surface (the editor's main window) unless a host binds it to a camera-view window.
    payload.camera.window = {};
    payload.camera.follows_default_surface = true;
    // Seeding needs the device value the caller just built; reading it back from the registry
    // after creation would be a non-owner-thread access.
    const CameraDevice camera_device = payload.camera;
    record->handle = Corona::Ecs::request_create_camera(std::move(payload));
    if (record->handle == 0) return Status::Internal;

    auto& hub = Corona::SharedDataHub::instance();
    // Seed the first frame so a read between creation and the next Optics tick is not defaults.
    hub.seed_camera_snapshot(record->handle, camera_device);
    hub.enqueue_camera_state_update(view_command(record->handle, desc.view));

    record->projection = desc.projection;
    hub.enqueue_camera_state_update(projection_command(record->handle, desc.projection));
    record->alive = true;

    std::uint64_t camera_bits = 0;
    {
        SceneGuard lock(impl_);
        // The scene may have been destroyed while the structural command was waiting.
        if (!impl_->alive || impl_->scene_handle == 0) {
            hub.enqueue_camera_release({.camera_handle = record->handle});
            return Status::ShuttingDown;
        }

        if (!Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::AddCamera,
                                        record->handle)) {
            hub.enqueue_camera_release({.camera_handle = record->handle});
            return Status::NotReady;
        }

        const std::uint64_t index = impl_->cameras.size() + 1;
        const std::uint32_t generation = record->generation;
        camera_bits = camera_id(static_cast<std::size_t>(index), generation).bits;
        const auto handle = record->handle;
        impl_->cameras.push_back(std::move(record));
        // The engine auto-selects the first camera; mirror that so active_camera() answers
        // without reading the registry.
        if (impl_->active_camera == 0) impl_->active_camera = handle;
        changed(*impl_, "CameraChanged", {}, "created");
    }

    return Camera(impl_, CameraId{camera_bits});
}

Status Scene::destroy_camera(Camera camera) {
    if (!impl_) return Status::ShuttingDown;
    SceneGuard lock(impl_);
    if (!impl_->alive) return Status::ShuttingDown;
    if (!camera.scene_) return Status::NotFound;
    auto* record = live_camera(*impl_, camera.id_);
    if (record == nullptr) return Status::StaleHandle;

    if (!Corona::push_scene_command(impl_->scene_handle, Corona::SceneCommandKind::DestroyCamera,
                                    record->handle)) {
        return Status::NotReady;
    }
    Corona::SharedDataHub::instance().enqueue_camera_release({.camera_handle = record->handle});
    const auto removed = record->handle;
    record->alive = false;
    ++record->generation;
    // Mirror the engine's RemoveCamera rule: the next live camera takes over.
    if (impl_->active_camera == removed) {
        std::uintptr_t next = 0;
        for (const auto& candidate : impl_->cameras) {
            if (candidate && candidate->alive && candidate->handle != removed) {
                next = candidate->handle;
                break;
            }
        }
        impl_->active_camera = next;
    }
    changed(*impl_, "CameraChanged", {}, "destroyed");
    return Status::Ok;
}

Camera Scene::camera(CameraId id) const {
    if (!impl_) return Camera{};
    SceneGuard lock(impl_);
    if (!impl_->alive || live_camera(*impl_, id) == nullptr) return Camera{};
    return Camera(impl_, id);
}

std::size_t Scene::camera_count() const {
    if (!impl_) return 0;
    SceneGuard lock(impl_);
    if (!impl_->alive) return 0;
    std::size_t count = 0;
    for (const auto& record : impl_->cameras) {
        if (record && record->alive) ++count;
    }
    return count;
}

std::vector<Camera> Scene::cameras() const {
    std::vector<Camera> result;
    if (!impl_) return result;
    SceneGuard lock(impl_);
    if (!impl_->alive) return result;
    result.reserve(impl_->cameras.size());
    for (std::size_t i = 0; i < impl_->cameras.size(); ++i) {
        const auto& record = impl_->cameras[i];
        if (record && record->alive) {
            const std::uint64_t index = static_cast<std::uint64_t>(i) + 1;
            Camera camera(impl_,
                          CameraId{make_handle(static_cast<std::uint32_t>(index), record->generation)});
            result.push_back(std::move(camera));
        }
    }
    return result;
}
// ============================================================================
// Camera
// ============================================================================

Camera::Camera(std::shared_ptr<Scene::Impl> scene, CameraId id)
    : scene_(std::move(scene)), id_(id) {}

Camera::operator bool() const {
    if (!scene_) return false;
    SceneGuard lock(scene_);
    return live_camera(*scene_, id_) != nullptr;
}

CameraId Camera::id() const { return id_; }

Pose Camera::pose() const {
    if (!scene_) return Pose{};
    SceneGuard lock(scene_);
    const auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return Pose{};

    // Committed snapshot overlaid with pending commands: one view for every field.
    const auto view = Corona::SharedDataHub::instance().camera_view(record->handle);
    Pose result;
    result.position = ktm::fvec3{view.position.x, view.position.y, view.position.z};
    result.forward = ktm::fvec3{view.forward.x, view.forward.y, view.forward.z};
    result.world_up = ktm::fvec3{view.world_up.x, view.world_up.y, view.world_up.z};
    result.fov = view.fov;
    return result;
}

Status Camera::set_pose(const Pose& pose) {
    if (!scene_) return Status::ShuttingDown;
    SceneGuard lock(scene_);
    auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return Status::StaleHandle;

    Corona::CameraMoveCommand command{};
    command.camera_handle = record->handle;
    command.position = ktm::fvec3{pose.position.x, pose.position.y, pose.position.z};
    command.forward = ktm::fvec3{pose.forward.x, pose.forward.y, pose.forward.z};
    command.world_up = ktm::fvec3{pose.world_up.x, pose.world_up.y, pose.world_up.z};
    command.fov = pose.fov;
    Corona::SharedDataHub::instance().enqueue_camera_move(command);
    changed(*scene_, "CameraChanged", {}, "pose");
    return Status::Ok;
}

View Camera::view() const {
    if (!scene_) return View{};
    SceneGuard lock(scene_);
    const auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return View{};

    const auto view = Corona::SharedDataHub::instance().camera_view(record->handle);
    View result;
    result.open = view.view_open;
    result.width = static_cast<int>(view.view_width);
    result.height = static_cast<int>(view.view_height);
    return result;
}

Status Camera::set_view(const View& view) {
    if (!scene_) return Status::ShuttingDown;
    SceneGuard lock(scene_);
    auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return Status::StaleHandle;

    Corona::SharedDataHub::instance().enqueue_camera_state_update(
        view_command(record->handle, view));
    changed(*scene_, "CameraChanged", {}, "view");
    return Status::Ok;
}

Projection Camera::projection() const {
    if (!scene_) return Projection{};
    SceneGuard lock(scene_);
    const auto* record = live_camera(*scene_, id_);
    return record == nullptr ? Projection{} : record->projection;
}

Status Camera::set_projection(const Projection& projection) {
    if (!scene_) return Status::ShuttingDown;
    SceneGuard lock(scene_);
    auto* record = live_camera(*scene_, id_);
    if (record == nullptr || record->handle == 0) return Status::StaleHandle;
    if (!std::isfinite(projection.near_plane) || !std::isfinite(projection.far_plane) ||
        projection.near_plane <= 0.0f || projection.far_plane <= projection.near_plane) {
        return Status::InvalidArgument;
    }

    record->projection = projection;
    Corona::SharedDataHub::instance().enqueue_camera_state_update(
        projection_command(record->handle, projection));
    changed(*scene_, "CameraChanged", {}, "projection");
    return Status::Ok;
}

Status Camera::set_vision(const VisionSettings& settings) {
    return set_vision(settings, {}, {});
}

Status Camera::set_vision(const VisionSettings& settings, const std::string& restir_settings,
                          const std::string& reblur_settings, std::optional<bool> accumulation,
                          std::optional<bool> super_resolution, std::optional<bool> frame_generation) {
    if (!scene_) return Status::ShuttingDown;
    if (!valid_render_mode(settings.render_mode) || !valid_denoiser(settings.denoiser)) {
        return Status::InvalidArgument;
    }

    nlohmann::json restir, reblur;
    if (!restir_settings.empty()) {
        restir = nlohmann::json::parse(restir_settings, nullptr, false);
        if (!Corona::Systems::Vision::validate_restir_settings(restir).empty()) {
            return Status::InvalidArgument;
        }
    }
    if (!reblur_settings.empty()) {
        reblur = nlohmann::json::parse(reblur_settings, nullptr, false);
        if (!reblur.is_object()) return Status::InvalidArgument;
    }
    // Serialize the whole settings edit with scene snapshots, after validation.
    SceneGuard lock(scene_);
    const auto* record = live_camera(*scene_, id_);
    if (!record || !record->handle) return Status::StaleHandle;
    const auto handle = record->handle;
    using Corona::API::VisionSettingsFamily;
    if (restir.is_object()) Corona::API::set_vision_settings(VisionSettingsFamily::Restir, restir, handle);
    if (reblur.is_object()) Corona::API::set_vision_settings(VisionSettingsFamily::Reblur, reblur, handle);
    Corona::API::set_vision_render_mode(settings.render_mode, handle);
    Corona::API::set_vision_denoiser(settings.denoiser, handle);
    Corona::API::set_vision_denoise(settings.denoise, handle);
    if (accumulation.has_value()) Corona::API::set_vision_accumulation(*accumulation, handle);
    if (super_resolution || frame_generation) {
        CameraStateUpdateCommand command{};
        command.camera_handle = handle;
        if (super_resolution) {
            command.fields = command.fields | CameraStateUpdateField::VisionSuperResolution;
            command.vision_super_resolution = *super_resolution;
        }
        if (frame_generation) {
            command.fields = command.fields | CameraStateUpdateField::VisionFrameGeneration;
            command.vision_frame_generation = *frame_generation;
        }
        SharedDataHub::instance().enqueue_camera_state_update(std::move(command));
    }
    changed(*scene_, "CameraChanged", {}, "vision");
    return Status::Ok;
}

VisionSettings Camera::vision() const {
    VisionSettings settings;
    if (!scene_) return settings;
    SceneGuard lock(scene_);
    const auto* record = live_camera(*scene_, id_);
    if (!record || !record->handle) return settings;
    const auto handle = record->handle;
    settings.render_mode = Corona::API::get_vision_render_mode(handle);
    settings.denoiser = Corona::API::get_vision_denoiser(handle);
    settings.denoise = Corona::API::get_vision_denoise(handle);
    return settings;
}

std::string Camera::vision_parameters() const {
    if (!scene_) return "{}";
    SceneGuard lock(scene_);
    const auto* record = live_camera(*scene_, id_);
    if (!record || !record->handle) return "{}";
    const auto handle = record->handle;
    using namespace Corona::API;
    auto& hub = SharedDataHub::instance();
    const auto view = hub.camera_view(handle);
    const auto requested = [&](CameraVisionSetting setting, bool committed) {
        const auto pending = hub.requested_camera_vision(handle, setting);
        return pending ? pending->enabled : committed;
    };
    const auto& frame = view.vision_frame;
    return nlohmann::json{
        {"accumulation", get_requested_vision_accumulation(handle)},
        {"super_resolution", requested(CameraVisionSetting::SuperResolution, view.vision_super_resolution)},
        {"frame_generation", requested(CameraVisionSetting::FrameGeneration, view.vision_frame_generation)},
        {"frame", {{"render_width", frame.render_width}, {"render_height", frame.render_height},
                   {"output_width", frame.output_width}, {"output_height", frame.output_height},
                   {"frame_generation", frame.frame_generation}}},
        {"restir_settings", get_requested_vision_settings(VisionSettingsFamily::Restir, handle)},
        {"reblur_settings", get_requested_vision_settings(VisionSettingsFamily::Reblur, handle)},
        {"restir", get_effective_vision_settings(VisionSettingsFamily::Restir, handle)},
        {"reblur", get_vision_reblur_contexts(handle)},
    }.dump();
}

}  // namespace Corona::Sdk
