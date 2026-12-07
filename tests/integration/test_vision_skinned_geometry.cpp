#include <corona/systems/optics/optics_system.h>
#include <corona/ecs/structural_commands.h>
#include <corona/resource/resource_manager.h>
#include <corona/resource/types/animation_pose.h>
#include "gpu_skinning.h"
#include "rhi/context.h"
#include <cmath>
#include "base/mgr/pipeline.h"
#include "base/mgr/global.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace Corona::Systems {
namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

GpuSkinningPipeline::Matrix translated(float x, float z) {
    return {1,0,0,0, 0,1,0,0, 0,0,1,0, x,0,z,1};
}

GpuSkinningPipeline::Matrix solve_tip_pose() {
    Resource::SkeletonData skeleton;
    skeleton.nodes.resize(2);
    auto& pivot = skeleton.nodes[0];
    pivot.name = "pivot";
    pivot.local[12] = pivot.local[13] = 1.5f;
    pivot.children = {1};
    auto& tip = skeleton.nodes[1];
    tip.name = "tip";
    tip.parent = 0;
    tip.local[12] = tip.local[13] = -1.5f;
    // The tip is at the origin in bind pose, so its inverse bind is identity.
    skeleton.bone_count = 1;
    skeleton.bone_map[tip.name].id = 0;
    Resource::IkChain chain;
    chain.enabled = true;
    chain.end_node = 1;
    chain.target = {3.f, 0.f, 0.f};
    std::vector<GpuSkinningPipeline::Matrix> locals, finals;
    std::unordered_map<int, GpuSkinningPipeline::Matrix> overrides;
    const Resource::AnimationClip clip;
    Resource::sample_pose_locals(skeleton, clip, 0.f, locals);
    Resource::solve_ccd(skeleton, chain, locals, overrides);
    check(!overrides.empty(), "CCD must rotate the joint");
    Resource::compute_pose(skeleton, clip, 0.f, finals, &overrides, &locals);
    return finals.at(0);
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
} // namespace

struct VisionEngineSceneTest {
    static void run() {
        using namespace ocarina;
        auto& hub = SharedDataHub::instance();
        const auto file = std::filesystem::current_path() / "engine-scene-test-assets" / "skinned-triangle.obj";
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file) << "v -1 -1 0\nv 1 -1 0\nv 0 1 0\nvn 0 0 1\nf 1//1 2//1 3//1\n";
        Resource::ModelImportOptions options;
        options.scene_geometry = true;
        auto& manager = Resource::ResourceManager::get_instance();
        const auto id = manager.import_sync(file, options);
        check(id != 0, "mesh import failed");
        std::vector<Resource::Vertex> vertices;
        std::vector<Resource::BoneWeights> weights;
        {
            auto asset = manager.acquire_write<Resource::Scene>(id);
            auto& mesh = asset->data.meshes.at(0);
            mesh.bone_weights.resize(mesh.vertices.size());
            for (auto& weight : mesh.bone_weights) weight.add_influence(0, 1.f);
            vertices = mesh.vertices;
            weights = mesh.bone_weights;
        }
        const auto model = Corona::Ecs::create_model_resource_entity(Corona::Ecs::CreateModelResourcePayload{});
        Corona::Ecs::try_get<Corona::ModelResource>(model)->model_id = id;
        ActorFixture moving(model, 0.f), stationary(model, -4.f);
        const auto scene = Corona::Ecs::create_scene_entity(Corona::Ecs::CreateScenePayload{});
        Corona::Ecs::try_get<Corona::SceneDevice>(scene)->actor_handles = {moving.actor, stationary.actor};
        // Fixture note: no scene-command boundary runs in this test, so the derived membership
        // cache is seeded directly instead of going through SceneMember/rebuild.
        {
            OpticsSystem system;
            auto& context = RHIContext::instance();
            system.vision_device_ = std::make_unique<Device>(context.create_device());
            struct Cleanup {
                OpticsSystem& system;
                ~Cleanup() { system.shutdown_vision_backend(); }
            } cleanup{system};
            GpuSkinningPipeline skin;
            GpuSkinningPipeline::Request request;
            request.revision = id;
            request.vertices = vertices;
            request.weights = weights;
            request.readback = false;
            request.reuse_unchanged = true;
            request.key = moving.geometry;
            const auto paused_palette = translated(2.f, 0.75f);
            const auto paused = skin.update(std::span(&request, 1), std::span(&paused_palette, 1)).at(0);
            Corona::Ecs::try_get<Corona::GeometryDevice>(moving.geometry)->skinned_mesh_outputs = {
                {paused.output, id, paused.pose_revision, paused.min_xyz, paused.max_xyz}};
            check(system.init_vision_lazy(), "Vision scene failed");
            auto pipeline = vision::Global::instance().pipeline_shared();
            auto& geometry = pipeline->scene().geometry();
            const auto& actors = pipeline->scene().instances();
            check(actors.size() == 2 && actors[0]->mesh() != actors[1]->mesh(),
                  "independently skinned copies of one model must have separate vertex buffers");
            auto gpu = geometry.gpu_resource();
            auto result = gpu->device().create_buffer<float4>(1, "Vision skinned hit test");
            auto probe = gpu->device().compile(ocarina::Kernel{[&](BufferVar<float4> out, Float x) {
                const auto ray = make_ray(make_float3(x, 0.f, -4.f), make_float3(0.f, 0.f, 1.f));
                auto hit = geometry.trace_closest(ray);
                Var<float4> sample = make_float4(-1.f, 0.f, 0.f, 0.f);
                $if(hit->is_hit()) {
                    auto surface = geometry.compute_surface_interaction(hit, false);
                    sample = make_float4(cast<float>(hit.inst_id), surface.pos.x, surface.pos.z,
                                         cast<float>(geometry.trace_occlusion(ray)));
                };
                out.write(0u, sample);
            }}, "Vision-Skinned-Hit");
            auto sample = [&](float x) {
                float4 pixel{};
                pipeline->stream() << probe(result, x).dispatch(1u) << result.download(&pixel)
                                   << synchronize() << commit();
                return pixel;
            };
            const auto initial = sample(0.f);
            const auto other = sample(-4.f);
            check(initial.x >= 0 && other.x >= 0 && initial.x != other.x, "missing initial triangles");
            auto publish = [&](const ActorFixture& actor, const GpuSkinningPipeline::Matrix& matrix) {
                request.key = actor.geometry;
                std::lock_guard lock(hub.skinned_output_mutex);
                auto* native = Corona::Ecs::try_get<Corona::GeometryDevice>(actor.geometry);
                request.output_target = native->skinning_write_buffer(0, id, request.vertices.size_bytes());
                check(static_cast<bool>(request.output_target), "Vision must advertise a writable shared target");
                const auto output = skin.update(std::span(&request, 1), std::span(&matrix, 1)).at(0);
                check(output.output == request.output_target,
                      "the skin dispatch must publish the imported allocation itself");
                check(output.vertices.empty(), "production poses must not require vertex readback");
                Corona::Ecs::try_get<Corona::GeometryDevice>(actor.geometry)->skinned_mesh_outputs = {
                    {output.output, id, output.pose_revision, output.min_xyz, output.max_xyz}};
            };
            check(Corona::Ecs::try_get<Corona::GeometryDevice>(moving.geometry)->skinning_write_buffer(0, id, request.vertices.size_bytes()) !=
                       Corona::Ecs::try_get<Corona::GeometryDevice>(stationary.geometry)->skinning_write_buffer(0, id, request.vertices.size_bytes()),
                  "actors sharing a model must have distinct dispatch destinations");
            auto pose = [&](float x, float z) {
                publish(moving, translated(x, z));
                system.sync_vision_dynamic_scene(system.active_vision_runtime());
            };
            system.sync_vision_dynamic_scene(system.active_vision_runtime());
            check(sample(0.f).x < 0 && sample(2.f).x == initial.x && std::abs(sample(2.f).z + 0.75f) < 1e-4f,
                  "opening Vision on a paused native pose must preserve it before the next mechanics tick");
            const auto* native = Corona::Ecs::try_get<Corona::GeometryDevice>(moving.geometry);
            const auto& seeded = native->skinned_mesh_outputs.at(0);
            check(seeded.vertices == native->skinning_write_buffer(0, id, request.vertices.size_bytes()) &&
                  seeded.vertices != paused.output,
                  "attaching must publish the completed pose in the shared allocation");
            const auto seeded_revision = seeded.revision;
            const auto seeded_visibility = gpu->visibility_revision();
            // Switch the dispatch destination with an identical bone palette.
            pose(2.f, 0.75f);
            check(native->skinned_mesh_outputs.at(0).revision != seeded_revision &&
                  gpu->visibility_revision() != seeded_visibility,
                  "the first direct dispatch must distinguish its revision from the copied pose");
            check(sample(2.f).x == initial.x && std::abs(sample(2.f).z + 0.75f) < 1e-4f,
                  "the first direct dispatch must initialize its target even for an unchanged pose");
            const auto builds = gpu->build_count();
            pose(3.f, 1.f);
            auto moved = sample(3.f);
            check(sample(0.f).x < 0 && moved.x == initial.x && moved.w == 1.f &&
                  std::abs(moved.y - 3.f) < 1e-4f && std::abs(moved.z + 1.f) < 1e-4f,
                  "closest hit, visibility and shading must use the new converted vertices");
            check(sample(-4.f).x == other.x, "the second actor's geometry changed");
            const auto version = gpu->visibility_revision();
            pose(3.f, 1.f);
            check(gpu->visibility_revision() == version, "unchanged poses must skip acceleration updates");
            const auto topology = system.compute_vision_scene_signature();
            Corona::Ecs::try_get<Corona::ModelTransform>(stationary.transform)->position.x = -6.f;
            check(system.compute_vision_scene_signature() == topology, "root motion must preserve the scene topology");
            system.sync_vision_dynamic_scene(system.active_vision_runtime());
            check(sample(-4.f).x < 0 && sample(-6.f).x == other.x && sample(3.f).x == initial.x,
                  "rigid motion must update the instance without losing the skinned pose");
            pose(0.f, 0.f);
            check(sample(3.f).x < 0 && sample(0.f).x == initial.x && gpu->build_count() == builds,
                  "a second pose should update only affected geometry");
            pose(2.f, 1.f);
            Corona::Ecs::try_get<Corona::GeometryDevice>(moving.geometry)->skinned_mesh_outputs.clear();
            system.sync_vision_dynamic_scene(system.active_vision_runtime());
            check(sample(2.f).x < 0 && sample(0.f).x == initial.x,
                  "removing the published pose must restore the bind pose");
            publish(moving, solve_tip_pose());
            system.sync_vision_dynamic_scene(system.active_vision_runtime());
            check(sample(0.f).x < 0 && sample(3.f).x == initial.x,
                  "CCD and forward kinematics must move the rendered tip to its target");
            publish(moving, translated(2.f, 0.5f));
            publish(stationary, translated(1.f, 1.5f));
            system.sync_vision_dynamic_scene(system.active_vision_runtime());
            const auto first = sample(2.f);
            const auto second = sample(-5.f);
            check(first.x == initial.x && std::abs(first.z + 0.5f) < 1e-4f &&
                  second.x == other.x && std::abs(second.z + 1.5f) < 1e-4f &&
                  sample(0.f).x < 0 && sample(-6.f).x < 0,
                  "two dirty actors must use independent shared skinning outputs");
            const auto bytes = request.vertices.size_bytes();
            const auto shared_writer = Corona::Ecs::try_get<Corona::GeometryDevice>(moving.geometry)->skinning_write_buffer(0, id, bytes);
            auto other_key = system.make_vision_pipeline_key(CameraVisionRenderMode::ProgressivePathTracing);
            auto& other_runtime = system.get_or_create_runtime(other_key);
            check(system.initialize_engine_built_vision_runtime(other_runtime, other_key), "second Vision runtime failed");
            system.sync_vision_dynamic_scene(other_runtime);
            auto other_pipeline = vision::Global::instance().pipeline_shared();
            check(other_pipeline != pipeline &&
                  shared_writer == Corona::Ecs::try_get<Corona::GeometryDevice>(moving.geometry)->skinning_write_buffer(0, id, bytes),
                  "a second runtime must reuse the same producer allocation");
            auto& other_geometry = other_pipeline->scene().geometry();
            auto second_probe = gpu->device().compile(ocarina::Kernel{[&](BufferVar<float4> out, Float x) {
                auto hit = other_geometry.trace_closest(make_ray(make_float3(x, 0.f, -4.f), make_float3(0.f, 0.f, 1.f)));
                out.write(0u, make_float4(cast<float>(hit->is_hit())));
            }}, "Vision-Second-Runtime-Skin");
            auto second_hit = [&](float x) {
                float4 value{};
                other_pipeline->stream() << second_probe(result, x).dispatch(1u) << result.download(&value)
                                         << synchronize() << commit();
                return value.x == 1.f;
            };
            check(second_hit(2.f) && !second_hit(0.f), "a new runtime must consume the current shared pose");
            skin.reset(); // The shared allocation and both readers outlive the producer cache.
            publish(moving, translated(4.f, 0.f));
            system.sync_vision_dynamic_scene(other_runtime);
            system.sync_vision_dynamic_scene(system.active_vision_runtime());
            check(second_hit(4.f) && !second_hit(2.f) && sample(4.f).x == initial.x && sample(2.f).x < 0,
                  "both runtimes must consume the same subsequent pose");
            system.clear_vision_runtimes();
            check(!Corona::Ecs::try_get<Corona::GeometryDevice>(moving.geometry)->skinning_write_buffer(0, id, bytes),
                  "releasing all runtimes must retire the shared target");
            request.key = moving.geometry;
            request.output_target = {};
            const auto native_palette = translated(4.f, 0.f);
            const auto native_pose = skin.update(std::span(&request, 1), std::span(&native_palette, 1)).at(0);
            check(native_pose.output != shared_writer && native_pose.pose_changed,
                  "Mechanics must resume writing private storage after Vision closes");
        }
        Corona::Ecs::destroy(scene);
        Corona::Ecs::destroy(model);
    }
};
} // namespace Corona::Systems

int main() {
    try {
        Corona::Systems::VisionEngineSceneTest::run();
        std::cout << "PASS: direct shared GPU skinning, BLAS/TLAS and ray queries\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
