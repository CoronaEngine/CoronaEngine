// Standalone variant of tests/integration/test_vision_engine_scene.cpp.
// Use the same friend entry point and production scene, camera and render paths.
#include "vision/vision_shared_buffer.h"
#include <ecs/structural_commands.h>
#include <systems/optics/optics_system.h>
#include "base/mgr/global.h"
#include "base/mgr/pipeline.h"
#include "base/scattering/material.h"
#include "base/sensor/sensor.h"
#include "vision/vision_camera_adapter.h"
#include <resource/resource_manager.h>
#include <resource/types/scene.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

#include "../horizon_baseline/timing/flush.h"

namespace fs = std::filesystem;
namespace {
using Timer = std::chrono::steady_clock;
using Json = nlohmann::json;

double elapsed(Timer::time_point start) {
    return std::chrono::duration<double, std::milli>(Timer::now() - start).count();
}

void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

void save(const fs::path& path, const void* data, size_t bytes) {
    std::ofstream out;
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.open(path, std::ios::binary);
    out.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
    out.close();
}

// A finite silhouette makes a missed camera update visible against the sky.
constexpr std::string_view mesh =
    "v -1.2 -0.9 0\nv -0.1 1.0 0\nv 1.2 -0.9 0\nvn 0 0 -1\nf 1//1 2//1 3//1\n";

struct RuntimeCleanup {
    ~RuntimeCleanup() {
        vision::Global::instance().set_pipeline(nullptr);
        vision::ImagePool::destroy_instance();
        vision::MaterialLut::destroy_instance();
        vision::Global::instance().set_device(nullptr);
    }
};
}  // namespace

namespace Corona::Systems {
struct VisionEngineSceneTest {
    static void run(const fs::path& dir, std::string_view mode, int warmup, int samples,
                    unsigned width = 96, unsigned height = 64) {
        constexpr int motion = 8;
        const auto start = Timer::now();
        fs::create_directories(dir);
        save(dir / "receiver.obj", mesh.data(), mesh.size());
        static ocarina::Device device;
        RuntimeCleanup cleanup;
        vision::Global::instance().set_device(&device);
        SharedDataHub::instance();
        Resource::ModelImportOptions options;
        options.scene_geometry = true;
        const auto id = Resource::ResourceManager::get_instance().import_sync(dir / "receiver.obj", options);
        require(id != 0, "OBJ import failed");
        const auto model = Ecs::create_model_resource_entity(Ecs::CreateModelResourcePayload{});
        const auto transform = Ecs::create_transform_entity(Ecs::CreateTransformPayload{});
        const auto geometry = Ecs::create_geometry_entity(Ecs::CreateGeometryPayload{});
        const auto optics = Ecs::create_optics_entity(Ecs::CreateOpticsPayload{});
        const auto profile = Ecs::create_profile_entity(Ecs::CreateProfilePayload{});
        const auto actor = Ecs::create_actor_entity(Ecs::CreateActorPayload{});
        const auto env = Ecs::create_environment_entity(Ecs::CreateEnvironmentPayload{});
        const auto scene = Ecs::create_scene_entity(Ecs::CreateScenePayload{});
        Ecs::try_get<ModelResource>(model)->model_id = id;
        find_geometry(geometry)->model_resource_handle = model;
        find_geometry(geometry)->transform_handle = transform;
        find_optics(optics)->geometry_handle = geometry;
        Ecs::try_get<ProfileDevice>(profile)->geometry_handle = geometry;
        Ecs::try_get<ProfileDevice>(profile)->optics_handle = optics;
        Ecs::try_get<Ecs::Profiles>(actor)->handles = {profile};
        auto* environment = Ecs::try_get<EnvironmentDevice>(env);
        environment->sun_intensity = 0.f;
        environment->sky_intensity = 1.f;
        environment->sun_position = {0.f, 0.f, 2.f};
        find_scene(scene)->actor_handles = {actor};
        find_scene(scene)->environment = env;

        {
            OpticsSystem system;
            const auto selected = mode == "pt" ? CameraVisionRenderMode::PathTracing : CameraVisionRenderMode::ReSTIR;
            require(system.load_engine_built_vision_scene(selected), "Vision scene initialization failed");
            auto pipeline = vision::Global::instance().pipeline_shared();
            require(pipeline && pipeline->scene().groups().size() == 1, "expected one group");
            std::cerr << "Preparing " << mode << " view\n";
            require(system.prepare_vision_camera_view(system.active_vision_runtime(), 101, width, height,
                        true, false, true, CameraVisionDenoiser::ReBLUR), "camera view unavailable");
            auto* integrator = dynamic_cast<vision::IlluminationIntegrator*>(pipeline->renderer().integrator().get());
            require(integrator && integrator->impl_type() == mode, "unexpected integrator");
            require(integrator->denoiser() && integrator->denoiser()->impl_type() == "ReBLUR" &&
                        integrator->denoiser()->enabled(), "ReBLUR unavailable");
            require(pipeline->renderer().sampler()->impl_type() == "independent", "unexpected sampler");
            require(!pipeline->frame_buffer()->enable_accumulation(), "accumulation must be off");
            // make_default_vision_project_desc supplies an empty sampler descriptor.
            // IndependentSampler defaults to seed 0 and uses pixel, sample index and dimension.
            pipeline->set_output_fn("frame.png");
            const auto& caps = device.capabilities();
            Json report{
                {"integrator", std::string(mode)}, {"sampler", "independent"}, {"seed", 0},
                {"integrator_settings", integrator->settings()},
                {"stable_planes", integrator->stable_planes_enabled()},
                {"denoiser", "ReBLUR"}, {"accumulation", false}, {"stable_planes_requested", true},
                {"width", width}, {"height", height}, {"dt", 1.0 / 60.0}, {"warmup", warmup},
                {"samples", samples}, {"motion_frames", motion}, {"software_trace", device.software_trace()},
                {"ray_query_capable", caps.rayQuery}, {"ray_pipeline_capable", caps.rayTracingPipeline},
                {"sky", 1}, {"sun", 0}, {"sun_position", {0, 0, 2}}, {"setup_ms", elapsed(start)},
                {"format", "RGBA32F gamma-corrected final_picture"}, {"frames", Json::array()}};
            CameraDevice camera{};
            camera.width = width;
            camera.height = height;
            camera.aspect = float(width) / height;
            camera.world_up = {0.f, 1.f, 0.f};
            camera.fov = 45.f;
            camera.near_plane = 0.1f;
            camera.far_plane = 100.f;
            const int move = warmup + samples;
            const int reset = move + motion;
            std::cerr << "Rendering " << mode << " sequence\n";
            std::vector<vision::float4> pixels(width * height);
            static_assert(sizeof(vision::float4) == 16);
            for (int i = 0; i <= reset + 2; ++i) {
                const int step = i >= move && i < reset ? i - move + 1 : 0;
                camera.position = {step * 0.04f, 0.f, -3.f};
                camera.forward = {step * 0.008f, 0.f, 1.f};
                const auto begin = Timer::now();
                Vision::sync_vision_camera(*pipeline, camera);
                if (i == 0 || i == reset) pipeline->invalidate();
                require(pipeline->pixel_num() == pixels.size(), "unexpected resolution");
                const auto before = pipeline->frame_index();
                require(before == static_cast<unsigned>(i < reset ? i : i - reset), "history diverged");
                const auto sync_ms = elapsed(begin);
                const auto upload = Timer::now();
                pipeline->upload_data();
                const auto upload_ms = elapsed(upload);
                const auto render = Timer::now();
                // Pipeline::display includes the stream synchronization.
                pipeline->display(1.0 / 60.0);
                const auto display_ms = elapsed(render);
                const auto frame_ms = elapsed(begin);
                require(pipeline->frame_index() == before + 1, "sample index did not advance");
                const auto memory = ocarina::MemoryStats::instance().device_memory();
                Json row{
                    {"index", i}, {"sample", before}, {"reset", i == 0 || i == reset},
                    {"camera_x", camera.position.x}, {"forward_x", camera.forward.x},
                    {"camera_sync_ms", sync_ms}, {"upload_ms", upload_ms}, {"display_ms", display_ms},
                    {"frame_ms", frame_ms}, {"denoise_ms", integrator->cur_denoise_time()},
                    {"allocation_bytes", memory.allocationBytes},
                    {"block_bytes", memory.blockBytes}, {"last_submission_serial", pipeline->stream().last_submission().serial},
                    {"capture_bytes", 0}};
                if (memory.driver) row["driver_usage_bytes"] = memory.driver->usageBytes;
                if (i == 0 || i == move - 1 || i >= move) {
                    const auto capture = Timer::now();
                    pipeline->final_picture(pipeline->output_desc(), pixels.data());
                    row["capture_ms"] = elapsed(capture);
                    double sum = 0;
                    for (const auto& p : pixels) {
                        require(std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) &&
                                    std::isfinite(p.w), "nonfinite final picture");
                        sum += p.x + p.y + p.z;
                    }
                    require(sum > 0, "unexpected black frame");
                    const auto file = "frame-" + std::to_string(i) + ".rgba32f";
                    const auto bytes = pixels.size() * sizeof(pixels.front());
                    save(dir / file, pixels.data(), bytes);
                    row["image"] = file;
                    row["capture_bytes"] = bytes;
                    row["rgb_sum"] = sum;
                }
                report["frames"].push_back(std::move(row));
            }
            // Keep the diagnostic sample outside the uninstrumented frame loop.
            // P0 synchronizes each stage. Newer builds read timestamp queries.
#ifdef _WIN32
            require(_putenv_s("VISION_STAGE_PROFILE", "1") == 0, "cannot enable stage profiling");
#else
            require(setenv("VISION_STAGE_PROFILE", "1", 1) == 0, "cannot enable stage profiling");
#endif
            pipeline->upload_data();
            pipeline->display(1.0 / 60.0);
            const auto& stage = integrator->cur_stage_profile();
            require(stage.enabled, "integrator stage profiling unavailable");
            const auto stage_key = [](const auto& profile) {
                if constexpr (requires { profile.passes; }) {
                    require(!profile.passes.empty(), "missing GPU pass timestamps");
                    return "gpu_stage_ms";
                } else {
                    return "synchronized_stage_ms";
                }
            };
            report[stage_key(stage)] = {
                {"gbuffer", stage.gbuffer_ms}, {"path_tracing", stage.path_tracing_ms},
                {"restir_di", stage.restir_di_ms}, {"restir_gi", stage.restir_gi_ms},
                {"spatial_angular", stage.spatial_angular_ms}, {"temporal", stage.temporal_ms},
                {"combine", stage.combine_ms}, {"postprocess", stage.postprocess_ms},
                {"render_final", stage.render_final_ms}};
            const auto data = report.dump(2);
            save(dir / "frames.json", data.data(), data.size());
        }
        for (auto entity : {scene, env, actor, profile, optics, geometry, transform, model})
            Ecs::destroy(entity);
    }
};
}  // namespace Corona::Systems

namespace {
// Keep the device alive while repeatedly destroying and recreating the
// scene, renderer and camera. Reuse four paths so resource-manager caching
// cannot grow simply because the input filenames change on each cycle.
void soak(const fs::path& root, int seconds, int samples) {
    require(seconds > 0 && samples > 0 && samples <= 100000, "invalid soak arguments");
    fs::create_directories(root);
    std::ofstream log(root / "soak.jsonl", std::ios::out | std::ios::trunc);
    log.exceptions(std::ios::badbit | std::ios::failbit);
    const auto start = Timer::now();
    unsigned cycle = 0;
    do {
#ifdef _WIN32
        require(_putenv_s("VISION_STAGE_PROFILE", "") == 0, "cannot reset stage profiling");
#else
        require(unsetenv("VISION_STAGE_PROFILE") == 0, "cannot reset stage profiling");
#endif
        const std::string mode = cycle % 2 ? "rt" : "pt";
        const unsigned delta = cycle / 2 % 2;
        auto folder = root / (mode + std::to_string(delta));
        Corona::Systems::VisionEngineSceneTest::run(folder, mode, 8, samples, 96 - delta, 64 - delta);
        const auto memory = ocarina::MemoryStats::instance().device_memory();
        auto report = Json::parse(std::ifstream(folder / "frames.json"));
        const auto& first = report.at("frames").front();
        require(!report.at("software_trace").get<bool>(), "unexpected software trace");
        Json row{{"cycle", cycle}, {"integrator", mode}, {"width", 96 - delta}, {"height", 64 - delta},
                 {"elapsed_ms", elapsed(start)}, {"after_cleanup_bytes", memory.allocationBytes},
                 {"after_cleanup_block_bytes", memory.blockBytes}, {"first_rgb_sum", first.at("rgb_sum")},
                 {"frames", report.at("frames").size()}};
        log << row.dump() << std::endl;
        ++cycle;
    } while (cycle < 4 || elapsed(start) < seconds * 1000.0);
}
}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 6, "Usage: corona_vision_baseline OUTPUT pt|rt WARMUP SAMPLES CACHE or OUTPUT soak SECONDS SAMPLES CACHE");
        const std::string_view mode = argv[2];
        const int warmup = std::stoi(argv[3]), samples = std::stoi(argv[4]);
        if (mode == "soak") {
            ocarina::ShaderFiles::instance().set_cache_directory(fs::absolute(argv[5]));
            soak(fs::absolute(argv[1]), warmup, samples);
            return 0;
        }
        require((mode == "pt" || mode == "rt") && warmup > 0 && samples > 0 &&
                    warmup <= 100000 && samples <= 100000, "invalid arguments");
        ocarina::ShaderFiles::instance().set_cache_directory(fs::absolute(argv[5]));
        Corona::Systems::VisionEngineSceneTest::run(fs::absolute(argv[1]), mode, warmup, samples);
        flush_gpu_timestamps();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Vision baseline failed: " << error.what() << '\n';
        return 1;
    }
}
