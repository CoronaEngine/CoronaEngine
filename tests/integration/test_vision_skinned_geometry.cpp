#include <systems/optics/optics_system.h>
#include <ecs/structural_commands.h>
#include <resource/resource_manager.h>
#include <resource/types/animation_pose.h>
#include <kernel/system/i_system_context.h>
#include <systems/geometry/geometry_system.h>
#include <systems/mechanics/mechanics_system.h>
#include "gpu_skinning.h"
#include "vision/vision_camera_adapter.h"
#include "vision/vision_geometry_adapter.h"
#include "vision/vision_skinning_bridge.h"
#include "gpu_runtime/runtime.h"
#include "generator/slang/software_trace_config.h"
#include <cmath>
#include "base/mgr/pipeline.h"
#include "base/mgr/global.h"
#include "base/mgr/evaluation_debug.h"
#include "render_core/denoiser/ReBLUR/filter.h"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace Corona::Systems {
namespace {
void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

GpuSkinningPipeline::Matrix translated(float x, float z) {
    return {1,0,0,0, 0,1,0,0, 0,0,1,0, x,0,z,1};
}

using Matrix = GpuSkinningPipeline::Matrix;

void check_batched_skinning(GpuSkinningPipeline& skin) {
    // Equal-width rows, different tails, several reduction depths, a missing
    // palette, and multiple actors pointing to the same immutable source.
    constexpr std::array<unsigned, 9> sizes{511, 1, 65, 512, 9, 511, 0, 4099, 17};
    std::vector<Resource::Vertex> vertices(4099);
    std::vector<Resource::BoneWeights> weights(vertices.size());
    for (size_t i = 0; i < vertices.size(); ++i) {
        vertices[i].position = {float(i), -float(i), float(i % 7)};
        vertices[i].normal = {0.f, 1.f, 0.f};
        vertices[i].tex_coords = {float(i % 8) * .125f, .75f};
        weights[i].add_influence(0, 1.f);
    }
    std::array<GpuSkinningPipeline::Request, sizes.size()> requests{};
    std::array<Matrix, sizes.size()> palettes{};
    std::array<GpuSkinningPipeline::Batch, sizes.size()> batches{};
    for (size_t i = 0; i < sizes.size(); ++i) {
        requests[i] = {.key = i + 1, .revision = 1,
                       .vertices = std::span{vertices}.first(sizes[i]),
                       .weights = std::span{weights}.first(sizes[i]),
                       .readback = true, .reuse_unchanged = true};
        palettes[i] = translated(float(i * 9000), -float(i));
        batches[i] = {std::span{&requests[i], 1}, std::span{&palettes[i], i == 2 ? 0u : 1u}};
    }
    const auto check_rows = [&](int phase) {
        const auto result = skin.update_batch(batches);
        check(result.size() == sizes.size(), "missing batched skinning result");
        for (size_t i = 0; i < sizes.size(); ++i) {
            const auto& pose = result[i];
            check(pose.key == requests[i].key, "skin result returned in reduction order");
            if (!sizes[i]) {
                check(!pose.output && !pose.pose_changed, "empty mesh received a pose");
                continue;
            }
            const bool changed = !phase || (phase == 1 && (i == 1 || i == 5 || i == 7));
            check(pose.pose_changed == changed, "incorrect dirty mask after palette compaction");
            const float x = batches[i].finals.empty() ? 0.f : palettes[i][12];
            const float z = batches[i].finals.empty() ? 0.f : palettes[i][14];
            const auto last = float(sizes[i] - 1);
            check(pose.min_xyz == std::array{x, -last, z} &&
                  pose.max_xyz == std::array{x + last, 0.f, z + std::min(last, 6.f)},
                  "reduction mixed mesh bounds or reused another actor's pose");
            check(pose.vertices.size() == requests[i].vertices.size_bytes(), "missing packed skinning data");
            for (size_t j = 0; j < sizes[i]; ++j) {
                Resource::Vertex actual;
                std::memcpy(&actual, pose.vertices.data() + j * sizeof(actual), sizeof(actual));
                const auto& v = vertices[j];
                check(actual.position == std::array{v.position[0] + x, v.position[1], v.position[2] + z} &&
                      actual.normal == v.normal && actual.tex_coords == v.tex_coords,
                      "batched output changed the packed vertex layout or selected the wrong row");
            }
        }
        check(result[0].output != result[5].output, "shared skin inputs must have independent outputs");
    };
    check_rows(0);
    for (auto i : {1, 5, 7}) palettes[i][12] += 12.f;
    check_rows(1);
    const auto submissions = skin.submission_count();
    check_rows(2);
    check(skin.submission_count() == submissions, "paused palettes must skip all GPU work");

    // A new key precedes the resident copy. Interleave a different bind
    // mesh with the same width and verify both legacy render destinations.
    auto alternate = vertices;
    alternate[0].position[1] = 81.f;
    auto fresh = requests[0], other = requests[0];
    fresh.key = 1001;
    other.key = 1002;
    other.vertices = std::span{alternate}.first(sizes[0]);
    const auto bytes = static_cast<uint32_t>(fresh.vertices.size_bytes());
    fresh.output_target = HardwareBuffer::deviceLocal(bytes, 1, HardwareBuffer::Usage::StorageBuffer);
    fresh.vertex_buffer = HardwareBuffer(bytes, HardwareBuffer::Usage::VertexBuffer);
    fresh.storage_buffer = HardwareBuffer(bytes, HardwareBuffer::Usage::StorageBuffer);
    palettes[0][12] = -17.f;
    std::array<GpuSkinningPipeline::Batch, 3> mixed{{
        {std::span{&fresh, 1}, batches[5].finals}, {std::span{&other, 1}, batches[0].finals}, batches[0]}};
    const auto poses = skin.update_batch(mixed);
    std::vector<std::byte> copy(bytes);
    check(poses[0].output == fresh.output_target && poses[0].min_xyz[0] == palettes[5][12] &&
          poses[1].max_xyz[1] == 81.f && poses[2].max_xyz[1] == 0.f && poses[2].min_xyz[0] == -17.f,
          "new actors must not merge different bind meshes of the same length");
    for (const auto& target : {fresh.vertex_buffer, fresh.storage_buffer})
        check(target.copyToData(copy) && copy == poses[0].vertices, "batched render copy selected the wrong output");
    alternate[0].position[1] = 91.f;
    ++other.revision;
    const auto changed = skin.update_batch(mixed);
    check(!changed[0].pose_changed && changed[1].pose_changed && !changed[2].pose_changed &&
          changed[1].max_xyz[1] == 91.f, "mesh revision must invalidate only the modified bind data");
    skin.reset();
}

// Independent Corona-space reference. Accumulate in double, reflect only the result.
std::array<float, 3> skin_position_cpu(const Resource::Vertex& vertex, const Resource::BoneWeights& weights,
                                       std::span<const Matrix> pose) {
    std::array<double, 3> sum{};
    double total = 0;
    for (size_t i = 0; i < weights.ids.size(); ++i) {
        const double weight = weights.weights[i];
        if (size_t(weights.ids[i]) >= pose.size() || !std::isfinite(weight) || weight <= 0) continue;
        const auto& m = pose[weights.ids[i]];
        const auto& p = vertex.position;
        for (size_t j = 0; j < 3; ++j)
            sum[j] += weight * (m[j] * p[0] + m[j + 4] * p[1] + m[j + 8] * p[2] + m[j + 12]);
        total += weight;
    }
    auto result = vertex.position;
    if (total > 0)
        for (size_t j = 0; j < 3; ++j) result[j] = float(sum[j] / total);
    result[2] = -result[2];
    return result;
}

struct TickContext : Kernel::ISystemContext {
    GeometrySystem geometry;
    Kernel::IEventStreamRegistry* event_stream_registry() override { return nullptr; }
    Kernel::ISystem* get_system(std::string_view name) override { return name == "Geometry" ? &geometry : nullptr; }
    float get_delta_time() const override { return 0.f; }
    uint64_t get_frame_number() const override { return 0; }
};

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
    static void check_blended_motion(OpticsSystem& system, EntityId scene, const std::filesystem::path& file,
                                     const Resource::ModelImportOptions& options) {
        using namespace ocarina;
        const auto path = file.parent_path() / "blended-triangles.obj";
        std::filesystem::copy_file(file, path, std::filesystem::copy_options::overwrite_existing);
        auto& manager = Resource::ResourceManager::get_instance();
        const auto id = manager.import_sync(path, options);
        auto model = Corona::Ecs::create_model_resource_entity(Corona::Ecs::CreateModelResourcePayload{});
        Corona::Ecs::try_get<Corona::ModelResource>(model)->model_id = id;
        ActorFixture actor(model, 0.f);
        auto* native = Corona::Ecs::try_get<Corona::GeometryDevice>(actor.geometry);
        Corona::Ecs::try_get<Corona::SceneDevice>(scene)->actor_handles = {actor.actor};

        const float large = std::numeric_limits<float>::max();
        const float inf = std::numeric_limits<float>::infinity();
        const float nan = std::numeric_limits<float>::quiet_NaN();
        using Weights = Resource::BoneWeights;
        const Weights mixed{{0, 1}, {2, 2}}, extreme{{0, 1}, {large, large}}, finite{{0, 1}, {inf, 1}},
            invalid{{-1, 4, 0, 1}, {1, 1, nan, -1}}, four{{0, 1, 2, 3}, {.1f, .3f, .4f, .2f}};
        const Matrix example[] = {translated(0, 0), translated(2, 0)};
        Resource::Vertex unit;
        unit.position = {1, 0, 0};
        check(skin_position_cpu(unit, mixed, example)[0] == 2 && skin_position_cpu(unit, extreme, example)[0] == 2 &&
              skin_position_cpu(unit, finite, example)[0] == 3 && skin_position_cpu(unit, invalid, example)[0] == 1,
              "reference must reject invalid influences and normalize finite weights");
        std::vector<Resource::MeshData> meshes;
        std::vector<std::vector<Matrix>> poses(4);
        {
            auto asset = manager.acquire_write<Resource::Scene>(id);
            auto& data = asset->data;
            auto& skel = data.skeleton.emplace();
            skel.global_inverse = translated(-.1f, .13f);
            skel.bone_count = 4;
            skel.nodes.resize(5);
            skel.nodes[0].name = "root";
            for (int i = 0; i < 4; ++i) {
                skel.nodes[0].children.push_back(i + 1);
                auto& node = skel.nodes[i + 1];
                node.parent = 0;
                node.name = "joint" + std::to_string(i);
                skel.bone_map[node.name].id = i;
            }
            for (int p = 0; p < 4; ++p) {
                auto& clip = data.animations.emplace_back();
                clip.name = "pose" + std::to_string(p);
                clip.duration = 25;
                for (int i = 0; i < 4; ++i) {
                    auto& channel = clip.channels.emplace_back();
                    channel.bone_name = skel.nodes[i + 1].name;
                    const float a = (p + 1) * (i % 2 ? -.027f : .018f);
                    channel.positions.push_back({0, {.02f * p, a, .08f * p + a}});
                    channel.rotations.push_back({0, {0, std::sin(a), 0, std::cos(a)}});
                    channel.scales.push_back({0, {1.f + a, 1.f - a, .9f}});
                }
                Resource::compute_pose(skel, clip, 0.f, poses[p]);
            }
            data.mesh_instances.clear();
            data.meshes.resize(2, data.meshes.front());
            for (int i = 0; i < 2; ++i) {
                auto& mesh = data.meshes[i];
                mesh.vertices.resize(6, mesh.vertices.front());
                for (int v = 0; v < 6; ++v)
                    mesh.vertices[v].position = {float(4 * i + 2 * (v / 3) - 3) + (v % 3 == 2 ? 0.f : v % 3 ? .86f : -.86f),
                                                 v % 3 == 2 ? 1.3f : -1.3f, .15f * (v % 3 - 1)};
                mesh.indices = {0, 1, 2, 3, 4, 5};
                mesh.bone_weights = {Weights{{0}, {1}}, Weights{{1}, {1}}, mixed, extreme, finite, invalid};
                if (i) mesh.bone_weights[2] = four;
            }
            meshes = data.meshes;
        }
        TickContext ctx;
        MechanicsSystem mechanics;
        check(mechanics.initialize(&ctx), "mechanics initialization");
        native->mesh_handles.resize(2);
        for (auto& mesh : native->mesh_handles)
            mesh.vertexStorageBuffer = HardwareBuffer::deviceLocal(6, sizeof(Resource::Vertex), HardwareBuffer::Usage::StorageBuffer);
        mechanics.update();
        const bool restir = system.current_vision_render_mode_ == CameraVisionRenderMode::ReSTIR;
        check(system.init_vision_lazy(), "blended scene initialization");
        auto pipeline = vision::Global::instance().pipeline_shared();
        auto sync = [&] { system.sync_vision_dynamic_scene(system.active_vision_runtime()); };
        auto tick = [&](int p) {
            native->animation_player->request_switch("pose" + std::to_string(p), 0);
            mechanics.update();
            check(native->skinned_aabb_valid && native->skinned_mesh_outputs.size() == 2,
                  "production tick must complete skinning and collision before publication");
        };
        const auto& instances = pipeline->scene().instances();
        check(instances.size() == 2, "two skinned meshes expected");
        {
            const auto& data = *pipeline->scene().geometry().data();
            const auto& input = data.skinning_vertices();
            check(input.size() == 12 && instances[0]->mesh()->skinning_palette() == instances[1]->mesh()->skinning_palette(),
                  "two static mesh ranges must share one palette");
            std::vector<vision::SkinningVertex> records(input.size());
            pipeline->stream() << input.download(records.data()) << synchronize() << commit();
            for (int m = 0; m < 2; ++m) {
                const auto base = data.skinning_vertex_offsets().at(instances[m]->mesh()->index());
                for (int v = 0; v < 6; ++v) {
                    const auto& r = records.at(base + v);
                    const auto& p = meshes[m].vertices[v].position;
                    check(r.bind_position.x == p[0] && r.bind_position.y == p[1] && r.bind_position.z == -p[2] &&
                          r.bind_position.w == 1, "static GPU bind positions must preserve mesh boundaries and reflect Z");
                    for (int j = 0; j < 4; ++j)
                        check(r.bone_ids[j] == uint(meshes[m].bone_weights[v].ids[j]) && std::isfinite(r.bone_weights[j]),
                              "packed bone indices and finite weights");
                }
                check(records[base + 3].bone_weights.x == 1 && records[base + 3].bone_weights.y == 1 &&
                      records[base + 4].bone_weights.x == 0, "scale extreme weights and filter infinity");
            }
        }
        pipeline->set_output_denoise(true);
        auto size = make_uint2(64u, 32u);
        check(pipeline->create_view_context(901, size, "ReBLUR") && pipeline->create_view_context(902, size, "ReBLUR"),
              "multi-bone views");
        CameraDevice camera;
        camera.position = {0.f, 0.f, -6.f};
        camera.forward = {0.f, 0.f, 1.f};
        camera.world_up = {0.f, 1.f, 0.f};
        camera.fov = 60.f;
        struct History {
            std::array<std::array<float3, 6>, 2> world;
            float4x4 w2c, s2r;
            bool valid{};
        } history[2];
        auto render = [&](uint view, int pose0, int pose1, bool moving) {
            check(pipeline->activate_view_context(901 + view), "activate blended view");
            auto* fb = pipeline->frame_buffer();
            fb->auto_manage_accumulation_buffer(false);
            fb->set_enable_accumulation(false);
            camera.width = size.x; camera.height = size.y;
            Vision::sync_vision_camera(*pipeline, camera);
            pipeline->upload_data();
            auto& sensor = pipeline->scene().sensor();
            History current{};
            current.w2c = inverse(sensor->host_c2w());
            current.s2r = inverse(sensor->host_raster_to_sensor());
            current.valid = true;
            pipeline->display(1. / 60.);
            auto& stream = pipeline->stream();
            std::vector<TriangleHit> hits(size.x * size.y);
            std::vector<float2> xy(hits.size());
            std::vector<float> depth(hits.size());
            std::vector<float4> color(hits.size());
            std::array<std::array<vision::Vertex, 6>, 2> gpu;
            for (int i = 0; i < 2; ++i) stream << instances[i]->mesh()->vertex_buffer().view().download(gpu[i].data());
            stream << fb->cur_visibility_buffer_view(pipeline->frame_index() - 1).download(hits.data())
                   << fb->motion_vectors().download(xy.data()) << fb->motion_depth().download(depth.data())
                   << fb->rt_buffer().device_buffer().download(color.data()) << synchronize() << commit();
            float vertex_error = 0;
            for (int i = 0; i < 2; ++i) {
                const int p = i ? pose1 : pose0;
                const auto palette = p < 0 ? std::span<const Matrix>{} : std::span<const Matrix>{poses.at(p)};
                for (int v = 0; v < 6; ++v) {
                    const auto local = skin_position_cpu(meshes[i].vertices[v], meshes[i].bone_weights[v], palette);
                    for (int c = 0; c < 3; ++c) {
                        const float error = std::abs(gpu[i][v].pos[c] - local[c]);
                        check(std::isfinite(error) && error < 1e-4f, "published GPU position disagrees with FK reference");
                        vertex_error = std::max(vertex_error, error);
                    }
                    current.world[i][v] = transform_point<H>(instances[i]->o2w(), make_float3(local[0], local[1], local[2]));
                }
            }
            auto& previous = history[view];
            float max_xy = 0, max_z = 0, magnitude = 0;
            unsigned covered = 0;
            bool interior = false;
            for (size_t j = 0; j < hits.size(); ++j) {
                const auto& hit = hits[j];
                check(std::isfinite(xy[j].x) && std::isfinite(xy[j].y) && std::isfinite(depth[j]) &&
                      std::isfinite(color[j].x) && std::isfinite(color[j].y) && std::isfinite(color[j].z),
                      "blended motion and render output must be finite");
                if (!previous.valid || hit.is_miss())
                    check(xy[j].x == 0 && xy[j].y == 0 && depth[j] == 0, "invalid history and misses must be zero");
                if (hit.is_miss()) continue;
                check(hit.inst_id < 2 && hit.prim_id < 2, "unexpected triangle");
                covered |= 1u << (2 * hit.inst_id + hit.prim_id);
                const float u = hit.bary.x, v = hit.bary.y, w = 1 - u - v;
                if (!hit.prim_id && u > .1f && v > .1f && w > .1f && std::abs(v - w) > .1f) interior = true;
                if (!previous.valid) continue;
                auto project = [&](const History& h) {
                    const auto* t = &h.world[hit.inst_id][3 * hit.prim_id];
                    const auto p = transform_point<H>(h.w2c, u * t[0] + v * t[2] + w * t[1]);
                    const auto pixel = transform_point<H>(h.s2r, p / p.z);
                    return make_float3(pixel.x, pixel.y, -p.z);
                };
                const auto expected = project(current) - project(previous);
                check(std::isfinite(expected.x) && std::isfinite(expected.y) && std::isfinite(expected.z), "finite reference");
                magnitude = std::max({magnitude, std::abs(expected.x), std::abs(expected.y), std::abs(expected.z)});
                max_xy = std::max({max_xy, std::abs(xy[j].x - expected.x), std::abs(xy[j].y - expected.y)});
                max_z = std::max(max_z, std::abs(depth[j] - expected.z));
            }
            std::cout << "Blended view=" << view << " poses=" << pose0 << ',' << pose1 << " vertex=" << vertex_error
                      << " xy=" << max_xy << " depth=" << max_z << " magnitude=" << magnitude << '\n';
            check(covered == 15 && interior && (!moving || magnitude > .01f), "all triangles and moving interior required");
            check(max_xy < .002f && max_z < .002f, "multi-bone motion must match last rendered frame");
            previous = current;
        };
        tick(0); sync();
        if (restir) {
            const auto diagnostics = vision::evaluation_debug::directory(1u);
            check(!diagnostics.empty(), "ReSTIR test needs the frame 1 diagnostic directory");
            const auto guide_file = diagnostics / "native_reblur_samples_raw.guides.bin";
            std::filesystem::remove(guide_file);
            render(0, 0, 0, false);
            render(1, 0, 0, false);
            check(pipeline->renderer().integrator()->impl_type() == "rt", "ReSTIR test cannot fall back to PT");
            tick(2); sync();
            for (auto view : {901u, 902u})
                check(pipeline->activate_view_context(view) && pipeline->frame_index() == 1u,
                      "skeletal motion must preserve ReSTIR history for each view");
            render(0, 2, 2, true);
            check(pipeline->frame_index() == 2u, "ReSTIR must advance across poses");
            // At 64x32 the native diagnostic includes every pixel, plane zero first.
            std::vector<vision::reblur::Guide> guides(size.x * size.y);
            std::ifstream input(guide_file, std::ios::binary);
            check(bool(input.read(reinterpret_cast<char*>(guides.data()), guides.size() * sizeof(guides[0]))),
                  "ReSTIR must emit native GI guides for the moving frame");
            auto* fb = pipeline->frame_buffer();
            std::vector<float2> xy(guides.size());
            std::vector<float> z(guides.size());
            pipeline->stream() << fb->motion_vectors().download(xy.data()) << fb->motion_depth().download(z.data())
                               << synchronize() << commit();
            unsigned moving = 0;
            for (size_t i = 0; i < guides.size(); ++i) {
                if (std::abs(xy[i].x) + std::abs(xy[i].y) < .05f) continue;
                const auto& g = guides[i];
                check((g.identity.w & 3u) == 3u && std::abs(g.diffuse_factor.w - xy[i].x) < .002f &&
                      std::abs(g.specular_factor.w - xy[i].y) < .002f &&
                      std::abs(half_to_float(uint16_t(g.identity.w >> 16u)) - z[i]) < .002f,
                      "GI guide must match the CPU-verified skeletal screen and depth motion");
                ++moving;
            }
            check(moving > 10, "ReSTIR fixture must cover moving pixels");
            pipeline->scene().geometry().build_accel(pipeline->stream());
            history[0].valid = false;
            render(0, 2, 2, false);
            check(pipeline->frame_index() == 1u, "geometry rebuild must reset ReSTIR history");
            fb->auto_manage_accumulation_buffer(true);
            fb->set_enable_accumulation(true);
            tick(3); sync();
            check(pipeline->activate_view_context(901u) && pipeline->frame_index() == 0u,
                  "skeletal motion must still reset accumulation");
            std::cout << "PASS: ReSTIR multi-view history and GI guide motion, pixels=" << moving << '\n';
            mechanics.shutdown();
            system.clear_vision_runtimes();
            Corona::Ecs::destroy(model);
            return;
        }
        const auto first_pose = native->skinned_mesh_outputs[0].final_matrices;
        check(first_pose && first_pose == native->skinned_mesh_outputs[1].final_matrices && first_pose->size() == 4,
              "one immutable palette per geometry");
        const auto original = *first_pose;
        {
            Vision::VisionSkinningBridge reader(pipeline->device(), {
                {actor.geometry, id, 0, instances[0]->mesh()}, {actor.geometry, id, 1, instances[1]->mesh()}});
            check(reader.update(*pipeline, false), "reader must accept a complete snapshot");
            auto& outputs = native->skinned_mesh_outputs;
            const auto saved = outputs;
            const auto revision = pipeline->scene().geometry().gpu_resource()->visibility_revision();
            auto reject = [&] {
                bool rejected = false;
                try { reader.update(*pipeline, false); }
                catch (const std::runtime_error&) { rejected = true; }
                check(rejected && revision == pipeline->scene().geometry().gpu_resource()->visibility_revision(),
                      "inconsistent skinning must fail before updating any mesh");
                outputs = saved;
            };
            outputs[0].final_matrices.reset(); reject();
            outputs[0].final_matrices = std::make_shared<const SkinningMatrices>(1); reject();
            ++outputs[0].revision;
            outputs[1].final_matrices = std::make_shared<const SkinningMatrices>(original); reject();
            outputs[0].vertices = outputs[1].vertices; reject();
            outputs[0].final_matrices = outputs[1].final_matrices = std::make_shared<const SkinningMatrices>(poses[3]);
            reject();
            check(!reader.update(*pipeline, false), "rejected snapshots must not change accepted revisions");
        }
        tick(0);
        check(native->skinned_mesh_outputs[0].final_matrices == first_pose, "unchanged palette should be reused");
        render(0, 0, 0, false); render(1, 0, 0, false);
        tick(1); tick(2); sync();
        check(*first_pose == original && first_pose != native->skinned_mesh_outputs[0].final_matrices,
              "new ticks must not mutate retained palettes");
        render(0, 2, 2, true);
        tick(3); sync();
        render(1, 3, 3, true); render(0, 3, 3, true); render(0, 3, 3, false);
        native->skinned_mesh_outputs[0] = {};
        sync(); render(0, -1, 3, true);
        native->skinned_mesh_outputs.clear();
        sync(); render(0, -1, -1, true);
        tick(0); sync(); render(0, 0, 0, true);
        pipeline->invalidate_view_context(902); // Idle view retains its last geometric sample.
        render(1, 0, 0, true);
        pipeline->remove_view_context(902);
        check(pipeline->create_view_context(902, size, "ReBLUR"), "recreate motion view");
        history[1].valid = false;
        render(1, 0, 0, false);
        tick(1); sync(); render(1, 1, 1, true);
        size = make_uint2(80u, 40u);
        pipeline->change_resolution(size);
        history[1].valid = false;
        render(1, 1, 1, false);
        tick(2); sync(); render(1, 2, 2, true);

        // The native storage is already deformed. An incomplete CPU bind mesh
        // must not be replaced by a readback of that storage.
        {
            auto asset = manager.acquire_write<Resource::Scene>(id);
            asset->data.meshes[0].vertices.clear();
        }
        check(Vision::inspect_vision_geometry().skipped_no_data == 1, "missing bind vertices are transient");
        {
            auto asset = manager.acquire_write<Resource::Scene>(id);
            asset->data.meshes[0].vertices = meshes[0].vertices;
            asset->data.meshes[0].bone_weights.pop_back();
        }
        check(Vision::build_vision_geometry(pipeline->scene()).invalid_data == 1 && instances.size() == 2,
              "malformed weights must preserve the complete scene");
        {
            auto asset = manager.acquire_write<Resource::Scene>(id);
            asset->data.meshes[0].bone_weights = meshes[0].bone_weights;
            asset->data.skeleton->bone_count = 0;
        }
        check(Vision::inspect_vision_geometry().invalid_data == 2, "reject invalid bone counts");
        auto* resource = Corona::find_model_resource(model);
        resource->model_id = 0;
        check(Vision::inspect_vision_geometry().skipped_no_data == 1, "native pose must not substitute for missing source");

        // Replace the model while retaining the view. Extra instances are off
        // camera so the same independent two-mesh motion oracle remains valid.
        const auto replacement = file.parent_path() / "replacement-skeleton.obj";
        std::filesystem::copy_file(file, replacement, std::filesystem::copy_options::overwrite_existing);
        const auto replacement_id = manager.import_sync(replacement, options);
        {
            auto asset = manager.acquire_write<Resource::Scene>(replacement_id);
            auto original_asset = manager.acquire_read<Resource::Scene>(id);
            auto& data = asset->data;
            data.animations = original_asset->data.animations;
            data.skeleton = original_asset->data.skeleton;
            auto& skeleton = *data.skeleton;
            skeleton.bone_count = 5;
            skeleton.nodes[0].children.push_back(5);
            auto& extra = skeleton.nodes.emplace_back();
            extra.parent = 0;
            extra.name = "extra";
            skeleton.bone_map[extra.name].id = 4;
            // Slot 4 used to be out of range. It now contributes the extra
            // joint's pose, including the non-identity global inverse.
            for (size_t p = 0; p < poses.size(); ++p)
                Resource::compute_pose(skeleton, data.animations[p], 0.f, poses[p]);
            data.meshes = meshes;
            data.meshes.push_back(meshes.front());
            data.meshes.back().bone_weights.clear();
            data.mesh_instances = {{0}, {1}, {0}, {2}};
            data.mesh_instances[2].transform = translated(15.f, 0.f);
            data.mesh_instances[3].transform = translated(-15.f, 0.f);
        }
        const auto old_target = native->skinned_write_targets.at(0);
        resource->model_id = replacement_id;
        mechanics.update();
        check(system.rebuild_vision_scene(system.active_vision_runtime()).complete(), "replacement geometry build");
        check(old_target.expired() && instances.size() == 4 && instances[0]->mesh() == instances[2]->mesh() &&
              instances[0]->mesh()->skinning_palette()->matrices.size() == 5 && !instances[3]->mesh()->skinning_palette() &&
              pipeline->scene().geometry().data()->skinning_vertices().size() == 12,
              "replacement must retire the old target and share static inputs across repeated instances");
        {
            Vision::VisionSkinningBridge reader(pipeline->device(), {
                {actor.geometry, replacement_id, 0, instances[0]->mesh()},
                {actor.geometry, replacement_id, 1, instances[1]->mesh()}});
            history[1].valid = false;
            tick(0); reader.update(*pipeline, false); render(1, 0, 0, false);
            tick(1); reader.update(*pipeline, false); render(1, 1, 1, true);
        }
        pipeline->remove_view_context(901);
        {
            auto asset = manager.acquire_write<Resource::Scene>(replacement_id);
            asset->data.mesh_instances.clear();
            asset->data.meshes = meshes;
            for (auto& mesh : asset->data.meshes) mesh.bone_weights.clear();
        }
        check(system.rebuild_vision_scene(system.active_vision_runtime()).complete(), "rigid-only scene");
        history[1].valid = false;
        render(1, -1, -1, false);
        camera.position.z -= .2f;
        render(1, -1, -1, true);
        Corona::Ecs::try_get<Corona::SceneDevice>(scene)->actor_handles.clear();
        check(system.rebuild_vision_scene(system.active_vision_runtime()).complete() && instances.empty(), "empty scene");
        check(pipeline->activate_view_context(902), "empty view");
        for (int frame = 0; frame < 2; ++frame) {
            pipeline->upload_data();
            pipeline->display(1. / 60.);
            std::vector<float2> xy(size.x * size.y);
            std::vector<float> depth(xy.size());
            pipeline->stream() << pipeline->frame_buffer()->motion_vectors().download(xy.data())
                               << pipeline->frame_buffer()->motion_depth().download(depth.data())
                               << synchronize() << commit();
            for (size_t j = 0; j < xy.size(); ++j)
                check(xy[j].x == 0 && xy[j].y == 0 && depth[j] == 0, "empty scene motion");
        }
        pipeline->remove_view_context(902);
        mechanics.shutdown();
        Corona::Ecs::try_get<Corona::SceneDevice>(scene)->actor_handles = {actor.actor};
        {
            auto asset = manager.acquire_write<Resource::Scene>(replacement_id);
            asset->data.meshes = meshes;
            asset->data.skeleton->bone_count = std::numeric_limits<int>::max();
        }
        check(Vision::inspect_vision_geometry().invalid_data == 2, "reject palettes that exceed GPU indexing");
        system.clear_vision_runtimes();
        Corona::Ecs::destroy(model);
    }

    static void run(std::string_view mode) {
        using namespace ocarina;
        auto& hub = SharedDataHub::instance();
        const auto file = std::filesystem::current_path() / "engine-scene-test-assets" / "skinned-triangle.obj";
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file) << "v -1 -1 0\nv 1 -1 0\nv 0 1 0\nvn 0 0 1\nf 1//1 2//1 3//1\n";
        Resource::ModelImportOptions options;
        options.scene_geometry = true;
        if (mode == "--restir-motion") {
            const auto scene = Corona::Ecs::create_scene_entity(Corona::Ecs::CreateScenePayload{});
            const auto environment = Corona::Ecs::create_environment_entity(Corona::Ecs::CreateEnvironmentPayload{});
            Corona::Ecs::try_get<Corona::SceneDevice>(scene)->environment = environment;
            OpticsSystem system;
            system.current_vision_render_mode_ = CameraVisionRenderMode::ReSTIR;
            system.vision_device_ = std::make_unique<Device>();
            struct Cleanup {
                OpticsSystem& system;
                ~Cleanup() { system.shutdown_vision_backend(); }
            } cleanup{system};
            check_blended_motion(system, scene, file, options);
            Corona::Ecs::destroy(scene);
            Corona::Ecs::destroy(environment);
            return;
        }
        auto& manager = Resource::ResourceManager::get_instance();
        const auto id = manager.import_sync(file, options);
        check(id != 0, "mesh import failed");
        std::vector<Resource::Vertex> vertices;
        std::vector<Resource::BoneWeights> weights;
        {
            auto asset = manager.acquire_write<Resource::Scene>(id);
            asset->data.skeleton.emplace().bone_count = 1;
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
        auto run_fixture = [&] {
            OpticsSystem system;
            system.current_vision_render_mode_ = CameraVisionRenderMode::PathTracing;
            system.vision_device_ = std::make_unique<Device>();
            struct Cleanup {
                OpticsSystem& system;
                ~Cleanup() { system.shutdown_vision_backend(); }
            } cleanup{system};
            GpuSkinningPipeline skin;
            check_batched_skinning(skin);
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
                {paused.output, id, paused.pose_revision, paused.min_xyz, paused.max_xyz,
                 std::make_shared<const SkinningMatrices>(1, paused_palette)}};
            request.key = stationary.geometry;
            const auto other_palette = translated(0.f, .25f);
            const auto second_pose = skin.update(std::span(&request, 1), std::span(&other_palette, 1)).at(0);
            Corona::Ecs::try_get<Corona::GeometryDevice>(stationary.geometry)->skinned_mesh_outputs = {
                {second_pose.output, id, second_pose.pose_revision, second_pose.min_xyz, second_pose.max_xyz,
                 std::make_shared<const SkinningMatrices>(1, other_palette)}};
            check(system.init_vision_lazy(), "Vision scene failed");
            auto pipeline = vision::Global::instance().pipeline_shared();
            auto& geometry = pipeline->scene().geometry();
            const auto& actors = pipeline->scene().instances();
            check(actors.size() == 3 && actors[0]->mesh() != actors[1]->mesh(),
                  "independently skinned copies of one model must have separate vertex buffers");
            check(actors[0]->mesh()->skinning_palette() != actors[1]->mesh()->skinning_palette() &&
                  !actors[2]->mesh()->skinning_palette(), "palettes belong to the geometry, not the model");
            auto gpu = geometry.gpu_resource();
            auto result = gpu->device().create_buffer<float4>(1, "Vision skinned hit test");
            auto check_emitter = [&](const char* phase, float red = 17.f) {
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
                    const float expected = std::array{red, 15.f, 12.f}[c];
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
                const auto shadow = cast<float>(geometry.trace_occlusion(ray));
                Var<float4> sample = make_float4(-1.f, 0.f, 0.f, shadow);
                $if(hit->is_hit()) {
                    auto surface = geometry.compute_surface_interaction(hit, false);
                    sample = make_float4(cast<float>(hit.inst_id), surface.pos.x, surface.pos.z, shadow);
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
                      "the skin dispatch must publish the shared allocation itself");
                check(output.vertices.empty(), "production poses must not require vertex readback");
                Corona::Ecs::try_get<Corona::GeometryDevice>(actor.geometry)->skinned_mesh_outputs = {
                    {output.output, id, output.pose_revision, output.min_xyz, output.max_xyz,
                     std::make_shared<const SkinningMatrices>(1, matrix)}};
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
            check(sample(-4.f).x == other.x && std::abs(sample(-4.f).z + .25f) < 1e-4f,
                  "initializing several paused actors together must preserve each independent pose");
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
            if (!gpu->device().software_trace() || ocarina::detail::software_clipmap_enabled()) {
                auto* visibility = Corona::find_visibility(stationary.optics);
                check(visibility && visibility->visible, "expected a visible instance");
                visibility->visible = false;
                system.sync_vision_dynamic_scene(system.active_vision_runtime());
                const auto hidden = sample(-4.f);
                check(hidden.x < 0 && hidden.w == 0.f && sample(3.f).x == initial.x,
                      "hidden instances must miss both closest-hit and shadow rays without shifting their neighbors");
                check(actors.size() == 3 && gpu->build_count() == builds && gpu->visibility_revision() != version,
                      "hiding must update visibility and preserve the instance table");
                check_emitter("hidden neighbor");
                visibility->visible = true;
                system.sync_vision_dynamic_scene(system.active_vision_runtime());
                const auto shown = sample(-4.f);
                check(shown.x == other.x && shown.w == 1.f && gpu->build_count() == builds,
                      "showing must restore the same instance and shadow without a full build");
                std::cout << "PASS: visibility masks preserve hit IDs, shadows and neighboring emitters\n";
            }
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

            if (mode == "--geometry-only") {
                if (!gpu->device().software_trace() || !ocarina::detail::software_clipmap_enabled()) return;
                // A common bone rotation can move the old field, including
                // the Z-axis conversion at the Mechanics/Vision boundary.
                // A subsequent scale changes its sampling density.
                auto rotation = translated(2.f, .5f);
                rotation[0] = rotation[10] = .8f;
                rotation[2] = -.6f;
                rotation[8] = .6f;
                publish(moving, rotation);
                system.sync_vision_dynamic_scene(system.active_vision_runtime());
                const auto turned = sample(2.2f);
                check(turned.x == initial.x && turned.w == 1.f && std::abs(turned.z + .35f) < 1.e-4f &&
                      sample(2.6f).x < 0 && sample(-5.f).x == other.x,
                      "a rotated field must retain the original actor, depth and shadow");
                auto stretch = rotation;
                stretch[0] *= 2.f;
                stretch[2] *= 2.f;
                publish(moving, stretch);
                system.sync_vision_dynamic_scene(system.active_vision_runtime());
                const auto wider = sample(2.6f);
                check(wider.x == initial.x && wider.w == 1.f && std::abs(wider.z + .05f) < 1.e-4f,
                      "a nonrigid pose must cover samples outside the rotated field");
                publish(moving, translated(2.f, .5f));
                system.sync_vision_dynamic_scene(system.active_vision_runtime());
                check(sample(2.6f).x < 0 && sample(2.f).x == initial.x && sample(-5.f).x == other.x,
                      "restoring a pose must remove the stretched field without disturbing another actor");

                auto& runtime = system.active_vision_runtime();
                check(system.sync_engine_vision_lighting(runtime, *Corona::Ecs::try_get<EnvironmentDevice>(environment)),
                      "restore engine lighting before topology changes");
                const auto original_light = actors.at(2)->emission();
                const auto existing_actor = actors.at(0)->mesh();
                const auto retained_vertices = existing_actor->vertex_buffer().view().native();
                const auto* sky = pipeline->scene().light_manager().env_light();
                auto& members = Corona::Ecs::try_get<Corona::SceneDevice>(scene)->actor_handles;
                ActorFixture added(model, -2.f);
                members.push_back(added.actor);
                const auto gpu_geometry = pipeline->scene().geometry().gpu_resource();
                const auto before_spawn = gpu_geometry->build_count();
                const auto sync_topology = [&] {
                    for (int i = 0; i < 4; ++i) system.sync_vision_scene_topology(runtime);
                    system.sync_vision_dynamic_scene(runtime);
                };
                sync_topology();
                check(gpu_geometry->build_count() == before_spawn + 1 &&
                      gpu_geometry->accel_mesh_ids().size() == 4,
                      "publish the new pose layout once per membership change");
                check(actors[0]->mesh() == existing_actor && actors[3]->mesh() != existing_actor &&
                      actors[0]->mesh()->vertex_buffer().view().native() == retained_vertices &&
                      actors[3]->mesh()->vertex_buffer().view().native() != retained_vertices,
                      "spawn must preserve the old actor's private GPU slot without sharing its output");
                const auto& offsets = gpu_geometry->data().skinning_vertex_offsets();
                check(offsets.at(actors.at(0)->mesh()->index()) == offsets.at(actors.at(3)->mesh()->index()) &&
                      offsets.at(actors.at(0)->mesh()->index()) != ocarina::InvalidUI32,
                      "the two skeletons must share only their immutable motion inputs");
                check(actors.size() == 4 && sample(-2.f).x == 3.f &&
                      actors[2]->emission() == original_light && pipeline->scene().light_manager().env_light() == sky,
                      "adding a copy must retain the published lights and bind its own mesh");
                publish(added, translated(.5f, 1.25f));
                system.sync_vision_dynamic_scene(runtime);
                const auto third = sample(-1.5f);
                check(third.x == 3.f && std::abs(third.z + 1.25f) < 1.e-4f && sample(-5.f).x == other.x,
                      "a new skeleton must animate alongside a paused character");
                check_emitter("new skeleton");
                members.pop_back();
                sync_topology();
                check(actors.size() == 3 && sample(-1.5f).x < 0 && sample(-1.5f).w == 0 &&
                      actors[2]->emission() == original_light && sample(2.f).x == initial.x,
                      "despawn must preserve the old poses and remove both kinds of hits");
                // Rejoin a paused actor while one surviving pose disappears
                // and another advances before the registry is republished.
                Corona::Ecs::try_get<Corona::GeometryDevice>(moving.geometry)->skinned_mesh_outputs.clear();
                publish(stationary, translated(2.f, 1.f));
                members.push_back(added.actor);
                sync_topology();
                check(sample(0.f).x == initial.x && sample(2.f).w == 0.f &&
                      sample(-4.f).x == other.x && sample(-5.f).w == 0.f && sample(-1.5f).x == 3.f,
                      "a changed layout must distinguish missing, advanced and retained poses");
                members.pop_back();
                publish(moving, translated(2.f, .5f));
                sync_topology();
                check(sample(2.f).x == initial.x && sample(0.f).w == 0.f &&
                      sample(-4.f).x == other.x && sample(-1.5f).w == 0.f,
                      "a fresh pose must replace the temporary bind pose during removal");
                auto changed = std::make_shared<Materials::Overrides>(*emission);
                changed->front().emissive = std::array{8.f, 15.f, 12.f};
                Corona::Ecs::try_get<Corona::OpticsDevice>(rigid.optics)->material_overrides = changed;
                sync_topology();
                check(actors[2]->emission() != original_light, "edited emission must replace the light");
                check_emitter("edited light", 8.f);
                ActorFixture red(model, -8.f), copy(model, -10.f), blue(model, -12.f), matte(model, -14.f);
                for (const auto* actor : {&red, &copy, &blue, &matte}) {
                    auto& handles = Corona::Ecs::try_get<Corona::GeometryDevice>(actor->geometry)->mesh_handles;
                    handles.resize(1);
                    handles.front().materialColor = actor == &red || actor == &copy
                        ? std::array{.8f, .1f, .1f, 1.f} : std::array{.1f, .1f, .8f, 1.f};
                    members.push_back(actor->actor);
                }
                Corona::Ecs::try_get<Corona::OpticsDevice>(matte.optics)->roughness = .9f;
                sync_topology();
                check(actors.size() == 7 && actors[3]->material() == actors[4]->material() &&
                      actors[4]->material() != actors[5]->material() && actors[5]->material() != actors[6]->material(),
                      "repeated meshes must distinguish native color and roughness");
                members.resize(3);
                sync_topology();
                std::cout << "PASS: clipmap actor lifecycle and area-light refresh\n";
                return;
            }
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
                    if (!previous.valid) {
                        check(motion[i].x == 0.f && motion[i].y == 0.f && depth[i] == 0.f, "first hit motion must be zero");
                        continue;
                    }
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
            {
                // A writer can lose the identity check *after* the shared allocation has changed.
                // Withhold publication, then let a new reader attach before the next successful job.
                std::lock_guard lock(hub.skinned_output_mutex);
                request.key = moving.geometry;
                request.output_target = shared_writer;
                const auto retained = Corona::find_geometry(moving.geometry)->begin_skinning_write(id);
                check(retained && retained->at(0) == translated(2.f, .5f), "capture the accepted pose before dispatch");
                const auto rejected = translated(3.f, 0.f);
                check(skin.update(std::span(&request, 1), std::span(&rejected, 1)).at(0).pose_changed,
                      "the rejected pose must actually overwrite storage");
            }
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
            check(second_hit(0.f) && !second_hit(3.f), "a new runtime consumed an unpublished pose");
            pose(2.f, .5f);
            system.sync_vision_dynamic_scene(other_runtime);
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
            check_blended_motion(system, scene, file, options);
        };
        run_fixture();
        Corona::Ecs::destroy(scene);
        Corona::Ecs::destroy(environment);
        Corona::Ecs::destroy(model);
        Corona::Ecs::destroy(rigid_model);
    }
};
} // namespace Corona::Systems

int main(int argc, char** argv) {
    try {
        Corona::Systems::VisionEngineSceneTest::run(argc == 2 ? std::string_view(argv[1]) : std::string_view{});
        std::cout << "PASS: direct shared GPU skinning, BLAS/TLAS and ray queries\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
