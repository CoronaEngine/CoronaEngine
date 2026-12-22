// Test-only friend entry point shared with tests/integration/test_vision_engine_scene.cpp.
#include <ecs/structural_commands.h>
#include <resource/types/image.h>
#include <resource/types/scene.h>
#if !CORONA_RUNTIME_STAGES
#include <systems/common/render_resource_bindings.h>
#endif
#include <systems/geometry/geometry_draw_buffers.h>
#include <systems/geometry/geometry_system.h>
#include <systems/optics/optics_system.h>
#include <systems/optics/hardware.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

#include "../horizon_baseline/timing/flush.h"

namespace fs = std::filesystem;
namespace {
using Json = nlohmann::json;
using Pixel = std::array<std::uint16_t, 4>;
using Frame = std::vector<Pixel>;
constexpr unsigned w = 127, h = 73;
constexpr std::array<float, 4> background{0.125f, 0.25f, 0.5f, 1.f};
constexpr Pixel clear_pixel{0x3000, 0x3400, 0x3800, 0x3c00};
constexpr Pixel last_pixel{0x3800, 0x3000, 0x3400, 0x3c00};
constexpr std::array<Pixel, 4> colors{{
    {0x3c00, 0, 0, 0x3c00}, {0, 0x3c00, 0, 0x3c00},
    {0, 0, 0x3c00, 0x3c00}, {0x3c00, 0x3c00, 0, 0x3c00}}};

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

Frame read_image(const fs::path& file, const HardwareImage& image) {
    Frame pixels(w * h);
    auto staging = HardwareBuffer::readback(w * h * sizeof(Pixel));
    HardwareExecutor transfer;
    (transfer << image.copyTo(staging)).commit().wait();
    require(staging.copyToData(pixels), "RGBA16F transfer failed");
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(pixels.data()), pixels.size() * sizeof(Pixel));
    out.close();
    require(out.good(), "Could not write RGBA16F");
    return pixels;
}

// This fixture produces finite values in [0, 1]. Check the actual exported PNG
// against an independent direct RGBA16F transfer, including the partial group.
int check_png(const fs::path& path, const Frame& pixels) {
    std::vector<std::byte> png(fs::file_size(path));
    require(bool(std::ifstream(path, std::ios::binary).read(reinterpret_cast<char*>(png.data()), png.size())),
            "PNG read failed");
    auto image = std::dynamic_pointer_cast<Corona::Resource::Image>(
        Corona::Resource::ImageParser{}.parse_from_memory(png, path, {.compress = false}));
    require(image && image->get_width() == w && image->get_height() == h &&
            image->get_channels() == 4 && image->get_data(), "Unexpected PNG size or format");
    int max_error = 0;
    for (size_t i = 0; i < pixels.size(); ++i) {
        for (unsigned c = 0; c < 4; ++c) {
            const int bits = pixels[i][c];
            require(bits <= 0x3c00, "Unexpected RGBA16F value");
            const int exp = bits >> 10;
            const auto value = std::ldexp((bits & 1023) + (exp ? 1024 : 0), std::max(exp, 1) - 25);
            const int error = std::abs(int(std::lround(value * 255)) - image->get_data()[4 * i + c]);
            max_error = std::max(max_error, error);
        }
    }
    require(max_error <= 1, "PNG differs from direct GPU readback");
    return max_error;
}
}  // namespace

namespace Corona::Systems {
namespace {
EntityId create_quad() {
    const auto geometry = Ecs::create_geometry_entity({});
    auto& mesh = find_geometry(geometry)->mesh_handles.emplace_back();
    const auto buffers = GeometryDetail::make_draw_buffers({
        {{-.75f, -.75f, .5f}, {}, {0, 0}}, {{ .75f, -.75f, .5f}, {}, {1, 0}},
        {{ .75f,  .75f, .5f}, {}, {1, 1}}, {{-.75f,  .75f, .5f}, {}, {0, 1}}},
        {0, 1, 2, 0, 2, 3});
    mesh.vertexBuffer = mesh.vertexStorageBuffer = buffers.vertices;
    mesh.indexBuffer = mesh.indexStorageBuffer = buffers.indices;
    mesh.vertex_count = 4;
    mesh.index_count = 6;
    mesh.max_index = 3;
    mesh.materialIndex = 0;
    mesh.textureBuffer = HardwareImage(2, 2, HardwareImage::Format::RGBA8_SRGB);
    const unsigned char texels[]{255, 0, 0, 255, 0, 255, 0, 255,
                                 0, 0, 255, 255, 255, 255, 0, 255};
    HardwareExecutor upload;
    (upload << mesh.textureBuffer.copyFrom(texels)).commit().wait();
    return geometry;
}
}  // namespace

struct VisionEngineSceneTest {
    static void run(const fs::path& dir) {
        fs::create_directories(dir);
        SharedDataHub::instance();
        GeometrySystem geometry_system;
        OpticsSystem system;
        system.geometry_system_ = &geometry_system;
        require(system.initialize_hardware_resources() && system.initialize_render_pipelines(),
                "Optics pipeline initialization failed");
        auto& hw = *system.hardware_;
        const auto geometry = create_quad();
        const auto transform = Ecs::create_transform_entity({});
        const auto optics = Ecs::create_optics_entity({});
        const auto profile = Ecs::create_profile_entity({});
        const auto actor = Ecs::create_actor_entity({});
        find_geometry(geometry)->transform_handle = transform;
        find_optics(optics)->geometry_handle = geometry;
        Ecs::try_get<ProfileDevice>(profile)->geometry_handle = geometry;
        Ecs::try_get<ProfileDevice>(profile)->optics_handle = optics;
        Ecs::try_get<Ecs::Profiles>(actor)->handles = {profile};
        Ecs::try_get<Ecs::FollowCamera>(actor)->enabled = true;
        SceneDevice scene{};
        CameraDevice camera{};
        camera.width = w;
        camera.height = h;
        camera.aspect = float(w) / h;
        camera.position = {0.f, 0.f, 0.f};

        // Replace only the Vision bridge's input with a deterministic float4 buffer.
        std::vector<std::array<float, 4>> inputs(w * h, background);
        inputs.back() = {0.5f, 0.125f, 0.25f, 1.f};
        HardwareBuffer input(inputs, HardwareBuffer::Usage::StorageBuffer);
        constexpr EntityId camera_id = 101;
#if CORONA_RUNTIME_STAGES
        // Expiry must unblock the caller in either queue before any GPU work.
        for (auto* requests : {&system.incoming_screenshots_, &system.pending_screenshots_}) {
            auto expired = std::make_shared<std::promise<bool>>();
            auto result = expired->get_future();
            requests->push_back({.camera_handle = camera_id, .file_path = (dir / "expired.png").string(),
                                 .completion_promise = expired,
                                 .expires_at = std::chrono::steady_clock::now() - std::chrono::seconds(1)});
            system.fail_expired_pending_screenshots();
            require(result.wait_for(std::chrono::seconds(0)) == std::future_status::ready &&
                        !result.get() && requests->empty() && !fs::exists(dir / "expired.png"),
                    "Expired screenshot must complete once with failure and no output");
        }
#endif
        ViewportUiState ui{.camera_handle = camera_id};
        ui.calibration.lenticular_pitch = 8.f;
        ui.calibration.slant_angle_radians = 0.f;
        ui.calibration.phase_offset = .125f;
        ui.calibration.rgb_subpixel_offsets = {0.f, .5f, 1.f};
        ui.calibration.parallax_scale = 3.f;
        Json report{{"width", w}, {"height", h}, {"format", "RGBA16F little endian"},
                    {"pitch", 8}, {"green_offset", .5}, {"slant", 0}, {"phase", .125},
                    {"parallax", 3}, {"frames", Json::object()}};
        Frame flat;
        unsigned frame = 0;
        auto capture = [&](const std::string& name, bool visible, bool stereo, float camera_x) {
            ++frame;
            camera.position.x = camera_x;
            ui.mode = stereo ? ViewportUiMode::Stereo3D : ViewportUiMode::Flat2D;
            auto& target = system.acquire_offscreen_screenshot_target(camera_id, w, h, frame);
            auto stream = hw.executor.stream();
#if CORONA_RUNTIME_STAGES
            hw.visionDisplayPipeline->record(stream, input, target.final_output, w, h);
#else
            hw.visionDisplayPixels = input;
            hw.visionDisplayImage = target.final_output;
            hw.visionDisplayExtent = ktm::uvec2{w, h};
            stream << (*hw.visionDisplayPipeline)(RenderDetail::groups8(w), RenderDetail::groups8(h));
#endif
            auto* presented = system.compose_surface_ui_overlay(
                stream, camera_id, camera, scene, target, target.final_output, ui, frame);
            hw.last_receipt = stream << Gpu::commit();
            const auto path = dir / (name + ".png");
            auto done = std::make_shared<std::promise<bool>>();
            auto result = done->get_future();
            system.pending_screenshots_.push_back({.camera_handle = camera_id, .file_path = path.string(),
                .completion_promise = done, .expires_at = std::chrono::steady_clock::now() + std::chrono::minutes(1)});
            system.process_pending_screenshots(camera_id, *presented, w, h);
            require(result.wait_for(std::chrono::seconds(0)) == std::future_status::ready && result.get(),
                    "Production screenshot failed");
            Gpu::Queue::wait_idle(hw.last_receipt);
            const auto pixels = read_image(dir / (name + ".rgba16f"), *presented);
            const int error = check_png(path, pixels);
            const auto draws = system.ui_pass_log_states_.at(camera_id).instance_count;
            require(draws == (visible ? 1u : 0u), "Unexpected follow-camera draw count");
            require(pixels.front() == clear_pixel && pixels.back() == last_pixel, "Corner or tail mismatch");
            std::array<unsigned, 4> counts{};
            unsigned changed = 0, delta = 0;
            for (size_t i = 0; i < pixels.size(); ++i) {
                changed += pixels[i] != (i + 1 == pixels.size() ? last_pixel : clear_pixel);
                delta += !flat.empty() && pixels[i] != flat[i];
                for (size_t c = 0; c < colors.size(); ++c) counts[c] += pixels[i] == colors[c];
            }
            if (visible) {
                require(changed > w * h / 4 && *std::min_element(counts.begin(), counts.end()) > 100,
                        "Missing textured follow-camera quad");
                if (flat.empty()) flat = pixels;
                else require(delta > 100, "Stereo warp or camera movement had no effect");
                read_image(dir / (name + "_overlay.rgba16f"), target.ui_overlay);
                if (stereo) read_image(dir / (name + "_warped.rgba16f"), target.ui_warped_overlay);
            } else {
                require(changed == 0, "Empty overlay changed the image");
            }
            report["frames"][name] = {{"instances", draws}, {"stereo", stereo}, {"camera_x", camera_x},
                {"changed_pixels", changed}, {"red_green_blue_yellow", counts},
                {"different_from_flat", flat.empty() ? Json(nullptr) : Json(delta)}, {"max_png_error_u8", error}};
        };
        capture("no_ui", false, false, 0.f);
        scene.actor_handles = {actor};
        capture("flat", true, false, 0.f);
        capture("stereo", true, true, 0.f);
        capture("moved", true, false, .125f);
        Ecs::try_get<Ecs::FollowCamera>(actor)->enabled = false;
        capture("disabled", false, true, 0.f);
        for (auto entity : {actor, profile, optics, geometry, transform}) Ecs::destroy(entity);
        std::ofstream out(dir / "frames.json");
        out << report.dump(2) << '\n';
        out.close();
        require(out.good(), "Could not write frames.json");
    }
};
}  // namespace Corona::Systems

int main(int argc, char** argv) {
    try {
        require(argc == 2, "Usage: corona_optics_baseline OUTPUT");
        Corona::Systems::VisionEngineSceneTest::run(fs::absolute(argv[1]));
        flush_gpu_timestamps();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Optics baseline failed: " << error.what() << '\n';
        return 1;
    }
}
