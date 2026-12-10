#include <corona/systems/optics/optics_system.h>
#include <corona/ecs/structural_commands.h>
#include <corona/resource/resource_manager.h>
#include <corona/resource/types/animation_pose.h>
#include "gpu_skinning.h"
#include "vision/vision_camera_adapter.h"
#include "vision/vision_geometry_adapter.h"
#include "rhi/context.h"
#include <cmath>
#include "base/mgr/pipeline.h"
#include "base/mgr/global.h"
#include <algorithm>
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
        const auto rigid_file = file.parent_path() / "rigid-triangle.obj";
        std::filesystem::copy_file(file, rigid_file, std::filesystem::copy_options::overwrite_existing);
        const auto rigid_model = Corona::Ecs::create_model_resource_entity(Corona::Ecs::CreateModelResourcePayload{});
        Corona::Ecs::try_get<Corona::ModelResource>(rigid_model)->model_id = manager.import_sync(rigid_file, options);
        {
            auto asset = manager.acquire_write<Resource::Scene>(Corona::Ecs::try_get<Corona::ModelResource>(rigid_model)->model_id);
            asset->data.materials.resize(1);
            asset->data.meshes.at(0).material_index = 0;
        }
        ActorFixture moving(model, 0.f), stationary(model, -4.f);
        ActorFixture rigid(rigid_model, 4.f);
        auto emission = std::make_shared<Materials::Overrides>(1);
        emission->front().base_color = std::array{0.f, 0.f, 0.f, 1.f};
        emission->front().emissive = std::array{17.f, 15.f, 12.f};
        Corona::Ecs::try_get<Corona::OpticsDevice>(rigid.optics)->material_overrides = emission;
        const auto environment = Corona::Ecs::create_environment_entity(Corona::Ecs::CreateEnvironmentPayload{});
        const auto scene = Corona::Ecs::create_scene_entity(Corona::Ecs::CreateScenePayload{});
        Corona::Ecs::try_get<Corona::SceneDevice>(scene)->actor_handles = {moving.actor, stationary.actor, rigid.actor};
        Corona::Ecs::try_get<Corona::SceneDevice>(scene)->environment = environment;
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
            check(actors.size() == 3 && actors[0]->mesh() != actors[1]->mesh(),
                  "independently skinned copies of one model must have separate vertex buffers");
            auto gpu = geometry.gpu_resource();
            auto result = gpu->device().create_buffer<float4>(1, "Vision skinned hit test");
            auto check_emitter = [&](const char* phase) {
                pipeline->activate_global_context();
                pipeline->activate_view_context(0u);
                const auto emitter = std::find_if(actors.begin(), actors.end(), [](const auto& instance) {
                    return instance->has_emission();
                });
                check(emitter != actors.end(), "fixture must retain its emissive triangle");
                auto& lights = pipeline->renderer().light_sampler();
                const uint light_index = (*emitter)->emission()->index();
                const auto center = transform_point<H>((*emitter)->o2w(), make_float3(0.f));
                auto output = gpu->device().create_buffer<float4>(3, "Dynamic emitter hit and sampling");
                auto shader = gpu->device().compile(ocarina::Kernel{[&](BufferVar<float4> out) {
                    const Float3 origin = make_float3(center.x, center.y, center.z - 4.f);
                    const auto ray = make_ray(origin, Float3{make_float3(0.f, 0.f, 1.f)});
                    const auto hit = geometry.trace_closest(ray);
                    vision::SampledWavelengths swl{3u};
                    const auto normal = make_float3(0.f, 0.f, 1.f);
                    vision::LightSampleContext ref{origin, normal, normal};
                    out.write(0u, make_float4(0.f));
                    $if(hit->is_hit()) {
                        auto it = geometry.compute_surface_interaction(hit, false);
                        auto value = lights->evaluate_hit_wi(ref, it, swl);
                        out.write(0u, make_float4(value.L.vec3(), cast<float>(it.light_id())));
                    };
                    auto value = lights->sample_wi(vision::SampledLight{light_index, 1.f}, ref,
                                                   make_float2(.3f, .6f), swl);
                    out.write(1u, make_float4(value.eval.L.vec3(), value.eval.pdf));
                    out.write(2u, make_float4(cast<float>(hit.inst_id), cast<float>(hit->is_hit()), 0.f, 0.f));
                }}, "Vision-Dynamic-Emitter");
                std::array<float4, 3> values{};
                pipeline->stream() << shader(output).dispatch(1u) << output.download(values.data())
                                   << synchronize() << commit();
                std::cout << "Emitter " << phase << " hit=" << values[0].x << ',' << values[0].y << ',' << values[0].z
                          << " sample=" << values[1].x << ',' << values[1].y << ',' << values[1].z
                          << " gpu_id=" << values[0].w << " cpu_id=" << (*emitter)->handle().light_id << '\n';
                check(values[2].y == 1.f && size_t(values[2].x) == size_t(emitter - actors.begin()),
                      "emitter probe must hit the intended triangle");
                check(values[1].w > 0.f && std::isfinite(values[1].w), "emitter sampling must have a finite positive PDF");
                for (unsigned c = 0; c < 3; ++c) {
                    const float expected = std::array{17.f, 15.f, 12.f}[c];
                    check(std::abs(values[0][c] - expected) < 1e-4f, "primary hit must retain emitter radiance");
                    check(std::abs(values[1][c] - expected) < 1e-4f, "direct sampling must retain emitter radiance");
                }
            };
            check_emitter("initial");
            // Removing the sun/atmosphere can reorder light topology without a
            // geometry rebuild. Hit emission must agree with direct sampling.
            EnvironmentDevice no_environment;
            no_environment.sky_intensity = 0.f;
            no_environment.sun_intensity = 0.f;
            check(system.sync_engine_vision_lighting(system.active_vision_runtime(), no_environment),
                  "disabling the environment must succeed");
            check_emitter("environment disabled");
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
            check_emitter("paused pose");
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
            check_emitter("animated pose");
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

            // Check the actual PT primary-ray motion buffers against independently
            // projected surface points. The one-bone fixture has a known affine pose.
            check(pipeline->renderer().integrator()->impl_type() == "pt", "motion fixture must use PT");
            pipeline->set_output_denoise(true);
            const auto size = make_uint2(64u, 32u);
            check(pipeline->create_view_context(801u, size, "ReBLUR") &&
                  pipeline->create_view_context(802u, size, "ReBLUR"), "motion views failed");
            check(system.sync_engine_vision_lighting(system.active_vision_runtime(),
                                                     *Corona::Ecs::try_get<EnvironmentDevice>(environment)),
                  "restoring the environment with multiple views must succeed");
            check_emitter("environment restored with views");
            check(system.sync_engine_vision_lighting(system.active_vision_runtime(), no_environment),
                  "disabling the environment with multiple views must succeed");
            check_emitter("environment disabled with views");
            auto positions = gpu->device().create_buffer<float4>(size.x * size.y, "Motion surface oracle");
            auto read_positions = gpu->device().compile(ocarina::Kernel{[&](BufferVar<vision::TriangleHit> hits, BufferVar<float4> out) {
                auto hit = hits.read(dispatch_id());
                Float4 value = make_float4(0.f, 0.f, 0.f, -1.f);
                $if(hit->is_hit()) {
                    auto it = geometry.compute_surface_interaction(hit, false);
                    value = make_float4(it.pos, cast<float>(hit.inst_id));
                };
                out.write(dispatch_id(), value);
            }}, "Motion-Surface-Oracle");
            struct MotionHistory {
                std::vector<float4x4> world;
                float4x4 w2c, s2r;
                bool valid{};
            } histories[2];
            CameraDevice camera;
            camera.width = size.x; camera.height = size.y;
            camera.position = {0.f, 0.f, -8.f}; camera.forward = {0.f, 0.f, 1.f};
            camera.world_up = {0.f, 1.f, 0.f}; camera.fov = 60.f;
            float skin_x = 2.f, skin_z = 0.5f;
            auto render_motion = [&](unsigned view, bool accumulating = false) {
                check(pipeline->activate_view_context(801u + view), "motion view missing");
                auto* fb = pipeline->frame_buffer();
                fb->auto_manage_accumulation_buffer(accumulating);
                fb->set_enable_accumulation(accumulating);
                Vision::sync_vision_camera(*pipeline, camera);
                pipeline->upload_data();
                auto& sensor = pipeline->scene().sensor();
                const auto w2c = inverse(sensor->host_c2w());
                const auto s2r = inverse(sensor->host_raster_to_sensor());
                std::vector<float4x4> world(actors.size());
                for (size_t i = 0; i < actors.size(); ++i) {
                    const auto deformation = i == size_t(initial.x) ? make_float3(skin_x, 0.f, -skin_z) :
                        i == size_t(other.x) ? make_float3(1.f, 0.f, -1.5f) : make_float3(0.f);
                    world[i] = actors[i]->o2w() * translation<H>(deformation);
                }
                pipeline->display(1.0 / 60.0);
                const auto frame = pipeline->frame_index() - 1u;
                std::vector<float4> points(size.x * size.y), colors(points.size());
                std::vector<float2> motion(points.size());
                std::vector<float> depth(points.size());
                pipeline->stream() << read_positions(fb->cur_visibility_buffer_view(frame), positions).dispatch(uint(points.size()))
                    << positions.download(points.data()) << fb->motion_vectors().download(motion.data())
                    << fb->motion_depth().download(depth.data()) << fb->rt_buffer().device_buffer().download(colors.data())
                    << synchronize() << commit();
                auto project = [](float3 p, const float4x4& view_matrix, const float4x4& raster_matrix) {
                    p = transform_point<H>(view_matrix, p);
                    return transform_point<H>(raster_matrix, p / p.z);
                };
                auto& previous = histories[view];
                unsigned hits = 0;
                std::vector<unsigned> instance_hits(actors.size());
                float max_error = 0.f;
                for (size_t i = 0; i < points.size(); ++i) {
                    check(std::isfinite(motion[i].x) && std::isfinite(motion[i].y) && std::isfinite(depth[i]),
                          "screen and depth motion must remain finite");
                    check(std::isfinite(colors[i].x) && std::isfinite(colors[i].y) && std::isfinite(colors[i].z),
                          "PT + ReBLUR output must remain finite");
                    if (points[i].w < 0.f) {
                        check(motion[i].x == 0.f && motion[i].y == 0.f && depth[i] == 0.f, "miss motion must be zero");
                        continue;
                    }
                    ++hits;
                    ++instance_hits[size_t(points[i].w)];
                    if (!previous.valid) continue;
                    const auto instance = size_t(points[i].w);
                    const auto current_point = points[i].xyz();
                    const auto old_point = transform_point<H>(previous.world[instance] * inverse(world[instance]), current_point);
                    const auto expected = project(current_point, w2c, s2r) - project(old_point, previous.w2c, previous.s2r);
                    const float expected_depth = transform_point<H>(previous.w2c, old_point).z -
                                                 transform_point<H>(w2c, current_point).z;
                    max_error = std::max(max_error, std::abs(motion[i].x - expected.x));
                    max_error = std::max(max_error, std::abs(motion[i].y - expected.y));
                    max_error = std::max(max_error, std::abs(depth[i] - expected_depth));
                }
                check(hits > 4, "motion fixture must cover visible pixels");
                for (auto count : instance_hits) check(count > 0, "every motion case must include each fixture mesh");
                std::cout << "Motion view=" << view << " frame=" << frame << " hits=" << hits
                          << " max_error=" << max_error << '\n';
                if (max_error >= 0.002f) std::cerr << "Motion error: " << max_error << '\n';
                check(max_error < 0.002f, "motion must track the previous rendered surface, including depth");
                previous = {std::move(world), w2c, s2r, true};
            };
            render_motion(0); render_motion(1); render_motion(0); // stationary/jitter
            {
                // REBLUR's coverage-AA stage must not classify animated geometry
                // as stationary merely because the camera did not move.
                vision::DenoiserDesc desc{"svgf"};
                desc.set_value("coverage_only", true);
                auto coverage = vision::Node::create_shared<vision::Denoiser>(desc);
                coverage->set_enabled(true); coverage->prepare(); coverage->compile();
                auto* fb = pipeline->frame_buffer();
                vision::RealTimeDenoiseInput input;
                input.resolution = size;
                input.direct = fb->direct_lighting(); input.indirect = fb->indirect_lighting();
                input.visibility = fb->cur_visibility_buffer_view(pipeline->frame_index() - 1u);
                input.prev_visibility = input.visibility;
                input.motion_vec = fb->motion_vectors();
                const auto eye = pipeline->scene().sensor()->position();
                input.camera_pos = input.prev_camera_pos = {eye.x, eye.y, eye.z};
                std::vector<vision::RadType4> radiance(size.x * size.y);
                for (uint frame = 0u; frame < 5u; ++frame) {
                    input.frame_index = frame;
                    std::fill(radiance.begin(), radiance.end(), vision::make_RadType4(frame == 4u ? 0.f : 1.f));
                    if (frame == 4u) gpu->record_visibility_change();
                    pipeline->stream() << input.direct.upload(radiance.data()) << input.indirect.upload(radiance.data())
                        << coverage->dispatch(input) << input.direct.download(radiance.data()) << synchronize() << commit();
                }
                for (auto value : radiance)
                    check(std::abs(float(value.x)) < 1e-5f, "moving geometry must not retain stationary coverage averages");
                std::cout << "PASS: geometry changes discard fixed-pixel coverage averages\n";
            }
            skin_x = 2.4f; skin_z = 0.8f;
            pose(skin_x, skin_z);
            check(pipeline->activate_view_context(801u) && pipeline->frame_index() == 2u,
                  "skeletal motion must preserve realtime PT denoising history");
            render_motion(0);
            // Several mechanics ticks between rendered frames must not replace view history.
            pose(2.6f, 0.9f);
            skin_x = 2.8f; skin_z = 1.f; pose(skin_x, skin_z);
            auto* root = Corona::Ecs::try_get<Corona::ModelTransform>(moving.transform);
            root->position.x = -0.4f;
            root->scale = {0.7f, 1.2f, 0.9f};
            root->euler_rotation.z = 15.f;
            system.sync_vision_dynamic_scene(system.active_vision_runtime());
            camera.position.x = 0.2f; camera.forward.x = 0.05f;
            render_motion(0); render_motion(1); // independent, slower camera
            render_motion(0); // stationary again
            auto* rigid_root = Corona::Ecs::try_get<Corona::ModelTransform>(rigid.transform);
            rigid_root->position.x -= 0.5f;
            rigid_root->position.z += 0.3f;
            rigid_root->euler_rotation.z = 20.f;
            rigid_root->scale = {1.2f, 0.8f, 1.f};
            system.sync_vision_dynamic_scene(system.active_vision_runtime());
            check_emitter("rigid transform");
            render_motion(0); // rigid-only mesh uses immutable local vertices
            camera.position.z -= 0.25f;
            render_motion(0); // camera-only depth motion
            geometry.build_accel(pipeline->stream());
            check_emitter("acceleration rebuild");
            histories[0].valid = false;
            render_motion(0);
            check(pipeline->frame_index() == 1u, "geometry rebuild must discard incompatible temporal history");
            render_motion(0, true);
            pose(3.f, 1.1f);
            check(pipeline->activate_view_context(801u) && pipeline->frame_index() == 0u,
                  "object motion must reset progressive accumulation");
            pipeline->remove_view_context(801u); pipeline->remove_view_context(802u);
            root->position.x = 0.f; root->scale = {1.f, 1.f, 1.f}; root->euler_rotation.z = 0.f;
            // Keep the new rigid fixture out of the existing cross-runtime ray probes.
            rigid_root->position.x = 10.f;
            pose(2.f, 0.5f);
            std::cout << "PASS: PT + ReBLUR skeletal/rigid/camera motion, view history and accumulation reset\n";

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
            Corona::Ecs::try_get<Corona::SceneDevice>(scene)->actor_handles = {moving.actor, rigid.actor};
            const auto rebuilt = system.rebuild_vision_scene(system.active_vision_runtime());
            check(rebuilt.complete() && actors.size() == 2, "removing an actor must rebuild the emitter's instance index");
            check_emitter("topology rebuild");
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
        Corona::Ecs::destroy(environment);
        Corona::Ecs::destroy(model);
        Corona::Ecs::destroy(rigid_model);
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
