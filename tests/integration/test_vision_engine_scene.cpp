#include "vision/vision_shared_buffer.h"
#include <ecs/structural_commands.h>
#include <systems/optics/optics_system.h>
#include <systems/geometry/geometry_system.h>
#include <systems/common/image/image_reader.h>
#include <resource/resource_cache.h>
#include <systems/optics/camera_viewport_updates.h>
#include <systems/optics/optics_commands.h>
#include <systems/optics/vision_settings.h>
#include "base/mgr/global.h"
#include "base/mgr/pipeline.h"
#include "base/scattering/material.h"
#include "base/illumination/light.h"
#include "base/sensor/sensor.h"
#include "hotfix/module_interface.h"
#include "vision/vision_camera_adapter.h"
#include "vision/vision_geometry_adapter.h"
#include "vision/vision_light_adapter.h"
#include "vision/vision_material_adapter.h"
#include <resource/resource_manager.h>
#include <resource/types/image.h>
#include <resource/types/scene.h>
#include <nlohmann/json.hpp>
#include "vision/vision_zero_copy_bridge.h"
#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <iomanip>
#include <sstream>
#include <string_view>
#include <chrono>
#include <limits>
#include <optional>
#include <array>

void check_motion_visibility_history(vision::Pipeline& pipeline);
void check_principled_sample_classification(vision::Pipeline& pipeline);

namespace Corona::Systems {
struct VisionEngineSceneTest {
    static void expect(bool value, const char* message) {
        if (!value) throw std::runtime_error(message);
    }
    static std::uintptr_t create_test_camera() {
        auto& hub = SharedDataHub::instance();
        Corona::Ecs::CreateCameraPayload payload{};
        const auto handle = Corona::Ecs::create_camera_entity(payload);
        hub.seed_camera_snapshot(handle, payload.camera);
        return handle;
    }
    static void destroy_test_camera(std::uintptr_t handle) {
        auto& hub = SharedDataHub::instance();
        hub.clear_camera_state_updates(handle);
        hub.remove_camera_snapshot_row(handle);
        Corona::Ecs::destroy(handle);
    }
    static void check_window_routing() {
        CameraDevice camera{};
        camera.view_x = 24;
        camera.view_y = 12;
        camera.view_width = 600;
        camera.view_height = 400;
        constexpr CameraPresentation fill{0, 0, 1920, 1080, false};
        camera.viewport_rect_active = false;
        camera.view_open = false;
        expect(camera_presentation(camera, 1920, 1080) == fill, "implicit viewport should fill the window");
        camera.viewport_rect_active = true;
        expect(camera_presentation(camera, 1920, 1080) == CameraPresentation{24, 12, 600, 400, true},
               "web camera lost its viewport");
        camera.view_x = camera.view_y = -5;
        expect(camera_presentation(camera, 600, 400) == CameraPresentation{0, 0, 600, 400, true},
               "matching extent lost explicit placement or negative origin was not clamped");
        camera.view_open = true;
        expect(camera_presentation(camera, 1920, 1080) == fill, "independent camera should fill its window");
        camera.view_open = false;
        camera.view_width = 0;
        expect(camera_presentation(camera, 1920, 1080) == fill, "empty viewport should fall back to fill");

        OpticsSystem optics;
        const auto first = create_test_camera();
        const auto second = create_test_camera();
        Corona::Ecs::CreateScenePayload payload{};
        payload.scene.camera_handles = {first, second};
        payload.scene.active_camera_handle = first;
        const auto scene = Corona::Ecs::create_scene_entity(std::move(payload));
        const WindowInfo main{{41, 1}, nullptr, true, {640, 360, 1280, 720, 0, 0, true}};
        WindowInfo other{{42, 2}, nullptr, false, {400, 300, 800, 600, 0, 0, true}};
        optics.window_opened(main);
        optics.window_opened(other);
        expect(optics.set_camera_window(second, other.key), "secondary camera assignment failed");
        optics.apply_camera_and_transform_updates();
        auto& hub = SharedDataHub::instance();
        expect(hub.camera_row(first)->window == main.key && hub.camera_row(first)->width == 1280 &&
               hub.camera_row(second)->window == other.key && hub.camera_row(second)->width == 800,
               "camera did not follow its own physical extent");
        other.geometry.pixel_width = 900;
        optics.window_changed(other);
        optics.apply_camera_and_transform_updates();
        expect(hub.camera_row(first)->width == 1280 && hub.camera_row(second)->width == 900,
               "secondary resize replaced the default camera route");
        WindowClose close;
        const auto old = other.key;
        expect(optics.set_camera_window(second, old), "delayed camera command rejected too early");
        optics.window_closing(old, close);
        ++other.key.generation;
        optics.window_opened(other);
        optics.apply_camera_and_transform_updates();
        expect(!hub.camera_row(second)->window && !optics.set_camera_window(second, old) &&
               hub.default_surface()->window == main.key, "old generation claimed a recycled window");
        expect(optics.set_camera_window(second, other.key), "new generation refused");
        optics.apply_camera_and_transform_updates();
        expect(hub.camera_row(second)->window == other.key, "replacement route did not apply");
        optics.window_closing(other.key, close);
        optics.window_closing(main.key, close);
        optics.apply_camera_and_transform_updates();
        expect(!hub.default_surface() && !hub.camera_row(first)->window && !hub.camera_row(second)->window,
               "camera retained a retired window");
        Corona::Ecs::destroy(scene);
        destroy_test_camera(first);
        destroy_test_camera(second);
    }

    static void check_camera_command_snapshots() {
        auto& hub = SharedDataHub::instance();
        const auto camera = create_test_camera();
        const auto other = create_test_camera();
        const auto before = hub.camera_row(camera);
        Corona::API::set_vision_render_mode("restir", camera);
        Corona::API::set_vision_denoise(false, camera);
        Corona::API::set_vision_denoiser("relax", camera);
        Corona::API::set_vision_accumulation(true, camera);
        Corona::API::set_vision_stable_planes(false, camera);
        CameraMoveCommand move;
        move.camera_handle = camera;
        move.position = {1.f, 2.f, -3.f};
        move.forward = {0.f, 0.f, 1.f};
        move.world_up = {0.f, 1.f, 0.f};
        move.fov = 55.f;
        hub.enqueue_camera_move(move);
        expect(Corona::API::get_vision_render_mode(camera) == "restir" &&
                   hub.camera_row(camera)->vision_render_mode == CameraVisionRenderMode::PathTracing,
               "pending mode must be visible without changing the committed snapshot");

        // Exercise the production command/publication boundary without a GPU.
        OpticsSystem system;
        system.apply_camera_and_transform_updates();
        const auto committed = hub.camera_row(camera);
        expect(committed && committed->vision_render_mode == CameraVisionRenderMode::ReSTIR &&
                   !committed->vision_denoise && committed->vision_denoiser == CameraVisionDenoiser::ReLAX &&
                   committed->vision_accumulation && !committed->vision_stable_planes &&
                   committed->position.x == 1.f && committed->position.y == 2.f && committed->fov == 55.f,
               "Optics must publish applied settings and pose before rendering");
        expect(Corona::API::get_vision_render_mode(camera) == "restir" &&
                   !Corona::API::get_requested_vision_denoise(camera) &&
                   Corona::API::get_requested_vision_denoiser(camera) == "relax" &&
                   Corona::API::get_requested_vision_accumulation(camera) &&
                   !Corona::API::get_requested_vision_stable_planes(camera),
               "acknowledged getters must retain applied settings after pending commands are drained");
        expect(!hub.requested_camera_vision(camera, Corona::CameraVisionSetting::Denoise) &&
                   !hub.requested_camera_vision(camera, Corona::CameraVisionSetting::Denoiser) &&
                   !hub.requested_camera_vision(camera, Corona::CameraVisionSetting::Accumulation) &&
                   !hub.requested_camera_vision(camera, Corona::CameraVisionSetting::StablePlanes) &&
                   hub.drain_camera_state_updates().empty() && hub.drain_camera_moves().empty(),
               "the command boundary must consume updates and retire their acknowledged requests");
        expect(before->vision_render_mode == CameraVisionRenderMode::PathTracing && before->vision_denoise &&
                   hub.camera_row(other)->vision_render_mode == CameraVisionRenderMode::PathTracing,
               "publication must preserve previous snapshot values and unrelated cameras");
        hub.enqueue_camera_release({camera});
        system.apply_camera_and_transform_updates();
        expect(!hub.camera_row(camera) && hub.camera_row(other).has_value(),
               "the next published snapshot must remove released cameras");
        destroy_test_camera(other);
    }
    static void check_atmospheric_lighting_state() {
        EnvironmentDevice env{};
        env.sun_position = {0.f, 0.f, 2.f};
        env.sun_intensity = 0.f;
        env.sky_intensity = 3.f;
        const auto sky = Vision::make_vision_lighting_state(env);
        expect(sky.mode == Vision::VisionLightingMode::Atmosphere && sky.sky_intensity == 3.f &&
                   sky.sun_direction == std::array<float, 3>{0.f, 0.f, 1.f},
               "sky-only lighting must retain the transformed sun direction and sky scale");
        env.sky_intensity = 4.f;
        expect(Vision::make_vision_lighting_state(env) != sky, "sky intensity changes must reach the lighting update");
        env.sky_intensity = 3.f;
        env.sun_position.z = -2.f;
        expect(Vision::make_vision_lighting_state(env) != sky, "moving a disabled sun must update an active sky");
        env.sky_intensity = 0.f;
        expect(Vision::vision_lighting_mode(env) == Vision::VisionLightingMode::None, "zero sky must disable the atmosphere");
        env.sky_intensity = 3.f;
        env.authored_lighting = std::make_shared<const nlohmann::json>(nlohmann::json::object());
        expect(Vision::vision_lighting_mode(env) == Vision::VisionLightingMode::Authored,
               "authored lighting must take precedence over the procedural sky");
    }
    static void check_mode_api() {
        auto& hub = SharedDataHub::instance();
        const auto handle = create_test_camera();
        expect(Corona::API::get_vision_denoise(handle),
               "new camera denoise must retain its enabled default");
        expect(Corona::API::get_requested_vision_denoise(handle) &&
                   !hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoise).has_value(),
               "new cameras must have no retained denoise request");
        // Exercise queued false -> true transitions independently of defaults.
        { auto camera = Corona::find_camera(handle); camera->vision_denoise = false; }
        hub.publish_camera_snapshot();
        Corona::API::set_vision_render_mode("ReSTIR", handle);
        auto updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].camera_handle == handle &&
                   updates[0].vision_render_mode == CameraVisionRenderMode::ReSTIR &&
                   updates[0].fields == CameraStateUpdateField::VisionRenderMode,
               "ReSTIR API must enqueue the requested enum rather than falling back to PT");
        {
            auto camera = Corona::find_camera(handle);
            camera->vision_render_mode = updates[0].vision_render_mode;
        }
        hub.publish_camera_snapshot();
        expect(Corona::API::get_vision_render_mode(handle) == "restir",
               "camera snapshots must serialize ReSTIR for persistence and UI");

        Corona::API::set_vision_denoise(true, handle);
        expect(Corona::API::get_vision_denoise(handle) && !hub.camera_row(handle)->vision_denoise,
               "denoise getter must overlay the queued value without changing the committed snapshot");
        expect(Corona::API::get_requested_vision_denoise(handle),
               "saving immediately after a setter must observe the requested value");
        updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].camera_handle == handle &&
                   updates[0].fields == CameraStateUpdateField::VisionDenoise &&
                   updates[0].vision_denoise,
               "denoise setter must enqueue only its independent field");
        expect(Corona::API::get_requested_vision_denoise(handle),
               "saving while a drained update is in flight must retain the requested value");
        {
            auto camera = Corona::find_camera(handle);
            camera->vision_denoise = updates[0].vision_denoise;
        }
        hub.publish_camera_snapshot();
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Denoise, updates[0].sequence);
        expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoise).has_value() &&
                   Corona::API::get_requested_vision_denoise(handle),
               "acknowledged requests must be erased and persistence must fall back to committed state");
        expect(Corona::API::get_vision_denoise(handle) &&
                   Corona::API::get_vision_render_mode(handle) == "restir",
               "committing denoise must preserve the selected algorithm");

        for (const auto* mode : {"path_tracing", "restir", "ssat"}) {
            Corona::API::set_vision_render_mode(mode, handle);
            updates = hub.drain_camera_state_updates();
            expect(updates.size() == 1 &&
                       updates[0].fields == CameraStateUpdateField::VisionRenderMode &&
                       Corona::API::get_vision_denoise(handle),
                   "ordinary algorithm switches must not enqueue or reset the denoise preference");
        }

        Corona::API::set_vision_denoise(true, handle);
        Corona::API::set_vision_render_mode("path_tracing", handle);
        updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].vision_denoise &&
                   updates[0].vision_render_mode == CameraVisionRenderMode::PathTracing &&
                   updates[0].fields == (CameraStateUpdateField::VisionRenderMode |
                                         CameraStateUpdateField::VisionDenoise),
               "merging a later algorithm command must retain pending denoise");
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Denoise, updates[0].sequence);
        expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoise).has_value(),
               "a merged command sequence must acknowledge its earlier denoise field");

        Corona::API::set_vision_render_mode("restir", handle);
        Corona::API::set_vision_denoise(true, handle);
        Corona::API::set_vision_denoise(false, handle);
        updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && !updates[0].vision_denoise &&
                   updates[0].vision_render_mode == CameraVisionRenderMode::ReSTIR &&
                   updates[0].fields == (CameraStateUpdateField::VisionRenderMode |
                                         CameraStateUpdateField::VisionDenoise),
               "latest denoise value must win without losing a pending algorithm switch");
        {
            auto camera = Corona::find_camera(handle);
            camera->vision_denoise = updates[0].vision_denoise;
        }
        hub.publish_camera_snapshot();
        expect(!Corona::API::get_vision_denoise(handle),
               "committed explicit false must remain false");

        Corona::API::set_vision_denoise(false, handle);
        updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && !updates[0].vision_denoise &&
                   updates[0].fields == CameraStateUpdateField::VisionDenoise,
               "denoise request must remain queued for acknowledgement");
        expect(hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoise).has_value() &&
                   !Corona::API::get_requested_vision_denoise(handle),
               "an in-flight false request must remain a present false preference");

        Corona::API::set_vision_denoise(true, handle);
        updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1, "expected one in-flight denoise request");
        const auto in_flight = updates[0];
        Corona::API::set_vision_denoise(false, handle);
        {
            auto camera = Corona::find_camera(handle);
            camera->vision_denoise = in_flight.vision_denoise;
        }
        hub.publish_camera_snapshot();
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Denoise, in_flight.sequence);
        expect(hub.camera_row(handle)->vision_denoise && !Corona::API::get_vision_denoise(handle) &&
                   hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoise).has_value() &&
                   !Corona::API::get_requested_vision_denoise(handle),
               "acknowledging an older in-flight request must not erase a newer queued false");
        updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && !updates[0].vision_denoise,
               "newer false must remain queued after the old request is acknowledged");
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Denoise, in_flight.sequence);
        expect(!Corona::API::get_requested_vision_denoise(handle),
               "a repeated old acknowledgement must not erase a newer in-flight request");
        {
            auto camera = Corona::find_camera(handle);
            camera->vision_denoise = updates[0].vision_denoise;
        }
        hub.publish_camera_snapshot();
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Denoise, updates[0].sequence);
        expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoise).has_value() &&
                   !Corona::API::get_requested_vision_denoise(handle),
               "latest acknowledgement must remove transient state and expose committed false");
        {
            auto camera = Corona::find_camera(handle);
            camera->vision_denoise = true;
        }
        hub.publish_camera_snapshot();
        expect(Corona::API::get_requested_vision_denoise(handle),
               "acknowledged preference must not permanently shadow later committed camera changes");

        Corona::API::set_vision_denoise(false, handle);
        updates = hub.drain_camera_state_updates();
        Corona::API::set_vision_denoise(true, handle);
        hub.enqueue_camera_release({handle});
        expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoise).has_value() &&
                   hub.drain_camera_state_updates().empty(),
               "camera release must clear both queued and in-flight denoise requests");
        const auto releases = hub.drain_camera_releases();
        expect(releases.size() == 1 && releases[0].camera_handle == handle,
               "release cleanup must preserve the render-thread release command");
        destroy_test_camera(handle);
    }
    static void check_accumulation_api() {
        auto& hub = SharedDataHub::instance();
        const auto handle = create_test_camera();
        expect(!Corona::API::get_vision_accumulation(handle), "new cameras must default to no accumulation");
        Corona::API::set_vision_render_mode("progressive_path_tracing", handle);
        auto updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].vision_accumulation &&
                   updates[0].vision_render_mode == CameraVisionRenderMode::PathTracing &&
                   updates[0].fields == (CameraStateUpdateField::VisionRenderMode |
                                         CameraStateUpdateField::VisionAccumulation),
               "legacy progressive PT must migrate to PT with a separate accumulation preference");
        expect(Corona::API::get_requested_vision_accumulation(handle) &&
                   !Corona::API::get_vision_accumulation(handle),
               "save must see the accepted accumulation request before render-thread commit");
        const auto old_sequence = updates[0].sequence;
        Corona::API::set_vision_accumulation(false, handle);
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Accumulation, old_sequence);
        expect(hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Accumulation).has_value() &&
                   !Corona::API::get_requested_vision_accumulation(handle),
               "a stale ACK must not erase a newer explicit false");
        updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && !updates[0].vision_accumulation &&
                   updates[0].fields == CameraStateUpdateField::VisionAccumulation,
               "the accumulation setter must change only its own field");
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Accumulation, updates[0].sequence);
        expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Accumulation).has_value(),
               "committed accumulation requests must retire");

        for (const auto* mode : {"path_tracing", "restir"}) {
            Corona::API::set_vision_accumulation(true, handle);
            Corona::API::set_vision_denoise(true, handle);
            Corona::API::set_vision_render_mode(mode, handle);
            updates = hub.drain_camera_state_updates();
            expect(updates.size() == 1 && updates[0].vision_accumulation && updates[0].vision_denoise &&
                       updates[0].fields == (CameraStateUpdateField::VisionRenderMode |
                                             CameraStateUpdateField::VisionAccumulation |
                                             CameraStateUpdateField::VisionDenoise),
                   "mode and both checkboxes must merge without replacing each other");
            {
                auto camera = Corona::find_camera(handle);
                camera->vision_render_mode = updates[0].vision_render_mode;
                camera->vision_accumulation = updates[0].vision_accumulation;
                camera->vision_denoise = updates[0].vision_denoise;
            }
            hub.publish_camera_snapshot();
            hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Accumulation, updates[0].sequence);
            hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Denoise, updates[0].sequence);
            expect(Corona::API::get_vision_render_mode(handle) == mode &&
                       Corona::API::get_vision_accumulation(handle) && Corona::API::get_vision_denoise(handle),
                   "camera snapshots must expose three independent settings");
            Corona::API::set_vision_render_mode(mode, handle);
            updates = hub.drain_camera_state_updates();
            expect(updates.size() == 1 && updates[0].fields == CameraStateUpdateField::VisionRenderMode,
                   "selecting an algorithm must leave both preferences untouched");
        }
        Corona::API::set_vision_render_mode("progressive_path_tracing", handle);
        Corona::API::set_vision_accumulation(false, handle);
        updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && !updates[0].vision_accumulation,
               "an explicit saved false must override the legacy progressive default");
        Corona::API::set_vision_accumulation(true, handle);
        hub.enqueue_camera_release({handle});
        expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Accumulation).has_value() &&
                   hub.drain_camera_state_updates().empty(),
               "camera release must clear queued and in-flight accumulation preferences");
        hub.drain_camera_releases();
        destroy_test_camera(handle);
    }
    static void check_stable_planes_api() {
        auto& hub = SharedDataHub::instance();
        const auto handle = create_test_camera();
        const auto other = create_test_camera();
        expect(Corona::API::get_vision_stable_planes(handle) &&
                   Corona::API::get_requested_vision_stable_planes(handle) &&
                   !hub.requested_camera_vision(handle, Corona::CameraVisionSetting::StablePlanes).has_value(),
               "new cameras must enable stable planes without a pending request");
        Corona::API::set_vision_stable_planes(false, handle);
        expect(hub.camera_row(handle)->vision_stable_planes && !Corona::API::get_vision_stable_planes(handle) &&
                   !Corona::API::get_requested_vision_stable_planes(handle) &&
                   Corona::API::get_requested_vision_stable_planes(other),
               "queued stable-plane preferences must remain camera-local and immediately persistable");
        auto updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].camera_handle == handle &&
                   updates[0].fields == CameraStateUpdateField::VisionStablePlanes &&
                   !updates[0].vision_stable_planes &&
                   !Corona::API::get_requested_vision_stable_planes(handle),
               "stable-plane false must remain requested while the render update is in flight");
        const auto in_flight = updates[0];
        Corona::API::set_vision_stable_planes(true, handle);
        {
            auto camera = Corona::find_camera(handle);
            camera->vision_stable_planes = in_flight.vision_stable_planes;
        }
        hub.publish_camera_snapshot();
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::StablePlanes, in_flight.sequence);
        expect(!hub.camera_row(handle)->vision_stable_planes && Corona::API::get_vision_stable_planes(handle) &&
                   Corona::API::get_requested_vision_stable_planes(handle) &&
                   hub.requested_camera_vision(handle, Corona::CameraVisionSetting::StablePlanes).has_value(),
               "an old stable-plane acknowledgement must preserve the newer request");
        for (const auto* mode : {"path_tracing", "restir", "ssat"}) {
            Corona::API::set_vision_stable_planes(false, handle);
            Corona::API::set_vision_accumulation(true, handle);
            Corona::API::set_vision_denoise(true, handle);
            Corona::API::set_vision_render_mode(mode, handle);
            updates = hub.drain_camera_state_updates();
            expect(updates.size() == 1 && !updates[0].vision_stable_planes &&
                       updates[0].vision_accumulation && updates[0].vision_denoise &&
                       updates[0].fields == (CameraStateUpdateField::VisionStablePlanes |
                                             CameraStateUpdateField::VisionAccumulation |
                                             CameraStateUpdateField::VisionDenoise |
                                             CameraStateUpdateField::VisionRenderMode),
                   "stable planes must merge independently with mode, accumulation and denoise");
            {
                auto camera = Corona::find_camera(handle);
                camera->vision_stable_planes = updates[0].vision_stable_planes;
                camera->vision_render_mode = updates[0].vision_render_mode;
            }
            hub.publish_camera_snapshot();
            hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::StablePlanes, updates[0].sequence);
            expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::StablePlanes).has_value() &&
                       !Corona::API::get_requested_vision_stable_planes(handle) &&
                       Corona::API::get_vision_stable_planes(other),
                   "stable-plane acknowledgement must expose committed state without changing other cameras");
            Corona::API::set_vision_render_mode(mode, handle);
            updates = hub.drain_camera_state_updates();
            expect(updates.size() == 1 && updates[0].fields == CameraStateUpdateField::VisionRenderMode &&
                       !Corona::API::get_requested_vision_stable_planes(handle),
                   "algorithm changes must preserve the stable-plane preference");
        }
        Corona::API::set_vision_stable_planes(true, handle);
        hub.drain_camera_state_updates();
        Corona::API::set_vision_stable_planes(false, handle);
        hub.enqueue_camera_release({handle});
        expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::StablePlanes).has_value() &&
                   hub.drain_camera_state_updates().empty(),
               "camera release must clear queued and in-flight stable-plane requests");
        hub.drain_camera_releases();
        destroy_test_camera(handle);
        destroy_test_camera(other);
    }
    static void check_denoiser_api() {
        auto& hub = SharedDataHub::instance();
        const auto handle = create_test_camera();
        const auto other = create_test_camera();
        expect(Corona::API::get_vision_denoiser(handle) == "reblur" &&
                   !hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoiser).has_value(),
               "new cameras must retain REBLUR without a pending override");
        { auto camera = Corona::find_camera(handle); camera->vision_denoiser = CameraVisionDenoiser::Scene; }
        hub.publish_camera_snapshot();
        Corona::API::set_vision_denoiser("ReBLUR", handle);
        Corona::API::set_vision_denoise(true, handle);
        expect(hub.camera_row(handle)->vision_denoiser == CameraVisionDenoiser::Scene &&
                   Corona::API::get_vision_denoiser(handle) == "reblur" &&
                   Corona::API::get_requested_vision_denoiser(handle) == "reblur" &&
                   Corona::API::get_requested_vision_denoiser(other) == "reblur",
               "denoiser requests must be camera-local and immediately persistable");
        auto updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].vision_denoiser == CameraVisionDenoiser::ReBLUR &&
                   updates[0].vision_denoise && updates[0].fields ==
                       (CameraStateUpdateField::VisionDenoiser | CameraStateUpdateField::VisionDenoise) &&
                   Corona::API::get_requested_vision_denoiser(handle) == "reblur",
               "coalescing and draining must retain the denoiser request while it is in flight");
        const auto in_flight = updates[0];
        Corona::API::set_vision_denoiser("relax", handle);
        {
            auto camera = Corona::find_camera(handle);
            camera->vision_denoiser = in_flight.vision_denoiser;
            camera->vision_denoise = in_flight.vision_denoise;
        }
        hub.publish_camera_snapshot();
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Denoiser, in_flight.sequence);
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Denoise, in_flight.sequence);
        expect(hub.camera_row(handle)->vision_denoiser == CameraVisionDenoiser::ReBLUR &&
                   Corona::API::get_vision_denoiser(handle) == "relax" &&
                   Corona::API::get_requested_vision_denoiser(handle) == "relax",
               "an older acknowledgement must not discard a newer denoiser request");
        updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].fields == CameraStateUpdateField::VisionDenoiser,
               "denoiser type changes must not change the enable switch");
        {
            auto camera = Corona::find_camera(handle);
            camera->vision_denoiser = updates[0].vision_denoiser;
        }
        hub.publish_camera_snapshot();
        hub.acknowledge_camera_vision(handle, Corona::CameraVisionSetting::Denoiser, updates[0].sequence);
        expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoiser).has_value() &&
                   Corona::API::get_requested_vision_denoiser(handle) == "relax" &&
                   Corona::API::get_vision_denoise(handle),
               "acknowledged denoiser preferences must fall back to committed state");
        Corona::API::set_vision_denoiser("invalid", handle);
        expect(hub.drain_camera_state_updates().empty(), "unknown denoisers must be ignored");
        Corona::API::set_vision_denoiser("scene", handle);
        hub.enqueue_camera_release({handle});
        expect(!hub.requested_camera_vision(handle, Corona::CameraVisionSetting::Denoiser).has_value() &&
                   hub.drain_camera_state_updates().empty(),
               "camera release must clear pending denoiser preferences");
        hub.drain_camera_releases();
        destroy_test_camera(handle);
        destroy_test_camera(other);
    }
    static void check_reblur_settings_api() {
        auto& hub = SharedDataHub::instance();
        const auto camera = create_test_camera();
        const auto other = create_test_camera();
        Corona::API::set_vision_reblur_settings(R"({"max_history":12})", camera);
        Corona::API::set_vision_denoise(false, camera);
        auto updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].vision_reblur_settings == nlohmann::json::parse(R"({"max_history":12})") &&
                   Corona::API::get_requested_vision_reblur_settings(camera) == R"({"max_history":12})" &&
                   Corona::API::get_requested_vision_reblur_settings(other) == "{}",
               "REBLUR preferences must remain camera-local and persistable while in flight");
        Corona::API::set_vision_reblur_settings(R"({"max_history":20})", camera);
        hub.acknowledge_camera_vision(camera, Corona::CameraVisionSetting::ReblurSettings, updates[0].sequence);
        expect(Corona::API::get_requested_vision_reblur_settings(camera) == R"({"max_history":20})",
               "older acknowledgements must preserve newer REBLUR settings");
        updates = hub.drain_camera_state_updates();
        {
            auto state = Corona::find_camera(camera);
            state->vision_reblur_settings = updates[0].vision_reblur_settings;
        }
        hub.publish_camera_snapshot();
        hub.acknowledge_camera_vision(camera, Corona::CameraVisionSetting::ReblurSettings, updates[0].sequence);
        expect(!hub.requested_camera_vision(camera, Corona::CameraVisionSetting::ReblurSettings).has_value() &&
                   Corona::API::get_requested_vision_reblur_settings(camera) == R"({"max_history":20})",
               "saving after acknowledgement must use the committed camera values");
        Corona::API::set_vision_reblur_settings("{}", camera);
        hub.enqueue_camera_release({camera});
        expect(!hub.requested_camera_vision(camera, Corona::CameraVisionSetting::ReblurSettings) && hub.drain_camera_state_updates().empty(),
               "camera release must discard REBLUR requests");
        hub.drain_camera_releases();
        destroy_test_camera(camera);
        destroy_test_camera(other);
    }
    static void check_relax_settings_api() {
        auto& hub = SharedDataHub::instance();
        const auto camera = create_test_camera();
        const auto other = create_test_camera();
        Corona::API::set_vision_denoiser("RELAX", camera);
        Corona::API::set_vision_relax_settings(R"({"diffuse_history":12})", camera);
        Corona::API::set_vision_denoise(false, camera);
        auto updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].vision_denoiser == CameraVisionDenoiser::ReLAX &&
                   Corona::API::get_requested_vision_denoiser(camera) == "relax" &&
                   updates[0].vision_relax_settings == nlohmann::json::parse(R"({"diffuse_history":12})") &&
                   Corona::API::get_requested_vision_relax_settings(camera) == R"({"diffuse_history":12})" &&
                   Corona::API::get_requested_vision_relax_settings(other) == "{}",
               "RELAX preferences must remain camera-local and persistable while in flight");
        Corona::API::set_vision_relax_settings(R"({"diffuse_history":20})", camera);
        hub.acknowledge_camera_vision(camera, Corona::CameraVisionSetting::RelaxSettings, updates[0].sequence);
        expect(Corona::API::get_requested_vision_relax_settings(camera) == R"({"diffuse_history":20})",
               "older acknowledgements must preserve newer RELAX settings");
        updates = hub.drain_camera_state_updates();
        {
            auto state = Corona::find_camera(camera);
            state->vision_relax_settings = updates[0].vision_relax_settings;
        }
        hub.publish_camera_snapshot();
        hub.acknowledge_camera_vision(camera, Corona::CameraVisionSetting::RelaxSettings, updates[0].sequence);
        expect(!hub.requested_camera_vision(camera, Corona::CameraVisionSetting::RelaxSettings).has_value() &&
                   Corona::API::get_requested_vision_relax_settings(camera) == R"({"diffuse_history":20})",
               "saving after acknowledgement must use the committed camera values");
        Corona::API::set_vision_relax_settings("{}", camera);
        hub.enqueue_camera_release({camera});
        expect(!hub.requested_camera_vision(camera, Corona::CameraVisionSetting::RelaxSettings) && hub.drain_camera_state_updates().empty(),
               "camera release must discard RELAX requests");
        hub.drain_camera_releases();
        destroy_test_camera(camera);
        destroy_test_camera(other);
    }
    static void sync_receiver_camera(vision::Pipeline& pipeline) {
        CameraDevice camera;
        camera.width = 16; camera.height = 16;
        camera.position = {0, 0, -3}; camera.forward = {0, 0, 1}; camera.world_up = {0, 1, 0};
        Vision::sync_vision_camera(pipeline, camera);
    }
    static void render(vision::Pipeline& pipeline, const char* label, bool lit = true) {
        const auto before = pipeline.frame_index();
        for (int i = 0; i < 3; ++i) {
            // Match the editor frame loop, including changed camera/buffer data.
            pipeline.upload_data();
            pipeline.display(1.0 / 60.0);
        }
        expect(pipeline.frame_index() > before, "real integrator must advance frames");
        std::vector<vision::float4> pixels(pipeline.pixel_num());
        pipeline.final_picture(pipeline.output_desc(), pixels.data());
        float sum = 0;
        for (const auto& pixel : pixels) {
            expect(std::isfinite(pixel.x) && std::isfinite(pixel.y) && std::isfinite(pixel.z),
                   "GPU output must be finite");
            sum += pixel.x + pixel.y + pixel.z;
        }
        std::cout << "GPU frames: " << label << " frame=" << pipeline.frame_index()
                  << " rgb_sum=" << sum << '\n';
        expect(lit ? sum > 0.f : sum == 0.f, "GPU output must match geometry visibility");
    }
    static void check_independent_denoise(OpticsSystem& system, vision::Pipeline& pipeline,
                                         const char* algorithm, bool accumulation) {
        auto prepare = [&](std::uintptr_t camera, bool enabled) {
            const auto started = std::chrono::steady_clock::now();
            expect(system.prepare_vision_camera_view(system.active_vision_runtime(), camera,
                       16, 16, enabled, accumulation), "camera denoise state must prepare a usable view");
            std::cout << "Denoise switch: algorithm=" << algorithm << " camera=" << camera
                      << " enabled=" << enabled << " ms="
                      << std::chrono::duration<double, std::milli>(
                             std::chrono::steady_clock::now() - started).count() << '\n';
            auto* integrator = dynamic_cast<vision::IlluminationIntegrator*>(
                pipeline.renderer().integrator().get());
            expect(pipeline.renderer().integrator()->impl_type() == algorithm,
                   "denoiser toggle must preserve the selected ray tracing algorithm");
            expect(pipeline.output_desc().denoise == enabled && integrator &&
                       integrator->denoiser()->enabled() == enabled,
                   "active camera must control both output and actual denoiser state");
            expect(pipeline.frame_buffer()->enable_accumulation() == accumulation,
                   "denoiser must preserve the independent accumulation preference");
        };
        prepare(101, false);
        render(pipeline, "camera-101-raw");
        const auto original_framebuffer = pipeline.renderer().frame_buffer_sp();
        prepare(101, true);
        expect(pipeline.frame_buffer() == original_framebuffer.get(),
               "enabling denoise must retain the camera renderer and its compiled kernels");
        expect(pipeline.frame_index() == 0, "enabling denoise must discard incompatible history");
        render(pipeline, "camera-101-denoised");
        const auto history = pipeline.frame_index();
        prepare(102, false);
        render(pipeline, "camera-102-raw");
        prepare(101, true);
        expect(pipeline.frame_index() == history, "another camera must not reset this camera's history");
        render(pipeline, "camera-101-denoised-return");
        prepare(101, false);
        expect(pipeline.frame_buffer() == original_framebuffer.get(),
               "disabling denoise must retain the camera renderer and its compiled kernels");
        expect(pipeline.frame_index() == 0, "disabling denoise must discard filtered history");
        render(pipeline, "camera-101-raw-return");
        prepare(101, true);
        expect(pipeline.frame_buffer() == original_framebuffer.get() && pipeline.frame_index() == 0,
               "re-enabling denoise must reuse the renderer with fresh history");
        render(pipeline, "camera-101-denoised-reenabled");
        expect(system.prepare_vision_camera_view(system.active_vision_runtime(), 101,
                   24, 16, false, accumulation), "resizing a view with cached denoiser must prepare");
        render(pipeline, "camera-101-resized-raw");
        expect(system.prepare_vision_camera_view(system.active_vision_runtime(), 101,
                   24, 16, true, accumulation), "denoiser must prepare at the resized extent");
        render(pipeline, "camera-101-resized-denoised");
        expect(system.prepare_vision_camera_view(system.active_vision_runtime(), 101,
                   24, 16, false, accumulation), "cached denoiser must disable before an in-place resize");
        pipeline.change_resolution(vision::make_uint2(32, 16));
        expect(system.prepare_vision_camera_view(system.active_vision_runtime(), 101,
                   32, 16, true, accumulation), "disabled denoiser resources must follow an in-place resize");
        render(pipeline, "camera-101-denoised-after-disabled-resize");
        pipeline.activate_view_context(0);
        pipeline.set_output_denoise(false);
    }
    static void check_common_path_settings(vision::Pipeline& pipeline, bool integer_type_required) {
        auto* integrator = pipeline.renderer().integrator().get();
        const auto original = integrator->settings();
        for (const auto& invalid : {
                vision::DataWrap{{"max_depth", -1}}, vision::DataWrap{{"max_depth", 129}},
                vision::DataWrap{{"max_depth", 1.5}}, vision::DataWrap{{"min_depth", 21}},
                vision::DataWrap{{"min_depth", false}}, vision::DataWrap{{"rr_threshold", 1.01}},
                vision::DataWrap{{"rr_threshold", "0.5"}},
                vision::DataWrap{{"rr_threshold", std::numeric_limits<double>::infinity()}},
                vision::DataWrap{{"rr_threshold", std::numeric_limits<double>::quiet_NaN()}},
                vision::DataWrap{{"max_depth", 4}, {"unknown", 1}}}) {
            expect(!integrator->set_settings(invalid) && integrator->settings() == original,
                   "common path settings must reject invalid inputs without partially applying them");
        }
        const bool changed = integrator->set_settings(vision::DataWrap{{"min_depth", 3.0}});
        if (integer_type_required) {
            expect(!changed && integrator->settings() == original,
                   "ReSTIR must retain its strict integer JSON input contract");
        } else {
            expect(changed && integrator->settings()["min_depth"] == 3,
                   "PT must retain support for mathematically integral numeric inputs");
            expect(!integrator->set_settings(vision::DataWrap{{"min_depth", 3}}),
                   "normalizing integral numeric input must preserve unchanged-value detection");
            expect(integrator->set_settings(vision::DataWrap::object()) && integrator->settings() == original,
                   "clearing common path overrides must restore the source scene defaults");
        }
        expect(integrator->set_settings(vision::DataWrap{{"rr_threshold", 0.2}}),
               "common RR settings must accept a non-exact float32 value");
        expect(!integrator->set_settings(vision::DataWrap{{"rr_threshold", 0.2}}) &&
                   !integrator->set_settings(vision::DataWrap{{"rr_threshold", integrator->settings()["rr_threshold"]}}),
               "reapplying normalized common RR settings must remain a no-op");
        expect(integrator->set_settings(vision::DataWrap::object()) && integrator->settings() == original,
               "clearing RR overrides must restore the original scene values");
    }
    static void check_pt_settings(OpticsSystem& system, vision::Pipeline& pipeline,
                                  vision::Pipeline* previous_pipeline = nullptr) {
        const auto source_settings = pipeline.renderer().integrator()->settings();
        auto& hub = SharedDataHub::instance();
        const auto first = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
        const auto second = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
        const std::string settings = R"({"max_depth":0,"min_depth":2,"rr_threshold":0.5})";
        Corona::API::set_vision_pt_settings(settings, first);
        auto updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && Corona::API::get_requested_vision_pt_settings(first) == settings &&
                   Corona::API::get_requested_vision_pt_settings(second) == "{}",
               "PT preferences must be persistable while in flight and independent per camera");
        Corona::API::set_vision_pt_settings(R"({"max_depth":8})", first);
        hub.acknowledge_camera_vision(first, Corona::CameraVisionSetting::PtSettings, updates[0].sequence);
        expect(Corona::API::get_requested_vision_pt_settings(first) == R"({"max_depth":8})",
               "an older acknowledgement must not discard a newer PT preference");
        hub.clear_camera_state_updates(first);
        auto prepare = [&](std::uintptr_t handle, const std::string& json) {
            if (previous_pipeline) previous_pipeline->activate_global_context();
            expect(system.prepare_vision_camera_view(system.active_vision_runtime(), handle,
                       16, 16, false, true, true, CameraVisionDenoiser::Scene, vision::DataWrap::object(), vision::DataWrap::object(), vision::DataWrap::parse(json)),
                   "PT camera settings must prepare a usable view");
            sync_receiver_camera(pipeline);
        };
        prepare(second, "{}");
        render(pipeline, "PT-settings-second-camera");
        const auto other_history = pipeline.frame_index();
        prepare(first, "{}");
        render(pipeline, "PT-settings-before-edit");
        check_common_path_settings(pipeline, false);
        const auto framebuffer = pipeline.renderer().frame_buffer_sp();
        prepare(first, settings);
        expect(pipeline.frame_buffer() == framebuffer.get() && pipeline.frame_index() == 0,
               "PT edits must reset accumulated samples without recreating the view");
        auto effective = vision::DataWrap::parse(Corona::API::get_effective_vision_pt_settings(first));
        expect(effective["max_depth"] == 0 && effective["min_depth"] == 2 && effective["rr_threshold"] == 0.5,
               "all three PT parameters must reach the active integrator and runtime feedback");
        render(pipeline, "PT-settings-zero-depth", false);
        const auto history = pipeline.frame_index();
        prepare(first, settings);
        expect(pipeline.frame_index() == history, "unchanged PT settings must preserve history");
        prepare(second, "{}");
        expect(pipeline.frame_index() == other_history, "editing PT must preserve another camera's history");
        render(pipeline, "PT-settings-second-camera-return");
        prepare(first, R"({"max_depth":1})");
        render(pipeline, "PT-settings-one-depth");
        prepare(first, "{}");
        render(pipeline, "PT-settings-restored-scene-depth");
        if (previous_pipeline) {
            std::vector<vision::float4> pixels(pipeline.pixel_num());
            pipeline.final_picture(pipeline.output_desc(), pixels.data());
            float red = 0.f, green = 0.f, blue = 0.f;
            for (const auto& pixel : pixels) {
                red += pixel.x; green += pixel.y; blue += pixel.z;
            }
            expect(red > 2.f * green && red > 2.f * blue,
                   "runtime PT recompilation must use the target scene's red light, not the previous scene's white light");
        }
        effective = vision::DataWrap::parse(Corona::API::get_effective_vision_pt_settings(first));
        expect(effective["max_depth"] == source_settings["max_depth"] && effective["min_depth"] == source_settings["min_depth"] && effective["rr_threshold"] == source_settings["rr_threshold"],
               "clearing camera overrides must restore source scene values");
        pipeline.activate_view_context(0);
        pipeline.remove_view_context(first);
        pipeline.remove_view_context(second);
        for (auto handle : {first, second}) {
            hub.clear_camera_state_updates(handle);
            Corona::Ecs::destroy(handle);
        }
        std::cout << "PASS: camera-local PT parameters, history reset, GPU depth and scene defaults\n";
    }
    static void check_restir_settings(OpticsSystem& system, vision::Pipeline& pipeline) {
        auto& hub = SharedDataHub::instance();
        const auto first = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
        const auto second = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
        const std::string settings = R"({"max_depth":3,"min_depth":2,"rr_threshold":0.5,
          "direct":{"M_light":7,"M_bsdf":2,"max_age":12,"diffuse_factor":0.2,
            "temporal":{"open":false,"history_limit":4,"theta":25,"depth":0.2,"radius":6},
            "spatial":{"open":false,"sample_num":2,"theta":30,"depth":0.4,"radius":20}},
          "indirect":{"max_age":15,"diffuse_factor":0.4,
            "temporal":{"open":false,"history_limit":3,"theta":20,"depth":0.1,"radius":5},
            "spatial":{"open":false,"sample_num":4,"theta":40,"depth":0.5,"radius":10}}})";
        Corona::API::set_vision_restir_settings(settings, first);
        auto updates = hub.drain_camera_state_updates();
        expect(updates.size() == 1 && updates[0].fields == CameraStateUpdateField::VisionRestirSettings &&
                   nlohmann::json::parse(Corona::API::get_requested_vision_restir_settings(first)) == nlohmann::json::parse(settings) &&
                   Corona::API::get_requested_vision_restir_settings(second) == "{}",
               "ReSTIR settings must be queued independently per camera and persist while in flight");
        Corona::API::set_vision_restir_settings(R"({"direct":{"max_age":8}})", first);
        hub.acknowledge_camera_vision(first, Corona::CameraVisionSetting::RestirSettings, updates[0].sequence);
        expect(Corona::API::get_requested_vision_restir_settings(first) == R"({"direct":{"max_age":8}})",
               "an old acknowledgement must retain a newer ReSTIR request");
        hub.clear_camera_state_updates(first);
        auto prepare = [&](std::uintptr_t camera, const std::string& json) {
            // DI reconstructs from pixel centers. Accumulation jitters primary samples.
            expect(system.prepare_vision_camera_view(system.active_vision_runtime(), camera,
                       16, 16, false, false, true, CameraVisionDenoiser::Scene, vision::DataWrap::object(), vision::DataWrap::object(), vision::DataWrap::object(), vision::DataWrap::parse(json)),
                   "ReSTIR camera settings must prepare a usable view");
            // Each new view owns a sensor. Keep it facing the receiver so
            // zero-candidate assertions measure shading, not the visible sky.
            sync_receiver_camera(pipeline);
        };
        prepare(second, "{}");
        render(pipeline, "ReSTIR-settings-second-camera");
        const auto other_history = pipeline.frame_index();
        const auto defaults = pipeline.renderer().integrator()->settings();
        // The engine scene supplies M_light in vision_render_mode_config.cpp.
        expect(defaults["direct"]["M_light"] == 10 && defaults["direct"]["pairwise"] == true &&
                   defaults["indirect"]["spatial"]["radius"] == 12 &&
                   defaults["direct"]["spatial"]["sample_num"] == 1 &&
                   defaults["indirect"]["spatial"]["sample_num"] == 2 &&
                   defaults["direct"]["temporal"]["radius"] == 0 &&
                   defaults["indirect"]["temporal"]["radius"] == 0,
               "ReSTIR UI feedback must include actual estimator defaults");
        prepare(first, "{}");
        render(pipeline, "ReSTIR-settings-before-edit");
        check_common_path_settings(pipeline, true);
        const auto framebuffer = pipeline.renderer().frame_buffer_sp();
        const auto initial_history = pipeline.frame_index();
        prepare(first, defaults.dump());
        {
            auto camera = Corona::find_camera(first);
            expect(camera->vision_restir_applied_settings == defaults &&
                       pipeline.frame_index() == initial_history,
                   "equivalent override inputs must publish readiness without resetting history");
        }
        prepare(first, R"({"direct.M_light":7})");
        {
            auto camera = Corona::find_camera(first);
            expect(camera->vision_restir_applied_settings == defaults &&
                       pipeline.frame_index() == initial_history,
                   "invalid direct engine inputs must not advance the applied marker or reset history");
        }
        prepare(first, settings);
        expect(pipeline.frame_buffer() == framebuffer.get() && pipeline.frame_index() == 0,
               "ReSTIR settings must reset only the target history without recreating the view");
        auto effective = vision::DataWrap::parse(Corona::API::get_effective_vision_restir_settings(first));
        expect(effective["max_depth"] == 3 && effective["min_depth"] == 2 && effective["rr_threshold"] == 0.5 &&
                   effective["direct"]["M_light"] == 7 && effective["direct"]["M_bsdf"] == 2 &&
                   effective["direct"]["temporal"]["open"] == false &&
                   effective["direct"]["temporal"]["history_limit"] == 4 &&
                   effective["direct"]["spatial"]["radius"] == 20 &&
                   effective["indirect"]["max_age"] == 15 &&
                   effective["indirect"]["temporal"]["theta"] == 20 &&
                   effective["indirect"]["spatial"]["radius"] == 10 &&
                   effective["direct"]["spatial"]["sample_num"] == 2 &&
                   effective["indirect"]["spatial"]["sample_num"] == 4,
               "nested DI/GI settings must reach the active estimator and feedback");
        render(pipeline, "ReSTIR-settings-after-edit");
        const auto history = pipeline.frame_index();
        prepare(first, settings);
        expect(pipeline.frame_index() == history,
               "reapplying the same ReSTIR float32 values must preserve history");
        auto* integrator = pipeline.renderer().integrator().get();
        const auto before_invalid = integrator->settings();
        for (const char* invalid : {R"({"direct":{"max_age":101}})",
                R"({"direct":{"max_recursion":0}})", R"({"direct":{"M_light":1.5}})",
                R"({"indirect":{"temporal":{"open":1}}})", R"({"indirect":{"ratio":2}})",
                R"({"direct":{"spatial":{"sample_num":0}}})",
                R"({"indirect":{"spatial":{"sample_num":33}}})",
                R"({"indirect":{"spatial":{"sample_num":1.5}}})",
                R"({"indirect":{"spatial":{"theta":91}}})", R"({"direct":{"diffuse_factor":-0.1}})",
                R"({"max_depth":4,"direct":{"unknown":true}})", R"({"direct":null})"}) {
            expect(!integrator->set_settings(vision::DataWrap::parse(invalid, nullptr, false)) &&
                       integrator->settings() == before_invalid,
                   "invalid nested ReSTIR requests must be rejected atomically");
        }
        prepare(second, "{}");
        expect(pipeline.frame_index() == other_history &&
                   pipeline.renderer().integrator()->settings() == defaults,
               "editing ReSTIR must preserve another camera's values and history");
        {
            auto* illumination = dynamic_cast<vision::IlluminationIntegrator*>(
                pipeline.renderer().integrator().get());
            expect(illumination != nullptr, "ReSTIR must expose its internal suffix depth");
            const auto before_zero = illumination->settings();
            const auto suffix_before_zero = illumination->suffix_depth();
            const auto history_before_zero = pipeline.frame_index();
            const auto framebuffer_before_zero = pipeline.frame_buffer();
            expect(!illumination->set_settings(vision::DataWrap{{"max_depth", 0}, {"min_depth", 0}}) &&
                       illumination->settings() == before_zero &&
                       illumination->suffix_depth() == suffix_before_zero &&
                       pipeline.frame_index() == history_before_zero &&
                       pipeline.frame_buffer() == framebuffer_before_zero,
                   "zero public ReSTIR depth must be rejected without changing settings or view state");
        }
        prepare(first, R"({"max_depth":1,"min_depth":20,"rr_threshold":0,
          "direct":{"pairwise":false,"max_recursion":1},"indirect":{"open":false}})");
        render(pipeline, "ReSTIR-settings-compiled-pairwise-and-recursion");
        effective = vision::DataWrap::parse(Corona::API::get_effective_vision_restir_settings(first));
        const auto* illumination = dynamic_cast<vision::IlluminationIntegrator*>(
            pipeline.renderer().integrator().get());
        expect(effective["max_depth"] == 1 && illumination && illumination->suffix_depth() == 0 &&
                   effective["direct"]["pairwise"] == false && effective["direct"]["max_recursion"] == 1,
               "compiled ReSTIR settings must map public depth one to an empty suffix");
        prepare(first, R"({"max_depth":1,"direct":{"M_light":0,"M_bsdf":0,"pairwise":false,
          "max_recursion":1},"indirect":{"open":false}})");
        render(pipeline, "ReSTIR-settings-zero-candidates", false);
        // Keep every other compiled setting unchanged so it cannot hide a
        // missing zero-to-positive candidate-generator specialization update.
        prepare(first, R"({"max_depth":1,"direct":{"M_light":7,"M_bsdf":2,"pairwise":false,
          "max_recursion":1},"indirect":{"open":false}})");
        render(pipeline, "ReSTIR-settings-restored-candidates");
        prepare(first, R"({"direct":{"open":false},"indirect":{"open":false}})");
        render(pipeline, "ReSTIR-settings-disabled-contributions", false);
        std::vector<vision::float4> pixels(pipeline.pixel_num());
        pipeline.final_picture(pipeline.output_desc(), pixels.data());
        for (const auto& pixel : pixels) {
            expect(std::isfinite(pixel.x) && std::abs(pixel.x) < 1e-6f &&
                       std::abs(pixel.y) < 1e-6f && std::abs(pixel.z) < 1e-6f,
                   "disabling DI and GI must remove their actual GPU output");
        }
        prepare(first, "{}");
        auto feedback_defaults = defaults;
        feedback_defaults.update({{"imported_media_count", 0}, {"medium_boundary_count", 0}, {"media_enabled", false}});
        expect(pipeline.renderer().integrator()->settings() == defaults &&
                   vision::DataWrap::parse(Corona::API::get_effective_vision_restir_settings(first)) == feedback_defaults,
               "clearing ReSTIR overrides must restore source scene defaults");
        render(pipeline, "ReSTIR-settings-restored-defaults");
        pipeline.activate_view_context(0);
        pipeline.remove_view_context(first);
        pipeline.remove_view_context(second);
        for (auto camera : {first, second}) {
            hub.clear_camera_state_updates(camera);
            Corona::Ecs::destroy(camera);
        }
        std::cout << "PASS: camera-local ReSTIR settings, GPU contributions, recompilation and history\n";
    }
    static void check_independent_denoiser(OpticsSystem& system, vision::Pipeline& pipeline,
                                          const char* algorithm) {
        auto& hub = Corona::SharedDataHub::instance();
        const auto first_camera = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
        const auto second_camera = Corona::Ecs::create_camera_entity(Corona::Ecs::CreateCameraPayload{});
        // This fixture renders on the selected integrator directly, without
        // the viewport's PT fallback. Combined DI + GI only supports ReBLUR.
        const auto direct_only = vision::DataWrap::parse(R"({"indirect":{"open":false}})");
        auto prepare = [&](std::uintptr_t camera, CameraVisionDenoiser type, bool enabled = true,
                           const vision::DataWrap& reblur = vision::DataWrap::object(),
                           const vision::DataWrap& relax = vision::DataWrap::object()) {
            const bool restir = std::string_view(algorithm) == "rt";
            const bool use_di_only = restir && enabled &&
                type == CameraVisionDenoiser::ReLAX;
            // This scene has no explicit filter. Both PT and ReSTIR default
            // to ReBLUR in configure_vision_scene_for_mode.
            const std::string_view expected_filter =
                type == CameraVisionDenoiser::ReLAX ? "ReLAX" : "ReBLUR";
            expect(system.prepare_vision_camera_view(system.active_vision_runtime(), camera,
                       16, 16, enabled, false, true, type, reblur, relax, vision::DataWrap::object(),
                       use_di_only ? direct_only : vision::DataWrap::object()), "denoiser selection must prepare a usable view");
            auto* integrator = dynamic_cast<vision::IlluminationIntegrator*>(pipeline.renderer().integrator().get());
            expect(integrator && integrator->impl_type() == algorithm &&
                       integrator->denoiser() && integrator->denoiser()->impl_type() == expected_filter &&
                       integrator->denoiser()->enabled() == enabled &&
                       integrator->denoiser()->requires_lobe_signals(),
                   "camera selection must control the actual plugin while preserving the integrator");
        };
        prepare(first_camera, CameraVisionDenoiser::ReLAX);
        render(pipeline, "denoiser-camera-401-RELAX-base");
        const auto first_framebuffer = pipeline.renderer().frame_buffer_sp();
        prepare(second_camera, CameraVisionDenoiser::ReLAX);
        render(pipeline, "denoiser-camera-402-RELAX-base");
        const auto other_history = pipeline.frame_index();
        const auto other_framebuffer = pipeline.renderer().frame_buffer_sp();
        prepare(first_camera, CameraVisionDenoiser::ReBLUR);
        expect(pipeline.frame_buffer() != first_framebuffer.get() && pipeline.frame_index() == 0,
               "changing denoiser type must rebuild only that camera with fresh history");
        render(pipeline, "denoiser-camera-401-REBLUR");
        const auto reblur_history = pipeline.frame_index();
        const auto reblur_framebuffer = pipeline.renderer().frame_buffer_sp();
        prepare(first_camera, CameraVisionDenoiser::ReBLUR);
        expect(pipeline.frame_buffer() == reblur_framebuffer.get() && pipeline.frame_index() == reblur_history,
               "reapplying the same denoiser must preserve compiled kernels and history");
        const auto parameters = vision::DataWrap::parse(R"({"max_history":12,"fast_history":4,"history_fix_frames":2,"history_fix_stride":8,"diffuse_prepass":0,"specular_prepass":25,"min_radius":2,"max_radius":20,"lobe_fraction":0.25,"roughness_fraction":0.5,"plane_sensitivity":0.125,"min_hit_weight":0.5,"stabilization":0.5,"reconstruction":2,"anti_firefly":false,"antilag_sigma":2,"antilag_sensitivity":1})");
        expect(system.prepare_vision_camera_view(system.active_vision_runtime(), first_camera,
                   16, 16, true, false, true, CameraVisionDenoiser::ReBLUR, parameters),
               "REBLUR parameters must update a live view");
        expect(pipeline.frame_buffer() == reblur_framebuffer.get() && pipeline.frame_index() == 0,
               "parameter edits must reset history without recreating the framebuffer");
        auto* filter = dynamic_cast<vision::IlluminationIntegrator*>(pipeline.renderer().integrator().get())->denoiser();
        const auto applied = filter->reblur_settings();
        expect(applied == parameters,
               "all seventeen editor values must reach the actual REBLUR filter");
        vision::DenoiserDesc reblur_desc{"ReBLUR"};
        for (const auto& [key, value] : applied.items()) reblur_desc.set_value(key, value);
        const auto source_filter = vision::Node::create_shared<vision::Denoiser>(reblur_desc);
        expect(source_filter->reblur_settings() == applied,
               "scene descriptors must load all exposed parameters");
        source_filter->set_reblur_settings(vision::DataWrap::parse(R"({"max_history":7})"));
        const auto overridden = source_filter->reblur_settings();
        expect(overridden["max_history"] == 7 && overridden["reconstruction"] == 2 && overridden["antilag_sigma"] == 2,
               "partial camera overrides must retain scene values");
        source_filter->set_reblur_settings(vision::DataWrap::parse("{}"));
        expect(source_filter->reblur_settings() == applied,
               "clearing overrides must restore source settings");
        render(pipeline, "REBLUR-edited-parameters");
        const auto edited_history = pipeline.frame_index();
        system.prepare_vision_camera_view(system.active_vision_runtime(), first_camera,
            16, 16, true, false, true, CameraVisionDenoiser::ReBLUR, parameters);
        expect(pipeline.frame_index() == edited_history, "unchanged parameters must preserve temporal history");
        prepare(second_camera, CameraVisionDenoiser::ReLAX);
        expect(pipeline.frame_buffer() == other_framebuffer.get() && pipeline.frame_index() == other_history,
               "switching one camera's denoiser must preserve the other camera's history");
        prepare(first_camera, CameraVisionDenoiser::ReLAX, false);
        expect(pipeline.frame_index() == 0, "switching back to RELAX must reset REBLUR history");
        render(pipeline, "denoiser-camera-401-raw-RELAX");
        prepare(first_camera, CameraVisionDenoiser::ReBLUR, false);
        render(pipeline, "denoiser-camera-401-raw-REBLUR");
        const auto disabled_framebuffer = pipeline.renderer().frame_buffer_sp();
        prepare(first_camera, CameraVisionDenoiser::ReBLUR);
        expect(pipeline.frame_buffer() == disabled_framebuffer.get() && pipeline.frame_index() == 0,
               "enabling a REBLUR view created while disabled must reuse its lobe kernels with fresh history");
        render(pipeline, "denoiser-camera-401-REBLUR-enabled");
        prepare(first_camera, CameraVisionDenoiser::ReLAX);
        render(pipeline, "denoiser-camera-401-RELAX");
        const auto relax_framebuffer = pipeline.renderer().frame_buffer_sp();
        const auto default_relax_history = pipeline.frame_index();
        auto* default_relax = dynamic_cast<vision::IlluminationIntegrator*>(pipeline.renderer().integrator().get())->denoiser();
        prepare(first_camera, CameraVisionDenoiser::ReLAX, true, vision::DataWrap::object(), default_relax->relax_settings());
        expect(pipeline.frame_index() == default_relax_history,
               "applying unchanged effective RELAX defaults must preserve history even when JSON changes");
        const auto relax_parameters = vision::DataWrap::parse(R"({"diffuse_history":12,"specular_history":16,"diffuse_fast_history":4,"specular_fast_history":5,"history_fix_frames":2,"history_fix_stride":8,"history_fix_normal_power":4,"variance_history_threshold":2,"diffuse_prepass":0,"specular_prepass":25,"min_hit_weight":0.5,"atrous_iterations":3,"diffuse_phi":4,"specular_phi":2,"lobe_fraction":0.25,"roughness_fraction":0.5,"specular_variance_boost":1,"specular_lobe_slack":0.125,"color_box_sigma":3,"depth_threshold":0.03125,"luminance_relaxation":0.75,"normal_relaxation":0.5,"roughness_relaxation":0.25,"antilag_acceleration":0.5,"antilag_spatial_sigma":2,"antilag_temporal_sigma":1,"antilag_reset":0.75,"anti_firefly":true,"roughness_stopping":false,"reconstruction":1})");
        prepare(first_camera, CameraVisionDenoiser::ReLAX, true, parameters, relax_parameters);
        expect(pipeline.frame_buffer() == relax_framebuffer.get() && pipeline.frame_index() == 0,
               "RELAX parameter edits must reset history without recreating the framebuffer");
        filter = dynamic_cast<vision::IlluminationIntegrator*>(pipeline.renderer().integrator().get())->denoiser();
        const auto relax_applied = filter->relax_settings();
        expect(filter->impl_type() == "ReLAX" && relax_applied == relax_parameters,
               "all thirty editor values must reach the actual RELAX filter independently of REBLUR");
        vision::DenoiserDesc relax_desc{"ReLAX"};
        for (const auto& [key, value] : relax_applied.items()) relax_desc.set_value(key, value);
        const auto relax_source = vision::Node::create_shared<vision::Denoiser>(relax_desc);
        expect(relax_source->relax_settings() == relax_applied,
               "RELAX scene descriptors must load all exposed parameters");
        relax_source->set_relax_settings(vision::DataWrap::parse(R"({"diffuse_history":7})"));
        const auto relax_partial = relax_source->relax_settings();
        expect(relax_partial["diffuse_history"] == 7 && relax_partial["specular_history"] == 16 &&
                   relax_partial["reconstruction"] == 1 && relax_partial["roughness_stopping"] == false,
               "partial RELAX camera overrides must retain scene values");
        relax_source->set_relax_settings(vision::DataWrap::parse("{}"));
        expect(relax_source->relax_settings() == relax_applied,
               "clearing RELAX overrides must restore source settings");
        render(pipeline, "RELAX-edited-parameters");
        const auto relax_history = pipeline.frame_index();
        prepare(first_camera, CameraVisionDenoiser::ReLAX, true, parameters, relax_parameters);
        expect(pipeline.frame_index() == relax_history,
               "unchanged RELAX parameters must preserve temporal history");
        prepare(second_camera, CameraVisionDenoiser::ReLAX);
        expect(pipeline.frame_buffer() == other_framebuffer.get() && pipeline.frame_index() == other_history,
               "RELAX edits must preserve the other camera's history");
        prepare(first_camera, CameraVisionDenoiser::Scene);
        render(pipeline, "denoiser-camera-401-scene-default");
        pipeline.activate_view_context(0);
        pipeline.set_output_denoise(false);
        pipeline.commit_command();
        pipeline.remove_view_context(first_camera);
        pipeline.remove_view_context(second_camera);
        Corona::Ecs::destroy(first_camera);
        Corona::Ecs::destroy(second_camera);
    }
    static void check_independent_stable_planes(OpticsSystem& system, vision::Pipeline& pipeline) {
        auto prepare = [&](std::uintptr_t handle, bool enabled) {
            expect(system.prepare_vision_camera_view(system.active_vision_runtime(), handle,
                       16, 16, false, false, enabled), "stable-plane view must prepare");
            expect(pipeline.renderer().integrator()->stable_planes_enabled() == enabled &&
                       pipeline.renderer().integrator()->impl_type() == "rt" &&
                       !pipeline.output_desc().denoise && !pipeline.frame_buffer()->enable_accumulation(),
                   "stable-plane toggles must preserve ReSTIR, denoise and accumulation settings");
        };
        prepare(301, true);
        render(pipeline, "stable-planes-camera-301-on");
        const auto first_history = pipeline.frame_index();
        const auto first_integrator = pipeline.renderer().integrator();
        const auto first_framebuffer = pipeline.renderer().frame_buffer_sp();
        prepare(302, false);
        render(pipeline, "stable-planes-camera-302-off");
        const auto other_history = pipeline.frame_index();
        prepare(301, true);
        expect(pipeline.frame_index() == first_history,
               "another camera's stable-plane preference must preserve this camera's history");
        prepare(301, false);
        expect(pipeline.frame_index() == 0 && pipeline.renderer().integrator() == first_integrator &&
                   pipeline.frame_buffer() == first_framebuffer.get(),
               "stable-plane toggle must reset history while retaining the renderer");
        render(pipeline, "stable-planes-camera-301-off");
        const auto disabled_history = pipeline.frame_index();
        prepare(301, false);
        expect(pipeline.frame_index() == disabled_history,
               "reapplying the same stable-plane preference must retain history");
        prepare(302, false);
        expect(pipeline.frame_index() == other_history,
               "toggling one camera must preserve another camera's ReSTIR history");
        prepare(301, true);
        expect(pipeline.frame_index() == 0 && pipeline.renderer().integrator() == first_integrator,
               "re-enabling stable planes must reuse the renderer and clear stale history");
        render(pipeline, "stable-planes-camera-301-reenabled");
        pipeline.activate_view_context(0);
    }
    static void check_independent_accumulation(OpticsSystem& system, vision::Pipeline& pipeline,
                                              const char* algorithm) {
        Corona::CameraDevice camera;
        camera.width = 16; camera.height = 16;
        camera.position = {0.f, 0.f, -3.f}; camera.forward = {0.f, 0.f, 1.f};
        camera.world_up = {0.f, 1.f, 0.f}; camera.fov = 45.f;
        // A single diffuse receiver needs DI. Keep its required pixel-center
        // sampling across the toggle while the light samples continue to vary.
        const bool restir = std::string_view(algorithm) == "rt";
        struct CenteredSamples {
            const char* key = "VISION_RESTIR_PRIMARY_JITTER";
            std::string previous = std::getenv(key) ? std::getenv(key) : "";
            void set(const char* value) const {
#ifdef _WIN32
                _putenv_s(key, value);
#else
                if (*value) setenv(key, value, 1); else unsetenv(key);
#endif
            }
            CenteredSamples() { set("0"); }
            ~CenteredSamples() { set(previous.c_str()); }
        };
        std::optional<CenteredSamples> centered;
        if (restir) centered.emplace();
        const auto direct_only = vision::DataWrap::parse(R"({"indirect":{"open":false}})");
        for (const bool denoise : {false, true}) {
            auto prepare = [&](std::uintptr_t handle, bool accumulation) {
                expect(system.prepare_vision_camera_view(system.active_vision_runtime(), handle,
                           16, 16, denoise, accumulation, true, CameraVisionDenoiser::ReBLUR,
                           vision::DataWrap::object(), vision::DataWrap::object(), vision::DataWrap::object(),
                           restir ? direct_only : vision::DataWrap::object()),
                       "independent accumulation view must prepare");
                expect(!pipeline.renderer().integrator()->render_incompatibility(), "accumulation fixture must support rendering");
                expect(pipeline.frame_buffer()->enable_accumulation() == accumulation &&
                           pipeline.output_desc().denoise == denoise &&
                           pipeline.renderer().integrator()->impl_type() == algorithm,
                       "accumulation must not change the algorithm or denoiser preference");
            };
            prepare(201, false);
            Vision::sync_vision_camera(pipeline, camera);
            render(pipeline, "accumulation-off");
            prepare(201, true);
            expect(pipeline.frame_index() == 0, "enabling accumulation must restart at sample zero");
            auto* fb = pipeline.frame_buffer();
            std::vector<vision::float4> first(pipeline.pixel_num()), second(first.size()), average(first.size());
            pipeline.upload_data();
            pipeline.display(1.0 / 60.0);
            pipeline.stream() << fb->rt_buffer().device_buffer().download(first.data())
                              << vision::synchronize() << vision::commit();
            pipeline.upload_data();
            // External display still needs the accumulated linear image.
            pipeline.display_linear(1.0 / 60.0);
            pipeline.stream() << fb->rt_buffer().device_buffer().download(second.data())
                              << fb->accumulation_buffer().device_buffer().download(average.data())
                              << vision::synchronize() << vision::commit();
            for (size_t i = 0; i < first.size(); ++i) {
                expect(std::isfinite(average[i].x) &&
                           std::abs(average[i].x - (first[i].x + second[i].x) * 0.5f) < 0.0001f &&
                           std::abs(average[i].y - (first[i].y + second[i].y) * 0.5f) < 0.0001f &&
                           std::abs(average[i].z - (first[i].z + second[i].z) * 0.5f) < 0.0001f,
                       "the checkbox must average real consecutive GPU output samples");
            }
            const auto history = pipeline.frame_index();
            prepare(202, false);
            render(pipeline, "other-camera-no-accumulation");
            prepare(201, true);
            expect(pipeline.frame_index() == history, "another camera must preserve this camera's samples");
            Vision::sync_vision_camera(pipeline, camera);
            expect(pipeline.frame_index() == history, "stationary camera must retain accumulated samples");
            camera.position.x += 0.1f;
            Vision::sync_vision_camera(pipeline, camera);
            expect(pipeline.frame_index() == 0, "camera movement must restart either accumulating algorithm");
            pipeline.stream() << fb->accumulation_buffer().device_buffer().download(average.data())
                              << vision::synchronize() << vision::commit();
            for (const auto& pixel : average) {
                expect(pixel.x == 0.f && pixel.y == 0.f && pixel.z == 0.f,
                       "movement must clear the accumulated pixel buffer");
            }
            render(pipeline, "accumulation-after-movement");
            prepare(201, false);
            expect(pipeline.frame_index() == 0, "disabling accumulation must discard accumulated history");
            render(pipeline, "accumulation-disabled-again");
        }
        pipeline.activate_view_context(0);
        pipeline.set_output_denoise(false);
    }
    static void check_stationary_history_reset(vision::Pipeline& pipeline) {
        pipeline.activate_global_context();
        pipeline.invalidate();
        pipeline.display(1.0 / 60.0);
        std::vector<vision::float4> first(pipeline.pixel_num()), restarted(first.size());
        pipeline.final_picture(pipeline.output_desc(), first.data());
        // Build stationary boundary history well beyond the interior EMA window.
        for (int i = 0; i < 320; ++i) pipeline.display(1.0 / 60.0);
        expect(pipeline.frame_index() == 321u, "stationary rendering must advance its sample sequence");
        pipeline.invalidate();
        pipeline.display(1.0 / 60.0);
        pipeline.final_picture(pipeline.output_desc(), restarted.data());
        for (size_t i = 0; i < first.size(); ++i) {
            expect(std::isfinite(restarted[i].x) &&
                   std::abs(first[i].x - restarted[i].x) < 1e-6f &&
                   std::abs(first[i].y - restarted[i].y) < 1e-6f &&
                   std::abs(first[i].z - restarted[i].z) < 1e-6f,
                   "explicit invalidation must discard long rendering history on its first frame");
        }
        std::cout << "PASS: stationary rendering history resets after 321 frames\n";
    }
    static void check_realtime_camera_history(vision::Pipeline& pipeline) {
        Corona::CameraDevice camera;
        camera.width = 16; camera.height = 16;
        camera.position = {0.f, 0.f, -3.f}; camera.forward = {0.f, 0.f, 1.f};
        camera.world_up = {0.f, 1.f, 0.f}; camera.fov = 45.f;
        Vision::sync_vision_camera(pipeline, camera);
        pipeline.upload_data();
        render(pipeline, "denoiser-before-camera-motion");
        const auto initial_frame = pipeline.frame_index();
        std::vector<vision::float4> before(pipeline.pixel_num()), after(before.size());
        pipeline.final_picture(pipeline.output_desc(), before.data());
        for (unsigned i = 0; i < 16; ++i) {
            camera.position.x += 0.01f;
            camera.forward.x += 0.005f;
            Vision::sync_vision_camera(pipeline, camera);
            expect(pipeline.frame_index() == initial_frame + i,
                   "realtime camera movement must retain denoiser reprojection history and sample sequence");
            pipeline.upload_data();
            pipeline.display(1.0 / 60.0);
        }
        pipeline.final_picture(pipeline.output_desc(), after.data());
        float difference = 0.f;
        for (size_t i = 0; i < after.size(); ++i) {
            expect(std::isfinite(after[i].x) && std::isfinite(after[i].y) && std::isfinite(after[i].z),
                   "moving realtime output must remain finite");
            difference += std::abs(after[i].x - before[i].x);
        }
        expect(difference > 0.01f, "retaining history must still render the new camera pose");
        camera.fov += 5.f;
        Vision::sync_vision_camera(pipeline, camera);
        expect(pipeline.frame_index() == 0, "projection changes must discard incompatible history");
        pipeline.upload_data();
        pipeline.display(1.0 / 60.0);
        camera.width = 24;
        Vision::sync_vision_camera(pipeline, camera);
        expect(pipeline.frame_index() == 0 && pipeline.resolution().x == 24,
               "resizing must discard old history and allocate the new output");
        pipeline.upload_data();
        render(pipeline, "denoiser-after-camera-resize");
        camera.width = 16;
        Vision::sync_vision_camera(pipeline, camera);
        pipeline.upload_data();
        std::cout << "PASS: realtime camera translation/rotation preserves history; projection/resize resets\n";
    }
    // Optional real-scene latency probe, using the editor's production view
    // preparation path. Kept out of CTest because scene shader cold starts vary.
    // Explicit profiling mode: scene unchanged, same runtime/view path as editor.
    // Optional visual regression capture uses the same camera adapter and active
    // view context as OpticsSystem's editor render loop. It is not a CTest job.
    static void check_engine_modes(OpticsSystem& system) {
        Corona::CameraDevice camera;
        camera.width = 16; camera.height = 16;
        camera.position = {0.f, 0.f, -3.f}; camera.forward = {0.f, 0.f, 1.f};
        camera.world_up = {0.f, 1.f, 0.f}; camera.fov = 45.f;
        expect(system.load_engine_built_vision_scene(CameraVisionRenderMode::ReSTIR),
               "engine-built ReSTIR must initialize");
        auto engine_restir = vision::Global::instance().pipeline_shared();
        Vision::sync_vision_camera(*engine_restir, camera);
        expect(engine_restir->renderer().integrator()->impl_type() == "rt",
               "engine-built mode must select rt");
        expect(engine_restir->frame_buffer()->rays().size() == 0u &&
                   engine_restir->frame_buffer()->rt_buffer().device_buffer().size() == 0u &&
                   !engine_restir->frame_buffer()->view_texture(),
               "an unused embedded base must not allocate per-pixel buffers or a display image");
        // The fixture registers no engine geometry or environment. Its empty
        // engine-built scene must remain finite and black through both modes.
        // There is no light distribution for DI to sample in this scene.
        const auto unlit = vision::DataWrap::parse(R"({"direct":{"open":false}})");
        engine_restir->renderer().integrator()->set_settings(unlit);
        render(*engine_restir, "Engine-ReSTIR", false);
        expect(engine_restir->frame_buffer()->rays().size() == engine_restir->pixel_num() &&
                   engine_restir->frame_buffer()->rt_buffer().device_buffer().size() == engine_restir->pixel_num() &&
                   engine_restir->frame_buffer()->view_texture(),
               "the first actual base render must prepare its pixel buffers and display image");
        system.apply_vision_render_mode(CameraVisionRenderMode::ProgressivePathTracing);
        auto engine_pt = vision::Global::instance().pipeline_shared();
        Vision::sync_vision_camera(*engine_pt, camera);
        expect(engine_pt != engine_restir && engine_pt->renderer().integrator()->impl_type() == "pt" &&
                   engine_pt->frame_buffer()->enable_accumulation(),
               "engine-built switch must replace rt with progressive pt");
        expect(engine_pt->frame_buffer()->accumulation_buffer().device_buffer().size() == 0u &&
                   engine_pt->frame_buffer()->rays().size() == 0u &&
                   engine_pt->frame_buffer()->rt_buffer().device_buffer().size() == 0u,
               "resizing an unused progressive base must not allocate pixel or accumulation buffers");
        render(*engine_pt, "Engine-Progressive", false);
        expect(engine_pt->frame_buffer()->accumulation_buffer().device_buffer().size() == engine_pt->pixel_num(),
               "the first progressive base render must prepare its accumulation buffer");
        system.apply_vision_render_mode(CameraVisionRenderMode::ReSTIR);
        auto engine_return = vision::Global::instance().pipeline_shared();
        Vision::sync_vision_camera(*engine_return, camera);
        expect(engine_return != engine_pt && engine_return->renderer().integrator()->impl_type() == "rt" &&
                   !engine_return->frame_buffer()->enable_accumulation(),
               "engine-built return must recreate ReSTIR history");
        engine_return->renderer().integrator()->set_settings(unlit);
        render(*engine_return, "Engine-ReSTIR-return", false);
        engine_restir.reset(); engine_pt.reset(); engine_return.reset();
    }
    static void check_shared_buffer_handoff(ocarina::Device& device) {
        // Exercise an odd buffer length and independent consumers. Each lane
        // remains in flight until it is reused, just like the two camera windows.
        constexpr uint32_t words = 257;
        using Data = std::array<uint32_t, words>;
        struct Lane {
            ocarina::GpuBuffer<uint32_t> producer;
            HardwareBuffer shared;
            HardwareBuffer readback{std::tuple_size_v<Data>, sizeof(uint32_t), HardwareBuffer::Usage::StorageBuffer};
            HardwareExecutor consumer;
            Data expected{};
            bool submitted{};
        };
        std::array<Lane, 2> lanes;
        auto stream = device.create_stream();
        const auto retire = [](Lane& lane) {
            if (!lane.submitted) return;
            lane.consumer.wait();
            Data actual{};
            expect(lane.readback.copyToData(actual) && actual == lane.expected,
                   "consumer must read the current camera and frame in all 257 words");
        };
        for (auto& lane : lanes) {
            lane.producer = device.create_buffer<uint32_t>(words, "handoff test");
            lane.shared = Vision::shared_vision_buffer(lane.producer);
            expect(lane.shared == lane.producer.native(), "the consumer must use the producer's allocation");
        }
        bool rejected_slice = false;
        try {
            (void)Vision::shared_vision_buffer(lanes[0].producer.view(1, words - 1));
        } catch (const std::invalid_argument&) {
            rejected_slice = true;
        }
        expect(rejected_slice, "sharing a plain allocation must not silently discard a view offset");
        for (uint32_t frame = 0; frame < 48; ++frame) {
            auto& lane = lanes[frame % lanes.size()];
            retire(lane);
            for (uint32_t i = 0; i < words; ++i) lane.expected[i] = frame * words + i;
            stream << lane.producer.upload(lane.expected.data()) << ocarina::commit();
            stream.last_submission().wait_on(lane.consumer);
            (lane.consumer << lane.shared.copyTo(lane.readback)).commit();
            lane.submitted = true;
        }
        for (auto& lane : lanes) retire(lane);
        std::cout << "PASS: 48 two-lane Horizon buffer handoffs\n";
    }

    // Drive the production Optics update from scene to published image. No
    // native window is needed. A real GPU reader stands in for the compositor.
    static void check_window_output(EntityId scene, EntityId actor, EntityId mesh_id, EntityId optics) {
        using namespace std::chrono_literals;
        GeometrySystem geometry;
        OpticsSystem system;
        expect(system.initialize(nullptr), "Optics initialization failed");
        system.geometry_system_ = &geometry;
        auto& events = PresentationEvents::instance();
        events.open();
        WindowInfo window{{118, 7}, nullptr, false, {64, 48, 64, 48, 0, 0, true}};
        WindowEvents::instance().opened(window);

        // Seed the receiver's GPU mesh before the initial scene snapshot.
        // Vision uses the imported model, the overlay uses the mesh slots.
        auto material = std::make_shared<Materials::Principled>();
        material->surface.base_color = {1.f, 0.f, 0.f, 1.f};
        Corona::find_optics(optics)->principled = material;
        {
            auto& mesh = Corona::find_geometry(mesh_id)->mesh_handles.emplace_back();
            using Vertex = std::array<float, 8>;
            const std::array vertices{Vertex{-1.f, -1.f, 3.5f}, Vertex{0.f, 1.f, 3.5f}, Vertex{1.f, -1.f, 3.5f}};
            const std::array indices{0u, 1u, 2u};
            mesh.vertex_count = mesh.index_count = 3;
            mesh.max_index = 2;
            mesh.vertexBuffer = mesh.vertexStorageBuffer = HardwareBuffer(vertices, HardwareBuffer::Usage::StorageBuffer);
            mesh.indexBuffer = mesh.indexStorageBuffer = HardwareBuffer(indices, HardwareBuffer::Usage::StorageBuffer);
            mesh.textureBuffer = HardwareImage(1, 1, HardwareImage::Format::RGBA8_UNORM, HardwareImage::Usage::SampledImage);
        }

        const auto handle = create_test_camera();
        auto* camera = Corona::find_camera(handle);
        camera->position = {0.f, 0.f, -3.f};
        camera->forward = {0.f, 0.f, 1.f};
        camera->world_up = {0.f, 1.f, 0.f};
        camera->vision_denoise = false;
        camera->vision_accumulation = true;
        Corona::find_scene(scene)->camera_handles = {handle};
        expect(system.set_camera_window(handle, window.key), "camera assignment failed");
        system.update();
        auto bindings = events.drain();
        expect(bindings.size() == 1, "missing camera binding");
        auto& binding = std::get<LayerBindingChanged>(bindings.front());
        expect(binding.window == window.key && binding.layer == LayerId::First &&
               binding.source && binding.requires_successful_step, "invalid camera binding");

        ImageReader reader(binding.source);
        Gpu::Queue queue;
        const auto read_center = [&] {
            auto input = reader.acquire(queue);
            expect(input && input->metadata().width == window.geometry.pixel_width &&
                   input->metadata().height == window.geometry.pixel_height, "invalid camera extent");
            auto staging = HardwareBuffer::readback(input->image().transferByteSize());
            queue.wait(input->ready());
            auto done = queue.stream() << input->image().copyTo(staging) << Gpu::commit();
            input->consumed(done);
            queue.wait_completed(done);
            using Pixel = std::array<std::uint16_t, 4>;
            const auto width = window.geometry.pixel_width, height = window.geometry.pixel_height;
            std::vector<Pixel> pixels(width * height);
            expect(staging.copyToData(std::span(pixels)), "camera readback failed");
            return pixels[(height / 2) * width + width / 2];
        };
        constexpr std::array<std::uint16_t, 4> red{0x3c00, 0, 0, 0x3c00};
        expect(read_center() != red, "background is indistinguishable from the test overlay");

        // Only the follow-camera flag changes. The actual raster and composite
        // passes must precede both outputs on this frame.
        Corona::find_follow_camera(actor)->enabled = true;
        const auto capture = [&](const char* path) {
            auto completion = std::make_shared<std::promise<bool>>();
            auto done = completion->get_future();
            OpticsScreenshotCommandChannel::instance().commands().push(
                OpticsScreenshotCommand{handle, path, completion, std::chrono::steady_clock::now() + 90s});
            system.update();
            expect(done.wait_for(0s) == std::future_status::ready, "screenshot did not complete");
            expect(done.get(), "screenshot export failed");
            Resource::ResourceCache cache;
            auto image = std::dynamic_pointer_cast<Resource::Image>(Resource::ImageParser{}.import_from(path, cache));
            expect(image && image->get_width() == window.geometry.pixel_width &&
                   image->get_height() == window.geometry.pixel_height && image->get_channels() >= 3,
                   "invalid screenshot");
            const auto* center = image->get_data() + image->get_channels() *
                ((image->get_height() / 2) * image->get_width() + image->get_width() / 2);
            return center[0] == 255 && center[1] == 0 && center[2] == 0;
        };
        expect(capture("engine-scene-test-assets/overlay.png"), "camera screenshot missed the overlay");
        expect(read_center() == red, "overlay publication contains pre-overlay pixels");
        window.geometry.pixel_width = 80;
        WindowEvents::instance().changed(window);
        system.update();
        expect(read_center() == red && events.drain().empty(), "resize lost the binding or overlay");
        expect(!reader.receipt().uploads, "GPU source required a CPU upload");

        expect(system.set_camera_window(handle, {}), "camera detach failed");
        expect(!capture("engine-scene-test-assets/offscreen.png"), "offscreen capture reused window contents");
        auto detached = events.drain();
        expect(detached.size() == 1 && !std::get<LayerBindingChanged>(detached.front()).source,
               "offscreen capture retained or recreated a window binding");
        WindowClose close;
        WindowEvents::instance().closing(window.key, close);
        system.update();
        expect(reader.closed(), "closed window retained an image");
        system.shutdown();
        events.close();
        Corona::find_scene(scene)->camera_handles.clear();
        destroy_test_camera(handle);
    }

    static void check_shared_display(vision::Pipeline& pipeline, CameraDevice camera) {
        const auto resolution = pipeline.frame_buffer()->resolution();
        check_shared_buffer_handoff(pipeline.device());
        Vision::VisionZeroCopyBridge bridge;
        using Pixel = std::array<uint16_t, 4>;
        constexpr uint16_t one = 0x3c00;  // IEEE 754 binary16 encoding of 1.0.
        HardwareImage target(resolution.x, resolution.y, HardwareImage::Format::RGBA16_FLOAT,
                             HardwareImage::Usage::SampledStorageImage);
        expect(target.transferByteSize() == uint64_t(resolution.x) * resolution.y * sizeof(Pixel),
               "shared display must contain one RGBA16F texel per pixel");
        {
            auto readback = HardwareBuffer::readback(target.transferByteSize());
            uint64_t previous_serial = 0;
            // Tone mapping and gamma correction both write opaque alpha. A zero
            // sentinel catches either pass running on the external-only frame.
            const auto& view = pipeline.frame_buffer()->view_texture();
            std::vector<vision::float4> sentinel(pipeline.pixel_num(), ocarina::make_float4(0.f));
            view.upload_immediately(sentinel.data());
            for (int frame = 0; frame < 3; ++frame) {
                pipeline.upload_data();
                if (frame == 0) pipeline.display_linear(1.0 / 60.0);
                else pipeline.display(1.0 / 60.0);
                if (frame < 2) {
                    view.download_immediately(sentinel.data());
                    expect(sentinel.front().w == (frame == 0 ? 0.f : 1.f),
                           "only the external frame may skip the standalone display texture");
                }
                expect(bridge.render_display(pipeline, target, 1.f, nullptr) &&
                           bridge.valid() && !bridge.failed(),
                       "consecutive Vision frames must resolve into the same presentation image");
                HardwareExecutor consumer;
                expect(bridge.ready().serial != 0 && bridge.ready().serial != previous_serial,
                       "each display frame must publish a new GPU dependency");
                previous_serial = bridge.ready().serial;
                bridge.ready().wait_on(consumer);
                (consumer << target.copyTo(readback)).commit().wait();
                Pixel pixel{};
                expect(readback.copyToData(pixel) && pixel[3] == one,
                       "display consumer must observe the resolved alpha");
            }
        }
        // Exercise the same GPU hit query as Pipeline::on_touch on the displayed scene.
        const auto pick_center = [&] {
            auto* fb = pipeline.frame_buffer();
            auto& hits = fb->hit_buffer();
            pipeline.stream() << fb->compute_hit(0, {resolution.x / 2, resolution.y / 2})
                              << hits.download(0, 1) << ocarina::synchronize() << ocarina::commit();
            return hits[0];
        };
        auto hit = pick_center();
        expect(!hit.is_miss() && hit.inst_id == 0, "center pixel must pick the receiver instance");
        camera.forward = {0, 0, -1};
        Vision::sync_vision_camera(pipeline, camera);
        pipeline.upload_data();
        expect(pick_center().is_miss(), "picking away from the receiver must clear the previous hit");
        // A target resized before its framebuffer must be rejected before dispatch.
        HardwareImage resized(resolution.x + 1, resolution.y, HardwareImage::Format::RGBA16_FLOAT,
                              HardwareImage::Usage::SampledStorageImage);
        expect(!bridge.render_display(pipeline, resized, 1.f, nullptr) && bridge.failed() &&
                   !bridge.valid() && !bridge.ready().serial,
               "mismatched framebuffer must fail instead of publishing stale pixels");
        expect(!bridge.render_display(pipeline, target, 1.f, nullptr),
               "a failed bridge must remain stopped until view recreation");

        Vision::VisionZeroCopyBridge recreated;
        expect(recreated.render_display(pipeline, target, 1.f, nullptr),
               "view recreation must restore shared GPU display after a failure");
        Vision::VisionZeroCopyBridge empty;
        expect(!empty.render_display(pipeline, {}, 1.f, nullptr) && empty.failed() &&
                   !empty.render_display(pipeline, target, 1.f, nullptr),
               "a missing display target must latch failure without retrying each frame");
        std::cout << "PASS: Vulkan shared display, reuse, resize, failure latch and recreation\n";
    }

    static void check_hotfix_renderers(vision::Pipeline& pipeline) {
        struct Context {
            uint64_t id;
            vision::uint2 resolution;
            vision::DataWrap settings;
            vision::FrameBuffer* framebuffer{};
            vision::Sensor* sensor{};
            const vision::Integrator* integrator{};
            const vision::LightSampler* light_sampler{};
        };
        std::array<Context, 3> contexts{{
            {0u, ocarina::make_uint2(16u, 16u)},
            {401u, ocarina::make_uint2(12u, 10u)},
            {402u, ocarina::make_uint2(8u, 14u)}}};
        pipeline.set_output_denoise(false);
        for (std::size_t i = 0; i < contexts.size(); ++i) {
            auto& context = contexts[i];
            if (context.id != 0u) {
                expect(pipeline.create_view_context(context.id, context.resolution),
                       "hotfix fixture must create both camera views");
            }
            expect(pipeline.activate_view_context(context.id), "hotfix view must activate");
            CameraDevice camera;
            camera.width = context.resolution.x; camera.height = context.resolution.y;
            camera.position = {0, 0, -3}; camera.forward = {0, 0, 1}; camera.world_up = {0, 1, 0};
            Vision::sync_vision_camera(pipeline, camera);
            auto* framebuffer = pipeline.frame_buffer();
            framebuffer->set_enable_accumulation(true);
            framebuffer->auto_manage_accumulation_buffer(true);
            const float rr_threshold = 0.25f + 0.125f * static_cast<float>(i);
            pipeline.renderer().integrator()->set_settings(vision::DataWrap{{"rr_threshold", rr_threshold}});
            expect(pipeline.renderer().integrator()->settings()["rr_threshold"] == rr_threshold,
                   "hotfix fixture must assign distinct view settings");
            pipeline.invalidate();
            render(pipeline, "hotfix-before-replacement");
            context.settings = pipeline.renderer().integrator()->settings();
            context.framebuffer = framebuffer;
            context.sensor = pipeline.scene().sensor().get();
            context.integrator = pipeline.renderer().integrator().get();
            context.light_sampler = pipeline.renderer().light_sampler().get();
        }

        auto& registry = vision::ModuleInterface::instance();
        const auto* integrator_factory = registry.find_constructor(
            pipeline.renderer().integrator()->class_name());
        const auto* light_sampler_factory = registry.find_constructor(
            pipeline.renderer().light_sampler()->class_name());
        expect(integrator_factory && light_sampler_factory,
               "loaded PT and light sampler must expose their actual hotfix factories");
        // Use the same observer replacement path as a successful patch/history
        // change. The CPU fixture separately exercises actual patch builds.
        vision::HotfixSystem::instance().update_objects({integrator_factory, light_sampler_factory});
        pipeline.before_render();
        expect(pipeline.frame_buffer() == contexts.back().framebuffer &&
                   pipeline.scene().sensor().get() == contexts.back().sensor,
               "hotfix preparation must retain the active nonbase renderer and sensor");

        for (const auto& context : contexts) {
            expect(pipeline.activate_view_context(context.id), "hotfix must retain every view");
            expect(pipeline.renderer().integrator().get() != context.integrator &&
                       pipeline.renderer().light_sampler().get() != context.light_sampler,
                   "real factories must replace the integrator and light sampler in every renderer");
            expect(pipeline.frame_buffer() == context.framebuffer &&
                       pipeline.scene().sensor().get() == context.sensor &&
                       ocarina::all(pipeline.resolution() == context.resolution) &&
                       pipeline.renderer().integrator()->settings() == context.settings &&
                       pipeline.frame_buffer()->enable_accumulation() && !pipeline.output_desc().denoise,
                   "hotfix must preserve each view's framebuffer, camera, resolution and settings");
            expect(pipeline.frame_index() == 0u,
                   "hotfix preparation must invalidate all accumulated view histories");
            std::vector<vision::float4> history(pipeline.pixel_num());
            pipeline.stream() << pipeline.frame_buffer()->accumulation_buffer().device_buffer().download(history.data())
                              << ocarina::synchronize() << ocarina::commit();
            for (const auto& pixel : history) {
                expect(pixel.x == 0.f && pixel.y == 0.f && pixel.z == 0.f && pixel.w == 0.f,
                       "hotfix must clear accumulated GPU pixels before rendering again");
            }
            pipeline.before_render();
            expect(pipeline.frame_buffer() == context.framebuffer &&
                       pipeline.scene().sensor().get() == context.sensor,
                   "render callback must keep the selected view active");
            // Dispatches the replacement integrator's real GPU kernels and
            // checks finite, lit pixels rather than only restored host state.
            render(pipeline, "hotfix-after-replacement");
        }
        pipeline.activate_view_context(0u);
        pipeline.remove_view_context(401u);
        pipeline.remove_view_context(402u);
        std::cout << "PASS: hotfix rebuilds base and camera GPU kernels while retaining view state\n";
    }
    static void check_sun_direction_update(OpticsSystem& system, vision::Pipeline& pipeline, EnvironmentDevice env) {
        using namespace vision;
        using namespace ocarina;
        auto& runtime = system.active_vision_runtime();
        auto sync = [&] { expect(system.sync_engine_vision_lighting(runtime, env), "lighting update failed"); };
        env.sun_position = {1.f, .4f, 0.f};
        env.sun_intensity = 10.f;
        sync();
        const bool accumulate = pipeline.renderer().integrator()->impl_type() == "pt";
        for (auto id : {701u, 702u}) {
            expect(system.prepare_vision_camera_view(runtime, id, 16, 16, false, accumulate), "prepare sun direction test view");
            render(pipeline, "sun-direction-before-edit");
        }
        pipeline.activate_view_context(0u);
        auto compile_probe = [&] {
            const auto& sampler = pipeline.renderer().light_sampler();
            const auto sky = sampler->env_index();
            expect(sampler->light_num() == 2u, "fixture needs one sun and one environment");
            ocarina::Kernel kernel = [&](BufferVar<float4> out) {
                SampledWavelengths swl{3u};
                auto n = make_float3(0.f, 1.f, 0.f);
                LightSampleContext ref{make_float3(0.f), n, n};
                auto u = make_float2(.34f, .68f);
                auto sun = sampler->sample_wi(SampledLight{1u - sky, 1.f}, ref, u, swl);
                auto sample = sampler->sample_wi(SampledLight{sky, 1.f}, ref, u, swl);
                auto miss = sampler->evaluate_miss_wi(ref, normalize(make_float3(1.f, .4f, 0.f)), swl);
                out.write(0u, make_float4(normalize(sun.p_light - ref.pos), miss.pdf));
                out.write(1u, make_float4(miss.L.vec3(), sample.eval.pdf));
                out.write(2u, make_float4(normalize(sample.p_light - ref.pos), sun.eval.L.vec3().x));
            };
            return pipeline.device().compile(kernel, "sun-direction-probe");
        };
        auto output = pipeline.device().create_buffer<float4>(3);
        auto read = [&](auto& shader) {
            std::array<float4, 3> values{};
            pipeline.stream() << shader(output).dispatch(1u) << output.download(values.data()) << synchronize() << commit();
            return values;
        };
        auto shader = compile_probe();
        auto before = read(shader);
        auto original_sky = pipeline.scene().light_manager().env_light();
        env.sun_position.x = -1.f;
        sync();
        expect(pipeline.scene().light_manager().env_light() == original_sky, "direction edit must preserve the sky");
        for (auto id : {701u, 702u}) {
            expect(pipeline.activate_view_context(id) && pipeline.frame_index() == 0u, "each view must discard old lighting");
        }
        // Compare the first rendered frame, with the pre-edit reservoirs still allocated.
        auto first_frame = [&] {
            expect(pipeline.activate_view_context(701u) && pipeline.frame_index() == 0u, "expected fresh view history");
            pipeline.upload_data();
            pipeline.display(1.0 / 60.0);
            std::vector<float4> pixels(pipeline.pixel_num());
            pipeline.stream() << pipeline.frame_buffer()->rt_buffer().device_buffer().download(pixels.data())
                              << synchronize() << commit();
            pipeline.activate_view_context(0u);
            return pixels;
        };
        const auto rotated = read(shader);
        expect(before[0].x > .9f && rotated[0].x < -.9f && before[0].w > rotated[0].w &&
                   before[1].x > rotated[1].x, "compiled shader must see the rotated sun, radiance and sky PDF");
        env.sun_intensity *= 2.f;
        sync();
        const auto brighter = read(shader);
        expect(rotated[2].w > 0.f && brighter[2].w == 2.f * rotated[2].w && brighter[1].x == rotated[1].x,
               "direct intensity must change the sun alone");
        env.sky_intensity *= 2.f;
        sync();
        expect(pipeline.scene().light_manager().env_light() == original_sky, "intensity edits must preserve the sky");
        const auto after = read(shader);
        expect(after[2].w == brighter[2].w && brighter[1].x > 0.f && after[1].x == 2.f * brighter[1].x &&
                   after[0].w == brighter[0].w && after[1].w == brighter[1].w,
               "sky intensity must scale radiance without changing the sun or sampling distribution");
        const auto live_pixels = first_frame();
        // Force a topology change and compare against fresh tables, including sampling at a fixed random variate.
        const float sky_scale = env.sky_intensity;
        env.sky_intensity = 0.f;
        sync();
        env.sky_intensity = sky_scale;
        sync();
        auto fresh_shader = compile_probe();
        auto fresh = read(fresh_shader);
        for (size_t i = 0; i < fresh.size(); ++i)
            for (size_t c = 0; c < 4; ++c)
                expect(std::abs(fresh[i][c] - after[i][c]) < 1e-5f, "live lighting must match fully rebuilt lighting");
        const auto rebuilt_pixels = first_frame();
        for (size_t i = 0; i < live_pixels.size(); ++i)
            for (size_t c = 0; c < 3; ++c)
                expect(std::abs(live_pixels[i][c] - rebuilt_pixels[i][c]) < 1e-5f,
                       "first frame after the edit must match fully rebuilt lighting");
        env.sun_intensity = 0.f;
        env.sky_intensity = 0.f;
        sync();
        expect(pipeline.activate_view_context(701u), "select dark view");
        render(pipeline, "all-lights-off", false);
        expect(!pipeline.renderer().integrator()->render_incompatibility(), "dark scene must remain renderable");
        env.sky_intensity = sky_scale;
        sync();
        expect(pipeline.activate_view_context(701u), "select sky-only view");
        render(pipeline, "sky-only");
        pipeline.activate_view_context(0u);
        std::cout << "PASS: " << pipeline.renderer().integrator()->impl_type() << " sun direction, intensities, sampling/PDF and view histories\n";
    }

    static void check_model_base_color_texture() {
        auto image = std::make_shared<Resource::Image>("embedded-base-color-test");
        unsigned char pixel[] = {128, 255, 0, 255};
        image->set_data(pixel, 1, 1, 4);
        auto& resources = Resource::ResourceManager::get_instance();
        expect(resources.add_resource(image->get_uid(), image), "register the in-memory model texture");

        auto imported = std::make_shared<MeshMaterialDevice>();
        imported->source.albedo_texture = image->get_uid();
        MeshDevice mesh{};
        mesh.material = imported;
        auto overrides = std::make_shared<Materials::Overrides>(1);
        overrides->front().base_color = std::array{0.5f, 0.25f, 1.f, 1.f};
        OpticsDevice optics{};
        optics.material_overrides = overrides;
        auto material = Vision::create_vision_material(optics, mesh);
        const auto color = material->input_slot("color")->average();
        // sRGB code 128 decodes to 0.21586 in linear space.
        expect(color.size() == 3 && std::abs(color[0] - 0.10793f) < 1e-5f &&
                   color[1] == 0.25f && color[2] == 0.f,
               "model base color must multiply the decoded texture by the resolved factor");
        resources.remove_cache(image->get_uid());
    }

    static void check_material_republication(OpticsSystem& system, vision::Pipeline& pipeline,
                                            EntityId optics, EntityId transform, std::uint64_t model_id) {
        auto& runtime = system.active_vision_runtime();
        auto resource = pipeline.geometry().gpu_resource();
        const auto mesh = pipeline.scene().instances().front()->mesh();
        const auto layout = resource->data().instance_layout_revision();
        const auto uploaded = resource->data().instance_upload_revision();
        const auto builds = resource->build_count();
        const auto visibility = resource->visibility_revision();
        {
            // Fixed material values, independent of the renderer under test. A
            // single sync must publish the edit, without waiting out debounce.
            // This fixture loads the pipeline directly, bypassing init_vision_lazy().
            const auto initialized = system.vision_initialized_;
            system.vision_initialized_ = true;
            const auto instance = pipeline.scene().instances().front();
            auto& materials = pipeline.scene().materials();
            const auto initial_hash = instance->material()->hash();
            const auto index = instance->material()->index();
            const auto original = materials.get_datas(instance->material().get()).host_buffer();
            expect(!original.empty(), "material fixture must use encoded topology data");
            auto previous = original;
            auto publish = [&](std::shared_ptr<const Materials::Overrides> rows) {
                Corona::find_optics(optics)->material_overrides = std::move(rows);
                system.sync_vision_scene_topology(runtime);
                const auto current = instance->material();
                expect(pipeline.scene().instances().front() == instance && current->index() == index &&
                           materials[index] == current && resource->build_count() == builds &&
                           resource->data().instance_layout_revision() == layout &&
                           resource->data().instance_upload_revision() == uploaded,
                       "numeric edits must keep the instance, material ID, instance buffer and AS");
                auto& data = materials.get_datas(current.get());
                auto gpu = data.host_buffer();
                data.device_buffer().download_immediately(gpu.data());
                expect(gpu != previous && gpu == data.host_buffer(),
                       "the new encoded parameters must be on the GPU after one sync");
                previous = std::move(gpu);
            };
            constexpr std::array blue{0.12f, 0.38f, 0.80f, 1.f};
            constexpr std::array red{0.85f, 0.12f, 0.06f, 1.f};
            for (const auto& [expected, roughness] : {std::pair{blue, 0.52f}, std::pair{red, 0.52f},
                                                       std::pair{red, 0.32f}, std::pair{blue, 0.52f}}) {
                auto rows = std::make_shared<Materials::Overrides>(1);
                rows->front().base_color = expected;
                rows->front().roughness = roughness;
                publish(rows);
                const auto color = instance->material()->input_slot("color")->average();
                expect(color.size() >= 3 && std::equal(expected.begin(), expected.begin() + 3, color.begin()) &&
                           instance->material()->input_slot("roughness")->average().at(0) == roughness,
                       "color and roughness must follow the immutable override");
            }
            publish(nullptr);
            expect(previous == original && instance->material()->hash() == initial_hash,
                   "clearing overrides must restore the original GPU parameters and registry key");
            // The same material can be interned across actors. Editing just
            // one owner requires a split, so preflight must leave both intact.
            auto other = std::make_shared<vision::ShapeInstance>(mesh);
            other->set_material(instance->material());
            pipeline.scene().instances().push_back(other);
            Vision::VisionMaterialBindings bindings;
            bindings[optics].surfaces.push_back({0u, blue, {}, 0u});
            auto override_color = std::make_shared<Materials::Overrides>(1);
            override_color->front().base_color = red;
            Corona::find_optics(optics)->material_overrides = override_color;
            expect(!Vision::try_update_vision_materials(pipeline.scene(), bindings) &&
                       other->material() == instance->material() && instance->material()->hash() == initial_hash,
                   "a shared material split must not recolor the other owner");
            pipeline.scene().instances().pop_back();
            auto emissive = std::make_shared<Materials::Overrides>(*override_color);
            emissive->front().emissive = std::array{1.f, 2.f, 3.f};
            Corona::find_optics(optics)->material_overrides = emissive;
            expect(!Vision::try_update_vision_materials(pipeline.scene(), bindings) &&
                       !instance->has_emission() && instance->material()->hash() == initial_hash,
                   "an emission change must wait for the full lighting refresh");
            Corona::find_optics(optics)->material_overrides.reset();
            system.vision_initialized_ = initialized;
        }
        auto edit = std::make_shared<Materials::Overrides>(1);
        edit->front().base_color = std::array{0.3f, 0.7f, 0.1f, 1.f};
        edit->front().emissive = std::array{1.f, 2.f, 3.f};
        Corona::find_optics(optics)->material_overrides = edit;
        const auto changed = system.rebuild_vision_scene(runtime);
        expect(changed.complete() && changed.materials_only && resource->build_count() == builds &&
                   resource->visibility_revision() == visibility &&
                   resource->data().instance_layout_revision() == layout &&
                   resource->data().instance_upload_revision() > uploaded &&
                   pipeline.scene().instances().front()->mesh() == mesh,
               "material changes must upload shading handles while preserving geometry and AS");
        const auto color = pipeline.scene().instances().front()->material()->input_slot("color")->average();
        expect(color.size() >= 3 && std::abs(color[1] - 0.7f) < 1e-5f &&
                   pipeline.scene().instances().front()->has_emission() &&
                   resource->data().instances().host_buffer().front().light_id != vision::InvalidUI32,
               "incremental material changes must refresh both the BSDF and area light");
        Corona::find_optics(optics)->material_overrides.reset();
        expect(system.rebuild_vision_scene(runtime).materials_only &&
                   !pipeline.scene().instances().front()->has_emission() &&
                   resource->data().instances().host_buffer().front().light_id == vision::InvalidUI32,
               "removing emission must drop its light binding without rebuilding geometry");
        const auto &original = *mesh;
        const auto vertices = original.vertex_buffer().native();
        const auto indices = original.triangle_buffer().native();
        Corona::find_transform(transform)->position.x = 0.25f;
        expect(!system.rebuild_vision_scene(runtime).materials_only && resource->visibility_revision() != visibility,
               "a simultaneous transform change must invalidate the material-only path");
        expect(pipeline.scene().instances().front()->mesh() == mesh &&
                   original.vertex_buffer().native() == vertices && original.triangle_buffer().native() == indices,
               "republishing the same static surface must retain both GPU bindings");
        const auto& moved = *pipeline.scene().instances().front();
        const auto expected_bounds = moved.compute_aabb();
        expect(ocarina::all(moved.aabb.lower == expected_bounds.lower) &&
                   ocarina::all(moved.aabb.upper == expected_bounds.upper),
               "a reused mesh must recompute bounds after a transform edit");
        Corona::find_transform(transform)->position.x = 0.f;
        expect(system.rebuild_vision_scene(runtime).complete(), "restore material fixture");
        if (!resource->device().software_trace()) {
            auto* visible = Corona::find_visibility(optics);
            const auto original = system.compute_vision_scene_signature(nullptr, &runtime);
            visible->visible = false;
            system.sync_vision_dynamic_scene(runtime);
            expect(!pipeline.scene().instances().front()->visible() &&
                       system.compute_vision_scene_signature(nullptr, &runtime) == original,
                   "a hidden opaque object must keep its topology");
            auto source = std::make_shared<Materials::Principled>();
            source->surface.emissive = {1.f, 2.f, 3.f};
            source->expressions = std::make_shared<const nlohmann::json>(nlohmann::json{
                {"base_color", {0.3f, 0.7f, 0.1f}}, {"emission", {1.f, 2.f, 3.f}}});
            Corona::find_optics(optics)->principled = source;
            expect(system.compute_vision_scene_signature(nullptr, &runtime) != original,
                   "publishing a revision-zero material while masked must invalidate shading");
            visible->visible = true;
            expect(system.rebuild_vision_scene(runtime).complete() &&
                       pipeline.scene().instances().front()->visible() &&
                       pipeline.scene().instances().front()->has_emission(),
                   "showing a newly emissive instance must restore its light");
            auto masked = std::make_shared<Materials::Principled>();
            masked->expressions = std::make_shared<const nlohmann::json>(nlohmann::json{
                {"base_color", {0.3f, 0.7f, 0.1f}}, {"alpha_mode", "MASK"}, {"alpha_cutoff", 0.3f}});
            Corona::find_optics(optics)->principled = masked;
            const auto cutout = system.rebuild_vision_scene(runtime);
            expect(cutout.complete() && !cutout.materials_only &&
                       pipeline.scene().instances().front()->material()->parameters().alpha_masked &&
                       !pipeline.scene().instances().front()->has_emission(),
                   "enabling alpha testing must refresh intersection state and remove the old light");
            Corona::find_optics(optics)->principled.reset();
            const auto opaque = system.rebuild_vision_scene(runtime);
            expect(opaque.complete() && !opaque.materials_only, "restoring opacity must refresh intersection state");
        }
        // Keep the actor, resource ID and both element counts fixed. The previous
        // binding must not hide a change to either of the source arrays.
        auto& resources = Resource::ResourceManager::get_instance();
        {
            auto source = resources.acquire_write<Resource::Scene>(model_id);
            source->data.meshes.front().vertices.front().position[0] += 1.f;
        }
        expect(system.rebuild_vision_scene(runtime).complete(), "publish edited vertices");
        const auto edited = pipeline.scene().instances().front()->mesh();
        expect(edited != mesh && edited->vertices().front().pos[0] == mesh->vertices().front().pos[0] + 1.f,
               "an in-place vertex edit must invalidate the previous binding");
        {
            auto source = resources.acquire_write<Resource::Scene>(model_id);
            auto& indices = source->data.meshes.front().indices;
            std::swap(indices[1], indices[2]);
        }
        expect(system.rebuild_vision_scene(runtime).complete(), "publish edited indices");
        const auto reversed = pipeline.scene().instances().front()->mesh();
        expect(reversed != edited && reversed->triangles().front().j == edited->triangles().front().k,
               "an in-place winding edit must invalidate the previous binding");
        {
            auto source = resources.acquire_write<Resource::Scene>(model_id);
            auto& receiver = source->data.meshes.front();
            receiver.vertices.front().position[0] = mesh->vertices().front().pos[0];
            std::swap(receiver.indices[1], receiver.indices[2]);
        }
        expect(system.rebuild_vision_scene(runtime).complete() &&
                   pipeline.scene().instances().front()->mesh()->hash() == mesh->hash(),
               "restore the original receiver for material ray queries");
        std::cout << "PASS: material edits, transform bounds and same-size mesh changes\n";
    }

    static void check_material_transmission(vision::Pipeline& pipeline) {
        using namespace vision;
        pipeline.activate_global_context();
        const auto base = std::filesystem::current_path() / "engine-scene-test-assets";
        const float positions[] = {-1.f, -1.f, 0.f, 0.f, 1.f, 0.f, 1.f, -1.f, 0.f};
        std::ofstream(base / "material-inheritance.bin", std::ios::binary).write(
            reinterpret_cast<const char*>(positions), sizeof(positions));
        std::ofstream(base / "material-inheritance.gltf") << R"({
            "asset":{"version":"2.0"},
            "extensionsUsed":["KHR_materials_transmission","KHR_materials_anisotropy"],
            "buffers":[{"uri":"material-inheritance.bin","byteLength":36}],
            "bufferViews":[{"buffer":0,"byteLength":36}],
            "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-1,-1,0],"max":[1,1,0]}],
            "materials":[{"name":"authored-glass","pbrMetallicRoughness":{"metallicFactor":0},
                "extensions":{"KHR_materials_transmission":{"transmissionFactor":0.6},
                    "KHR_materials_anisotropy":{"anisotropyStrength":0.4}}}],
            "meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":0}]}],
            "nodes":[{"mesh":0}],"scenes":[{"nodes":[0]}],"scene":0
        })";
        Resource::ModelImportOptions import_options;
        auto& resources = Resource::ResourceManager::get_instance();
        expect(resources.register_parser<Resource::SceneParser>(), "register full model importer");
        const auto imported_id = resources.import_sync(base / "material-inheritance.gltf", import_options);
        auto imported = resources.acquire_read<Resource::Scene>(imported_id);
        expect(static_cast<bool>(imported), "material inheritance fixture must import");
        const auto found = std::find_if(imported->data.materials.begin(), imported->data.materials.end(),
                                       [](const auto& m) { return m.name == "authored-glass"; });
        if (found != imported->data.materials.end())
            std::cout << "Imported glass: transmission=" << found->transmission
                      << " anisotropic=" << found->anisotropic << '\n';
        expect(found != imported->data.materials.end() && std::abs(found->transmission - 0.6f) < 1e-6f &&
                   std::abs(found->anisotropic - 0.4f) < 1e-6f,
               "authored glTF transmission and anisotropy must survive the model importer");
        // A bare OBJ is geometry, not an authored black specular material. The
        // importer must distinguish its synthesized default from an explicit Ks.
        for (int fixture : {0, 1, 2}) {
            const bool authored = fixture != 0;
            const auto filename = fixture == 2 ? "authored-default-name.obj" :
                                  authored ? "authored-black.obj" : "bare-mirror.obj";
            std::ofstream obj(base / filename);
            if (authored) {
                const auto name = fixture == 2 ? "DefaultMaterial" : "black_specular";
                const auto library = fixture == 2 ? "authored-default.material" : "authored-black.mtl";
                std::ofstream(base / library) << "newmtl " << name << "\nKd 1 1 1\nKs 0 0 0\n";
                obj << "mtllib " << library << "\nusemtl " << name << '\n';
            }
            obj << "v -1 -1 0\nv 0 1 0\nv 1 -1 0\nf 1 2 3\n";
            obj.close();
            const auto model_id = resources.import_sync(base / filename, import_options);
            auto model = resources.acquire_read<Resource::Scene>(model_id);
            expect(model && !model->data.meshes.empty(), "OBJ specular fixture must import");
            const auto& source = model->data.materials.at(model->data.meshes.front().material_index);
            const std::array<float, 3> expected = authored ? std::array{0.f, 0.f, 0.f} : std::array{1.f, 1.f, 1.f};
            expect(source.specular_color == expected,
                   "bare OBJ must inherit neutral specular while authored black Ks must survive");
            if (authored) continue;
            MeshDevice mesh{};
            auto imported_material = std::make_shared<MeshMaterialDevice>();
            imported_material->source = source;
            mesh.material = imported_material;
            OpticsDevice optics{};
            auto edits = std::make_shared<Materials::Overrides>(1);
            edits->front().base_color = std::array{1.f, 1.f, 1.f, 1.f};
            edits->front().metallic = 1.f;
            edits->front().roughness = 0.1f;
            optics.material_overrides = edits;
            auto material = Vision::create_vision_material(optics, mesh);
            pipeline.scene().add_material(material);
            pipeline.scene().instances()[0]->set_material(material);
            pipeline.scene().prepare();
            pipeline.upload_data();
            pipeline.upload_scene_bindless_array();
            Global::SceneGpuContextScope scope{pipeline.geometry().bindless_array(), pipeline.device()};
            auto& sampler = pipeline.renderer().sampler();
            ocarina::Kernel kernel = [&](BufferVar<float4> out) {
                sampler->load_data();
                sampler->set_seed(make_uint2(0u), dispatch_id(), Dimension::PathTracing);
                // 82 degrees from the surface normal, where the bad default
                // previously suppressed an otherwise white metal's reflection.
                auto direction = normalize(make_float3(0.990268f, 0.f, -0.139173f));
                auto ray = make_ray(Float3{-direction * 3.f}, Float3{direction});
                auto hit = pipeline.geometry().trace_closest(ray);
                auto it = pipeline.geometry().compute_surface_interaction(hit, ray);
                auto swl = pipeline.renderer().integrator()->spectrum()->sample_wavelength(sampler);
                MaterialEvaluator evaluator(it, swl);
                pipeline.scene().materials().dispatch(it.material_id(), [&](const Material* current) {
                    current->build_evaluator(evaluator, it, swl);
                });
                const auto sample = evaluator.sample(it.wo, sampler);
                out.write(dispatch_id(), make_float4(sample.eval.safe_throughput().vec3(), cast<float>(sample.valid())));
            };
            auto shader = pipeline.device().compile(kernel, "bare_obj_mirror_grazing");
            std::vector<float4> values(256);
            auto out = pipeline.device().create_buffer<float4>(values.size(), "mirror_samples");
            pipeline.stream() << shader(out).dispatch(static_cast<uint>(values.size()))
                              << out.download(values.data()) << synchronize() << commit();
            float energy = 0.f, valid = 0.f;
            for (const auto& value : values) { energy += value.x * value.w; valid += value.w; }
            std::cout << "Bare OBJ mirror grazing energy=" << energy / values.size() << " valid=" << valid << '\n';
            expect(valid > 240.f && energy / values.size() > 0.9f,
                   "white metal made from bare OBJ must retain grazing reflection on the GPU");
        }
        for (int path : {0, 1, 2}) for (float transmission : {0.f, 1.f}) {
            OpticsDevice optics{};
            MeshDevice mesh{};
            if (path == 1) mesh.material = std::make_shared<MeshMaterialDevice>();
            if (path == 2) {
                auto source = std::make_shared<Materials::Principled>();
                source->expressions = std::make_shared<const nlohmann::json>(nlohmann::json{
                    {"transmission", 0.25f}, {"roughness", 0.3f}});
                optics.principled = source;
            }
            auto edits = std::make_shared<Materials::Overrides>(1);
            edits->front().transmission = transmission;
            edits->front().roughness = 0.1f;
            edits->front().ior = 1.5f;
            optics.material_overrides = edits;
            auto material = Vision::create_vision_material(optics, mesh);
            pipeline.scene().add_material(material);
            pipeline.scene().instances()[0]->set_material(material);
            pipeline.scene().prepare();
            pipeline.upload_data();
            pipeline.upload_scene_bindless_array();
            Global::SceneGpuContextScope scope{pipeline.geometry().bindless_array(), pipeline.device()};
            auto& sampler = pipeline.renderer().sampler();
            ocarina::Kernel kernel = [&](BufferVar<uint2> out) {
                sampler->load_data();
                sampler->set_seed(make_uint2(0u), dispatch_id(), Dimension::PathTracing);
                auto ray = make_ray(Float3{make_float3(0.f, 0.f, 3.f)}, Float3{make_float3(0.f, 0.f, -1.f)});
                auto hit = pipeline.geometry().trace_closest(ray);
                auto it = pipeline.geometry().compute_surface_interaction(hit, ray);
                auto swl = pipeline.renderer().integrator()->spectrum()->sample_wavelength(sampler);
                MaterialEvaluator evaluator(it, swl);
                pipeline.scene().materials().dispatch(it.material_id(), [&](const Material* current) {
                    current->build_evaluator(evaluator, it, swl);
                });
                const auto sample = evaluator.sample(it.wo, sampler);
                // Check both the BSDF classification and the actual outgoing hemisphere.
                const Bool refracted = dot(sample.wi, it.ng) * dot(it.wo, it.ng) < 0.f;
                out.write(dispatch_id(), make_uint2(sample.eval.flags,
                    cast<uint>(sample.valid()) + cast<uint>(refracted) * 2u));
            };
            auto shader = pipeline.device().compile(kernel, "material_override_transmission");
            std::vector<uint2> values(256);
            auto out = pipeline.device().create_buffer<uint2>(values.size(), "transmission_samples");
            pipeline.stream() << shader(out).dispatch(static_cast<uint>(values.size()))
                              << out.download(values.data()) << synchronize() << commit();
            unsigned transmitted = 0, valid = 0;
            for (const auto& value : values) {
                if (!(value.y & 1u)) continue;
                ++valid;
                const bool is_transmission = (value.x & BxDFFlag::Transmission) != 0u;
                expect(is_transmission == ((value.y & 2u) != 0u),
                       "BSDF transmission flags must agree with the outgoing hemisphere");
                if (is_transmission) ++transmitted;
            }
            std::cout << "Material path=" << path << " transmission=" << transmission
                      << " transmitted=" << transmitted << '/' << values.size() << '\n';
            expect(transmission == 0.f ? transmitted == 0 : transmitted > 200,
                   "GPU must use the resolved transmission override, not a stored SDK value or source default");
            expect(valid > 200, "material must produce valid scattering samples");
        }
    }

    static void run(bool shared_display_only = false, bool hotfix_only = false,
                    std::string_view material_test = {}, bool sun_direction_only = false) {
        namespace fs = std::filesystem;
        const auto base = fs::current_path() / "engine-scene-test-assets";
        fs::create_directories(base);
        std::ofstream(base / "receiver.obj") << "v -100 -100 0\nv 0 100 0\nv 100 -100 0\nvn 0 0 -1\nf 1//1 2//1 3//1\n";
        const auto fixture_device = []() -> ocarina::Device* {
            static ocarina::Device device;
            return &device;
        };
        if (material_test != "--window-output") vision::Global::instance().set_device(fixture_device());
        auto& hub = SharedDataHub::instance();
        Resource::ModelImportOptions options; options.scene_geometry = true;
        auto id = Resource::ResourceManager::get_instance().import_sync(base / "receiver.obj", options);
        expect(id != 0, "Corona must import the mesh fixture");
        if (material_test == "--model-emission-texture") {
            auto image = std::make_shared<Resource::Image>("embedded-emission-test");
            unsigned char pixel[] = {128, 255, 0, 255};
            image->set_data(pixel, 1, 1, 4);
            auto& resources = Resource::ResourceManager::get_instance();
            expect(resources.add_resource(image->get_uid(), image), "register the model emission texture");
            auto source = resources.acquire_write<Resource::Scene>(id);
            source->data.meshes.front().material_index = static_cast<uint32_t>(source->data.materials.size());
            auto& material = source->data.materials.emplace_back();
            material.emissive_texture = image->get_uid();
            material.emissive = {4.f, 4.f, 4.f};
        }
        const auto model = Corona::Ecs::create_model_resource_entity(Corona::Ecs::CreateModelResourcePayload{});
        const auto transform = Corona::Ecs::create_transform_entity(Corona::Ecs::CreateTransformPayload{});
        const auto geometry = Corona::Ecs::create_geometry_entity(Corona::Ecs::CreateGeometryPayload{});
        const auto optics = Corona::Ecs::create_optics_entity(Corona::Ecs::CreateOpticsPayload{});
        const auto profile = Corona::Ecs::create_profile_entity(Corona::Ecs::CreateProfilePayload{});
        const auto actor = Corona::Ecs::create_actor_entity(Corona::Ecs::CreateActorPayload{});
        const auto environment = Corona::Ecs::create_environment_entity(Corona::Ecs::CreateEnvironmentPayload{});
        const auto scene = Corona::Ecs::create_scene_entity(Corona::Ecs::CreateScenePayload{});
        { auto* w = Corona::Ecs::try_get<Corona::ModelResource>(model); w->model_id = id; }
        { auto w = Corona::find_geometry(geometry); w->model_resource_handle = model; w->transform_handle = transform; }
        { auto w = Corona::find_optics(optics); w->geometry_handle = geometry; }
        { auto w = Corona::Ecs::try_get<Corona::ProfileDevice>(profile); w->geometry_handle = geometry; w->optics_handle = optics; }
        { auto* profiles = Corona::Ecs::try_get<Corona::Ecs::Profiles>(actor); profiles->handles = {profile}; }
        { auto* w = Corona::Ecs::try_get<Corona::EnvironmentDevice>(environment); w->sun_intensity = 0; w->sky_intensity = 1; }
        { auto w = Corona::find_scene(scene); w->actor_handles = {actor}; w->environment = environment; }
        // Fixture note: no scene-command boundary runs in this test, so the derived membership
        // cache is seeded directly instead of going through SceneMember/rebuild.
        if (material_test == "--model-emission-texture") {
            auto overrides = std::make_shared<Materials::Overrides>(1);
            overrides->front().emissive = std::array{2.f, 0.25f, 1.f};
            Corona::find_optics(optics)->material_overrides = overrides;
        }
        if (material_test == "--imported-emission") {
            // Both external importers publish emission through Principled,
            // then materialization queues visibility for the same optics.
            auto material = std::make_shared<Materials::Principled>();
            material->surface.emissive = {2.f, 2.f, 2.f};
            material->emission_two_sided = true;
            material->expressions = std::make_shared<const nlohmann::json>(nlohmann::json{
                {"base_color", {0.f, 0.f, 0.f}}, {"emission", {2.f, 2.f, 2.f}},
                {"roughness", 1.f}, {"specular", 0.f}, {"two_sided", true}});
            OpticsUpdateCommand appearance;
            appearance.optics_handle = optics;
            appearance.geometry_handle = geometry;
            appearance.fields = OpticsField::Principled | OpticsField::MaterialOverrides;
            appearance.principled = material;
            appearance.material_overrides = std::make_shared<const Materials::Overrides>();
            OpticsUpdateCommand visible;
            visible.optics_handle = optics;
            visible.fields = OpticsField::Visible;
            visible.visible = true;
            OpticsCommandChannel::Buffer queue;
            queue.push(appearance);
            queue.push(visible);
            for (const auto& update : queue.drain()) {
                auto w = Corona::find_optics(update.optics_handle);
                apply_optics_update(*w, *Corona::Ecs::try_get<Corona::Ecs::Visibility>(update.optics_handle), update);
            }
            auto* env = Corona::Ecs::try_get<Corona::EnvironmentDevice>(environment);
            env->sky_intensity = 0.f;
            env->authored_lighting = std::make_shared<const nlohmann::json>(nlohmann::json{
                {"directionals", nlohmann::json::array()}, {"environments", nlohmann::json::array()}});
        }
        if (material_test == "--window-output") {
            check_window_output(scene, actor, geometry, optics);
        } else {
            OpticsSystem system;
            expect(system.load_engine_built_vision_scene(CameraVisionRenderMode::PathTracing), "Corona scene must initialize PT");
            auto pt = vision::Global::instance().pipeline_shared();
            expect(pt->scene().groups().size() == 1, "Corona geometry must reach Vision without a file importer");
            CameraDevice camera;
            if (material_test != "--geometry-only") {
                camera.width = shared_display_only ? 1920 : 16;
                camera.height = shared_display_only ? 1080 : 16;
                camera.position = {0,0,-3}; camera.forward = {0,0,1}; camera.world_up = {0,1,0};
                Vision::sync_vision_camera(*pt, camera);
                if (hotfix_only) pt->set_output_denoise(false);
                render(*pt, "Corona-PT");
            }
            if (hotfix_only) {
                check_hotfix_renderers(*pt);
            } else if (material_test == "--model-base-color") {
                check_model_base_color_texture();
            } else if (material_test == "--geometry-only" || material_test == "--material-parameters") {
                check_material_republication(system, *pt, optics, transform, id);
                check_material_transmission(*pt);
            } else if (material_test == "--model-emission-texture") {
                const auto& instance = pt->scene().instances().front();
                expect(instance->has_emission(), "textured model emission must create an area light");
                const auto emission = instance->emission()->input_slot("color")->average();
                expect(emission.size() == 3 && std::abs(emission[0] - 0.43172f) < 2e-5f &&
                           emission[1] == 0.25f && emission[2] == 0.f,
                       "model emission must multiply the decoded texture by the resolved emissive factor");
            } else if (material_test == "--imported-emission") {
                unsigned area_lights = 0;
                for (const auto& light : pt->scene().light_manager().lights()) {
                    if (light->match(vision::LightType::Area)) ++area_lights;
                }
                expect(area_lights == 1, "imported emission must create a Vision area light after visibility coalescing");
                system.apply_vision_render_mode(CameraVisionRenderMode::ReSTIR);
                auto restir = vision::Global::instance().pipeline_shared();
                Vision::sync_vision_camera(*restir, camera);
                render(*restir, "Imported-emission-ReSTIR");
                std::cout << "PASS: imported emission survives visibility and lights PT/ReSTIR without a sky\n";
                // Pure area-light imports can turn on the procedural sun. Its
                // power can then change without rebinding the emitter table.
                auto lighting = *Corona::Ecs::try_get<Corona::EnvironmentDevice>(environment);
                lighting.authored_lighting.reset();
                lighting.sun_intensity = 10.f;
                auto& runtime = system.active_vision_runtime();
                expect(system.sync_engine_vision_lighting(runtime, lighting), "enable sun beside area light");
                render(*restir, "area-and-sun");
                const auto* sky = restir->scene().light_manager().env_light();
                lighting.sun_intensity = 30.f;
                expect(system.sync_engine_vision_lighting(runtime, lighting), "scale sun beside area light");
                expect(restir->scene().light_manager().env_light() == sky && restir->frame_index() == 0u,
                       "mixed-light edits must reset history without rebuilding the light bindings");
                render(*restir, "area-and-brighter-sun");
                expect(!restir->renderer().integrator()->render_incompatibility(), "mixed lights must stay renderable");
            } else if (sun_direction_only) {
                check_sun_direction_update(system, *pt, *Corona::Ecs::try_get<Corona::EnvironmentDevice>(environment));
                system.apply_vision_render_mode(CameraVisionRenderMode::ReSTIR);
                auto restir = vision::Global::instance().pipeline_shared();
                Vision::sync_vision_camera(*restir, camera);
                check_sun_direction_update(system, *restir, *Corona::Ecs::try_get<Corona::EnvironmentDevice>(environment));
            } else if (shared_display_only) {
                check_shared_display(*pt, camera);
            } else {
                check_pt_settings(system, *pt);
                check_independent_denoiser(system, *pt, "pt");
                check_independent_accumulation(system, *pt, "pt");
                // Rebuild from the edited Corona resources: no proxy actor or
                // external scene cache is involved in either mode.
                { auto w = Corona::find_transform(transform); w->position.x = 0.2f; }
                system.apply_vision_render_mode(CameraVisionRenderMode::ProgressivePathTracing);
                auto progressive = vision::Global::instance().pipeline_shared();
                Vision::sync_vision_camera(*progressive, camera);
                expect(progressive->renderer().integrator()->impl_type() == "pt" && progressive->frame_buffer()->enable_accumulation(), "progressive PT must retain accumulation");
                render(*progressive, "Corona-progressive-PT");
                check_independent_denoise(system, *progressive, "pt", true);
                system.apply_vision_render_mode(CameraVisionRenderMode::ReSTIR);
                auto restir = vision::Global::instance().pipeline_shared();
                Vision::sync_vision_camera(*restir, camera);
                expect(restir->renderer().integrator()->impl_type() == "rt", "Corona scene must select the real ReSTIR integrator");
                render(*restir, "Corona-ReSTIR");
                check_stationary_history_reset(*restir);
                check_independent_denoise(system, *restir, "rt", false);
                check_independent_denoiser(system, *restir, "rt");
                check_independent_accumulation(system, *restir, "rt");
                check_independent_stable_planes(system, *restir);
                check_restir_settings(system, *restir);
            }
        }
        Corona::Ecs::destroy(scene);
        Corona::Ecs::destroy(environment);
        Corona::Ecs::destroy(actor);
        Corona::Ecs::destroy(profile);
        Corona::Ecs::destroy(optics);
        Corona::Ecs::destroy(geometry);
        Corona::Ecs::destroy(transform);
        Corona::Ecs::destroy(model);
        if (!shared_display_only && !hotfix_only && material_test.empty() && !sun_direction_only) {
            // Exercise the embedded base fallback after removing the fixture's
            // geometry/environment, so its deterministic output is black.
            vision::Global::instance().set_device(fixture_device());
            OpticsSystem system;
            check_engine_modes(system);
        }
        std::cout << "PASS: Corona resource import and Vision rendering/settings\n";
    }

};
}
int main(int argc, char** argv) {
    // Test devices are function-static; release global texture owners before
    // those devices are destroyed, including when a test throws.
    struct RuntimeCleanup {
        ~RuntimeCleanup() {
            vision::Global::instance().set_pipeline(nullptr);
            vision::ImagePool::destroy_instance();
            vision::MaterialLut::destroy_instance();
            vision::Global::instance().set_device(nullptr);
        }
    } runtime_cleanup;
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--window-routing") {
            Corona::Systems::VisionEngineSceneTest::check_window_routing();
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--sun-direction") {
            Corona::Systems::VisionEngineSceneTest::run(false, false, {}, true);
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--hotfix") {
            Corona::Systems::VisionEngineSceneTest::run(false, true);
            return 0;
        }
        // Keep the imported-material regression independent of the camera API
        // contract suite; its fixture supplies the camera directly.
        if (argc == 2 && (std::string_view(argv[1]) == "--window-output" ||
                          std::string_view(argv[1]) == "--imported-emission" ||
                          std::string_view(argv[1]) == "--geometry-only" ||
                          std::string_view(argv[1]) == "--model-base-color" ||
                          std::string_view(argv[1]) == "--material-parameters" ||
                          std::string_view(argv[1]) == "--model-emission-texture")) {
            Corona::Systems::VisionEngineSceneTest::run(false, false, argv[1]);
            return 0;
        }
        Corona::Systems::VisionEngineSceneTest::check_atmospheric_lighting_state();
        Corona::Systems::VisionEngineSceneTest::check_camera_command_snapshots();
        Corona::Systems::VisionEngineSceneTest::check_mode_api();
        Corona::Systems::VisionEngineSceneTest::check_accumulation_api();
        Corona::Systems::VisionEngineSceneTest::check_stable_planes_api();
        Corona::Systems::VisionEngineSceneTest::check_denoiser_api();
        Corona::Systems::VisionEngineSceneTest::check_reblur_settings_api();
        Corona::Systems::VisionEngineSceneTest::check_relax_settings_api();
        if (argc == 2 && std::string(argv[1]) == "--cpu-only") return 0;
        Corona::Systems::VisionEngineSceneTest::run(
            argc == 2 && std::string(argv[1]) == "--shared-display");
    }
    catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
