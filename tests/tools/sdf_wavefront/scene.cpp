// Standalone fixture for the SDF query and animated pose experiments.
// Build only with the matching isolated runtime. See README.md.
#if defined(SDF_WAVEFRONT) && defined(SDF_POSE_TIMING)
#error Select only one SDF experiment per executable.
#endif
#include <ecs/structural_commands.h>
#include <kernel/system/i_system_context.h>
#include <resource/resource_manager.h>
#include <resource/types/animation_pose.h>
#include <resource/types/image.h>
#include <systems/geometry/geometry_system.h>
#include <systems/mechanics/mechanics_system.h>
#include <systems/optics/optics_system.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <unordered_map>

#include "base/mgr/evaluation_debug.h"
#include "base/mgr/global.h"
#include "base/mgr/pipeline.h"
#include "gpu_runtime/runtime.h"
#include "gpu_skinning.h"
#include "render_core/denoiser/ReBLUR/filter.h"
#include "vision/vision_camera_adapter.h"
#include "vision/vision_geometry_adapter.h"
#include "vision/vision_paper_pass.h"
#include "vision/vision_skinning_bridge.h"

#if defined(SDF_POSE_TIMING)
double t139[12] = {};
int fuse139 = 0;
HardwareExecutor::TimestampPool* work139 = nullptr;
HardwareExecutor::TimestampPool* conv139 = nullptr;
#endif
#if defined(SDF_WAVEFRONT)
extern "C" __declspec(dllimport) void diagnostic139(HardwareBuffer*, uint32_t, uint32_t);
extern "C" __declspec(dllimport) void switch139(int);
#endif
namespace Corona::Systems {
namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct ActorFixture {
    SharedDataHub& hub = SharedDataHub::instance();
    EntityId actor = Corona::Ecs::create_actor_entity(Corona::Ecs::CreateActorPayload{});
    EntityId profile = Corona::Ecs::create_profile_entity(Corona::Ecs::CreateProfilePayload{});
    EntityId transform = Corona::Ecs::create_transform_entity(Corona::Ecs::CreateTransformPayload{});
    EntityId geometry = Corona::Ecs::create_geometry_entity(Corona::Ecs::CreateGeometryPayload{});
    EntityId optics = Corona::Ecs::create_optics_entity(Corona::Ecs::CreateOpticsPayload{});

    ActorFixture(EntityId model, float x) {
        Corona::Ecs::try_get<Corona::Ecs::Profiles>(actor)->handles = {profile};
        Corona::Ecs::try_get<Corona::ProfileDevice>(profile)->optics_handle = optics;
        Corona::Ecs::try_get<Corona::ProfileDevice>(profile)->geometry_handle = geometry;
        Corona::Ecs::try_get<Corona::OpticsDevice>(optics)->geometry_handle = geometry;
        Corona::Ecs::try_get<Corona::GeometryDevice>(geometry)->model_resource_handle = model;
        Corona::Ecs::try_get<Corona::GeometryDevice>(geometry)->transform_handle = transform;
        Corona::Ecs::try_get<Corona::ModelTransform>(transform)->position.x = x;
    }
    ~ActorFixture() {
        Corona::Ecs::destroy(actor);
        Corona::Ecs::destroy(profile);
        Corona::Ecs::destroy(optics);
        Corona::Ecs::destroy(geometry);
        Corona::Ecs::destroy(transform);
    }
};
}  // namespace

struct VisionEngineSceneTest {
    static int run(const char* input, const char* output, unsigned spp) {
        using namespace ocarina;
        using Skin = GpuSkinningPipeline;
        constexpr unsigned N = 5;
        auto& hub = SharedDataHub::instance();
        std::ifstream f(input, std::ios::binary);
        auto read = [&](auto& v) { f.read(reinterpret_cast<char*>(&v),sizeof(v)); check(f.good(),"read error"); };
        auto array = [&](auto& v, size_t n) { v.resize(n); f.read(reinterpret_cast<char*>(v.data()),n*sizeof(v[0])); check(f.good(),"short input"); };
        unsigned w, h, count, nv, nt, nb, frames;
        read(w);
        read(h);
        read(count);
        read(nv);
        read(nt);
        read(nb);
        read(frames);
        check(w && h && w % 32 == 0 && frames && spp, "invalid input dimensions or frame count");
#if defined(SDF_WAVEFRONT)
        check(uint64_t(w) * h <= (UINT32_MAX - 4096u) / 2048u, "diagnostic buffer too large");
        check(std::getenv("STAGES139") && std::getenv("COUNT139") && std::string(std::getenv("COUNT139")) == "6" &&
                  std::getenv("DEPTH139") && std::string(std::getenv("DEPTH139")) == "16",
              "expected STAGES139, COUNT139=6, DEPTH139=16");
        check(std::getenv("FLIP139") && std::getenv("VERIFY139") &&
                  (!std::atoi(std::getenv("VERIFY139")) || std::getenv("DUMP139")),
              "missing experiment configuration");
#endif
        CameraDevice camera;
        camera.width = 2 * w;
        camera.height = 2 * h;
        camera.aspect = float(w) / float(h);
        camera.position = {0, 0, 0};
        std::array<float, 3> fw, up;
        read(fw);
        read(up);
        read(camera.fov);
        camera.forward = {fw[0], fw[1], fw[2]};
        camera.world_up = {up[0], up[1], up[2]};
        Resource::ModelImportOptions options;
        options.scene_geometry = true;
        auto& manager = Resource::ResourceManager::get_instance();
        // Preserve the .pt vertex/index contract for independent visibility diagnostics.
        // Additional Principled inputs are stored per chunk, in exactly the same order.
        std::ifstream side(std::string(input) + ".materials", std::ios::binary);
        auto parameter = [&](auto& v) {
            side.read(reinterpret_cast<char*>(&v), sizeof(v));
            check(side.good(), "missing or truncated .pt.materials sidecar");
        };
        auto string_value = [&]() {
            unsigned n;
            parameter(n);
            check(n <= 8192, "invalid string length");
            std::string text(n, 0);
            if (n) {
                side.read(text.data(), n);
                check(side.good(), "short path");
            }
            return text;
        };
        unsigned version, rows;
        parameter(version);
        parameter(rows);
        check(version == 0x524d5431u && rows == count, "sidecar mismatch");
        std::unordered_map<std::string, uint64_t> images;
        Resource::ResourceCache image_cache;
        std::vector<Resource::MaterialData> surfaces(count);
        std::vector<unsigned> lengths(count);
        unsigned glass = 0, metals = 0, textured = 0;
        for (unsigned index = 0; index < count; ++index) {
            parameter(lengths[index]);
            std::array<float, 6> factors;
            parameter(factors);
            auto& mat = surfaces[index];
            mat.double_sided = factors[0] != 0;
            mat.metallic = factors[1];
            mat.transmission = factors[2];
            mat.roughness = factors[3];
            mat.ior = factors[4];
            mat.specular_factor = factors[5];
            mat.name = string_value();
            const auto path = string_value();
            if (mat.transmission > 0.f) ++glass;
            if (mat.metallic > 0.f) ++metals;
            if (!path.empty()) {
                ++textured;
                auto& id = images[path];
                if (!id) {
                    auto image = std::dynamic_pointer_cast<Resource::Image>(Resource::ImageParser{}.import_from(path, image_cache));
                    check(image && image->get_width() && image->get_height(), "texture load failure");
                    id = image->get_uid();
                    check(id && manager.add_resource(id, image), "texture registration failure");
                    std::cout << "MAP " << id << " " << image->get_width() << "x" << image->get_height() << " " << path << std::endl;
                }
                mat.albedo_texture = id;
            }
        }
        check(side.peek() == std::char_traits<char>::eof(), "trailing sidecar data");
        std::cout << "MATERIALS chunks=" << count << " glass=" << glass << " metals=" << metals << " textured=" << textured
                  << " images=" << images.size() << std::endl;
        auto create_asset = [&](const char* name) {
            auto file = std::filesystem::current_path() / "sdf-pt-fixtures" / name;
            std::filesystem::create_directories(file.parent_path());
            std::ofstream(file) << "v -1 -1 0\nv 1 -1 0\nv 0 1 0\nvn 0 0 1\nf 1//1 2//1 3//1\n";
            const auto id = manager.import_sync(file, options);
            check(id != 0, "template");
            const auto model = Corona::Ecs::create_model_resource_entity(Corona::Ecs::CreateModelResourcePayload{});
            Corona::Ecs::try_get<Corona::ModelResource>(model)->model_id = id;
            return std::pair{id, model};
        };
        auto [room, room_model] = create_asset("room.obj");
        auto [wolf, wolf_model] = create_asset("actor.obj");
        {
            auto asset = manager.acquire_write<Resource::Scene>(room);
            auto& d = asset->data;
            d.nodes.clear();
            d.mesh_instances.clear();
            d.meshes.clear();
            d.materials.clear();
            for (unsigned i = 0; i < count; i++) {
                unsigned n;
                read(n);
                check(n <= 65535u && n % 3 == 0, "mesh layout");
                std::array<float, 6> mat;
                read(mat);
                check(n == lengths[i], "materials sidecar and .pt do not share chunk layout");
                auto& material = d.materials.emplace_back(std::move(surfaces[i]));
                material.base_color = {mat[0], mat[1], mat[2], 1};
                material.emissive = {mat[3], mat[4], mat[5]};
                auto& m = d.meshes.emplace_back();
                m.material_index = i;
                array(m.vertices, n);
                for (unsigned j = 0; j < n; j += 3) m.indices.insert(m.indices.end(), {uint16_t(j), uint16_t(j + 2), uint16_t(j + 1)});
            }
        }
        std::vector<Resource::Vertex> vertices;
        std::vector<Resource::BoneWeights> weights;
        {
            auto asset = manager.acquire_write<Resource::Scene>(wolf);
            auto& d = asset->data;
            d.nodes.clear();
            d.mesh_instances.clear();
            d.meshes.clear();
            d.materials.clear();
            auto& mat = d.materials.emplace_back();
            mat.base_color = {.82f, .35f, .08f, 1};
            mat.roughness = .75f;
            auto& m = d.meshes.emplace_back();
            m.material_index = 0;
            array(m.vertices, nv);
            array(m.indices, nt * 3);
            array(m.bone_weights, nv);
            d.skeleton.emplace().bone_count = nb;
            vertices = m.vertices;
            weights = m.bone_weights;
        }
        const auto environment = Corona::Ecs::create_environment_entity(Corona::Ecs::CreateEnvironmentPayload{});
        const auto scene = Corona::Ecs::create_scene_entity(Corona::Ecs::CreateScenePayload{});
        auto* scene_info = Corona::Ecs::try_get<Corona::SceneDevice>(scene);
        scene_info->environment = environment;
        auto* sky = Corona::Ecs::try_get<EnvironmentDevice>(environment);
        sky->sun_position = {-.3f, .8f, .5f};
        ActorFixture room_actor(room_model, 0.f);
        scene_info->actor_handles = {room_actor.actor};
        std::vector<std::unique_ptr<ActorFixture>> actors;
        for (unsigned j = 0; j < N; j++) {
            actors.push_back(std::make_unique<ActorFixture>(wolf_model, 0.f));
            scene_info->actor_handles.push_back(actors.back()->actor);
        }
        std::ofstream dst(output, std::ios::binary);
        std::ofstream visibility(std::string(output) + ".vis", std::ios::binary);
        const auto* gate = std::getenv("THERM_PAUSE");
        static_assert(sizeof(TriangleHit) == 16u);
        auto write = [&](const auto& vec) {dst.write(reinterpret_cast<const char*>(vec.data()),sizeof(vec[0])*vec.size());check(dst.good(),"write"); };
        write(std::array<unsigned, 6>{w, h, frames, spp, count, N});
        {
            OpticsSystem system;
            system.vision_device_ = std::make_unique<Device>();
            struct Cleanup {
                OpticsSystem& system;
                ~Cleanup() { system.shutdown_vision_backend(); }
            } cleanup{system};
            Skin skin;
            std::vector<Skin::Request> requests;
            for (unsigned j = 0; j < N; j++) {
                requests.push_back({.key = actors[j]->geometry, .revision = wolf, .vertices = vertices, .weights = weights, .readback = false, .reuse_unchanged = true});
            }
            auto update = [&](unsigned frame) {
                std::lock_guard lock(hub.skinned_output_mutex);
                std::array<std::shared_ptr<SkinningMatrices>, N> matrices;
                std::vector<Skin::Batch> batches;
                for (unsigned j = 0; j < N; j++) {
                    matrices[j] = std::make_shared<SkinningMatrices>();
                    array(*matrices[j], nb);
                    auto* geometry = Corona::Ecs::try_get<Corona::GeometryDevice>(actors[j]->geometry);
                    if (frame) {
                        requests[j].output_target = geometry->skinning_write_buffer(0, wolf, requests[j].vertices.size_bytes());
                        check(bool(requests[j].output_target), "missing shared target");
                    }
                    batches.push_back({std::span(&requests[j], 1), *matrices[j]});
                }
                const auto result = skin.update_batch(batches);
                for (unsigned j = 0; j < N; j++) {
                    const auto& o = result[j];
                    auto* geometry = Corona::Ecs::try_get<Corona::GeometryDevice>(actors[j]->geometry);
                    geometry->skinned_mesh_outputs = {{o.output, wolf, o.pose_revision, o.min_xyz, o.max_xyz, matrices[j]}};
                }
            };
            system.current_vision_render_mode_ = CameraVisionRenderMode::ReSTIR;
            const auto initial_pose = f.tellg();
            update(0);
            check(system.init_vision_lazy(), "init vision");
            auto p = vision::Global::instance().pipeline_shared();
            check(p->renderer().integrator()->impl_type() == "rt", "ReSTIR required");
            auto soft = system.vision_device_->software_trace();
            std::cout << "BENCH software=" << soft << " slots=" << p->scene().instances().size()
                      << " expected=" << (count + N) << " render=" << w << "x" << h << std::endl;
#if defined(SDF_WAVEFRONT)
            check(soft, "software tracing required for stage experiment");
#endif
            check(soft == (std::getenv("OC_SOFTWARE_TRACE") != nullptr), "incorrect backend");
            check(p->scene().instances().size() == count + N, "instance count");
            auto& runtime = system.active_vision_runtime();
            check(system.prepare_vision_camera_view(runtime, 881u, w, h, true, false, true, CameraVisionDenoiser::ReBLUR), "prepare");
            Vision::VisionPaperPass pass;
            std::vector<float4> pixels(size_t(w) * h * 4);
            std::vector<TriangleHit> hits(w * h);
            using Clock = std::chrono::steady_clock;
            auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
            auto right = ktm::normalize(ktm::cross(camera.world_up, camera.forward));
            float amplitude = std::getenv("SHIFT") ? float(std::atof(std::getenv("SHIFT"))) : .045f;
            unsigned pause = std::getenv("WAIT_MS") ? std::atoi(std::getenv("WAIT_MS")) : 180u;
            const unsigned warm = spp > 8 ? 8 : 1;
            HardwareExecutor::TimestampPool paper(2);
            check(paper.supported(), "timestamps required");
            auto print_bounds = [&]() {
                auto c = p->scene().world_center();
                std::cout << " " << c.x << " " << c.y << " " << c.z << " " << p->scene().world_radius();
            };
            std::cout << "BOUNDS_START";
            print_bounds();
            std::cout << std::endl;
#if defined(SDF_POSE_TIMING)
            HardwareExecutor::TimestampPool workPool(2), convPool(2);
            auto readTime = [](HardwareExecutor::TimestampPool* pool) {std::array<uint64_t,2> v{};if(!pool||!pool->read(v))return -1.;return double((v[1]-v[0])&pool->validMask())*pool->periodNs()*1.e-6; };
            unsigned repeats = std::getenv("REPEATS139") ? std::atoi(std::getenv("REPEATS139")) : 1;
            for (unsigned j = 0; j < repeats; j++)
                for (unsigned pose = 1; pose <= frames; pose++) {
                    std::fill_n(t139, 12, 0.);
                    work139 = &workPool;
                    conv139 = &convPool;
                    fuse139 = ((pose & 1u) ^ (j & 1u)) && soft;
#else
            for (unsigned pose = 1; pose <= frames; pose++) {
#endif
                    if (pose == frames) f.seekg(initial_pose);
                    const auto a = Clock::now();
                    update(pose);
                    const auto b = Clock::now();
                    system.sync_vision_dynamic_scene(runtime);
                    const auto c = Clock::now();
#if defined(SDF_POSE_TIMING)
                    auto t0 = std::chrono::duration<double, std::milli>(a.time_since_epoch()).count();
                    std::cout << "PHASE139 " << j << " " << pose << " " << fuse139 << " " << ms(a, b) << " " << ms(b, c) << " " << readTime(work139) << " " << readTime(conv139);
                    for (auto t : t139) std::cout << " " << (t > 0 ? t - t0 : 0.0);
                    std::cout << std::endl;
#endif
                    std::cout << "BOUNDS " << (pose % frames) << " " << ms(a, b) << " " << ms(b, c);
                    print_bounds();
                    std::cout << std::endl;
#if defined(SDF_POSE_TIMING)
                    std::this_thread::sleep_for(std::chrono::milliseconds(37));
#else
                std::this_thread::sleep_for(std::chrono::milliseconds(160));
#endif
                }
#if defined(SDF_POSE_TIMING)
            work139 = conv139 = nullptr;
            fuse139 = soft ? 1 : 0;
#endif
#if defined(SDF_WAVEFRONT)
            uint32_t size139 = 4096u + 2048u * w * h;
            auto storage139 = HardwareBuffer::deviceLocal(size139, 1u, HardwareBuffer::Usage::StorageBuffer);
            diagnostic139(&storage139, w, w * h);
            HardwareExecutor transfer139;
            transfer139 << storage139.fill(0u);
            transfer139.commit().wait();
            bool flip = std::atoi(std::getenv("FLIP139")) != 0;
#endif
            std::cout << "PREPARED" << std::endl;
            for (unsigned frame = 0; frame < spp; frame++) {
                if (gate)
                    while (std::filesystem::exists(gate)) std::this_thread::sleep_for(std::chrono::milliseconds(32));
#if defined(SDF_WAVEFRONT)
                int active139 = !flip || (((frame + (frame / 2u)) & 1u) == 0u);
                switch139(active139);
                std::cout << "ACTIVE139 " << frame << " " << active139 << std::endl;
#endif
                auto start = Clock::now();
                if (frame >= 24 && frame < 23 + frames) update(frame - 23);
                const auto endSkin = Clock::now();
                system.sync_vision_dynamic_scene(runtime);
                const auto endGeo = Clock::now();
                check(p->activate_view_context(881u), "view");
                auto* fb = p->frame_buffer();
                fb->auto_manage_accumulation_buffer(false);
                fb->set_enable_accumulation(false);
                camera.position = right * (frame >= 16 ? amplitude * std::sin(float(frame - 15) * .175f) : 0.f);
                Vision::sync_vision_camera(*p, camera, w, h);
                p->upload_data();
                auto* it = dynamic_cast<::vision::IlluminationIntegrator*>(p->renderer().integrator().get());
                check(it && it->impl_type() == "rt" && it->has_denoiser() && it->denoiser()->impl_type() == "ReBLUR", "integrator or denoiser");
                if (!frame) std::cout << "ACTIVE " << it->impl_type() << " " << it->denoiser()->impl_type() << " settings=" << it->settings().dump()
                                      << " REBLUR=" << it->reblur_context_settings().dump() << std::endl;
                if (auto msg = it->render_incompatibility()) throw std::runtime_error(msg);
                const auto ready = Clock::now();
                p->display_linear(1.0 / 60.0);
                if (auto msg = it->render_incompatibility()) throw std::runtime_error(msg);
                const auto endDisplay = Clock::now();
                p->stream() << paper.write(0);
                pass.record(*p, camera, *sky, true);
                p->stream() << paper.write(1) << synchronize() << commit();
                auto first = pass.presented;
                const auto index = p->frame_index();
                bool paired = pass.advance(camera, index);
                auto end = Clock::now();
                check(paired == (frame != 0), "broken pair or history reset");
                std::array<uint64_t, 2> ticks;
                check(paper.read(ticks), "paper time");
                auto latency = double((ticks[1] - ticks[0]) & paper.validMask()) * paper.periodNs() * 1.e-6;
                const auto& pr = it->cur_stage_profile();
                double renderGPU = 0;
                for (auto& key : pr.passes) {
                    renderGPU += key.ms;
                    std::cout << "PASS139 " << frame << " " << key.ms << " " << key.width << " " << key.height << " " << key.context << "|" << key.name << std::endl;
                }
                std::cout << "DATA " << frame << " " << index << " " << paired << " " << ms(start, endSkin) << " " << ms(endSkin, endGeo) << " " << ms(endGeo, ready)
                          << " " << ms(ready, endDisplay) << " " << ms(endDisplay, end) << " " << ms(start, end)
                          << " " << pr.gbuffer_ms << " " << pr.restir_di_ms << " " << pr.restir_gi_ms << " " << it->cur_denoise_time()
                          << " " << latency << " " << renderGPU << " " << pr.stable_build_ms << " " << pr.stable_fill_ms << std::endl;
                if (frame >= warm) {
                    check(pr.enabled && it->cur_denoise_time() > 0 && pr.restir_di_ms > 0 && pr.restir_gi_ms > 0 && latency > 0, "missing active stage");
                    auto grab = [&](auto& buf) {
                        auto view = ocarina::BufferView<ocarina::float4>{buf};
                        check(view.size() == pixels.size(), "paper buffer shape");
                        p->stream() << view.download(pixels.data()) << synchronize() << commit();
                        write(pixels);
                    };
                    grab(first);
                    grab(pass.presented);
                    p->stream() << fb->cur_visibility_buffer_view(index - 1u).download(hits.data()) << synchronize() << commit();
                    visibility.write(reinterpret_cast<const char*>(hits.data()), sizeof(TriangleHit) * hits.size());
                    check(visibility.good(), "visibility capture");
                    unsigned actors = 0;
                    for (const auto& h : hits)
                        if (!h.is_miss()) {
                            check(h.inst_id < count + N, "invalid hit");
                            actors += h.inst_id >= count;
                        }
                    std::cout << "CAPTURE " << frame << " actors=" << actors << std::endl;
                    check(dst.good() && actors > 0, "write or visibility");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(pause));
            }
#if defined(SDF_WAVEFRONT)
            diagnostic139(nullptr, 0, 0);
            HardwareBuffer tmp139(size139, 1u, HardwareBuffer::Usage::StorageBuffer);
            transfer139 << storage139.copyTo(tmp139);
            transfer139.commit().wait();
            std::vector<uint32_t> test139(size139 / 4u);
            check(tmp139.copyToData(test139), "copy");
            std::cout << "CHECK139 " << test139[0] << " " << test139[1] << " " << test139[4] << std::endl;
            if (std::atoi(std::getenv("VERIFY139"))) {
                std::ofstream copy139(std::getenv("DUMP139"), std::ios::binary);
                copy139.write((char*)test139.data(), size139);
            }
            check(!test139[0] && !test139[1], "overflow");
#endif
        }
        Corona::Ecs::destroy(scene);
        Corona::Ecs::destroy(environment);
        Corona::Ecs::destroy(room_model);
        Corona::Ecs::destroy(wolf_model);
        std::cout << "BENCH done" << std::endl;
        return 0;
    }
};
}  // namespace Corona::Systems
int main(int argc, char** argv) {
    try {
        if (argc != 4) throw std::runtime_error("scene input.pt output.bin frame_count");
        const int frames = std::stoi(argv[3]);
        if (frames < 1 || frames > 40) throw std::runtime_error("expected 1 to 40 frames");
        return Corona::Systems::VisionEngineSceneTest::run(argv[1], argv[2], unsigned(frames));
    } catch (const std::exception& e) {
        std::cerr << "BENCH failed: " << e.what() << std::endl;
        return 1;
    }
}
