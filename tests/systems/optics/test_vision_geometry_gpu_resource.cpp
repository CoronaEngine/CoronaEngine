#include <systems/optics/vision_scene_resource.h>

#include "base/import/parameter_set.h"
#include "base/import/project_desc.h"
#include "base/mgr/geometry.h"
#include "base/mgr/global.h"
#include "base/mgr/image_pool.h"
#include "base/mgr/pipeline.h"
#include "base/mgr/registries.h"
#include "base/mgr/renderer.h"
#include "base/mgr/scene.h"
#include "base/scattering/material.h"
#include "base/illumination/lightsampler.h"
#include "generator/slang/software_trace_config.h"
#include "math/transform.h"

#include <cmath>
#include <concepts>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>


namespace {

[[noreturn]] void fail(std::string_view message) {
    std::cerr << "FAIL: " << message << '\n';
    std::exit(1);
}

void expect(bool condition, std::string_view message) {
    if (!condition) {
        fail(message);
    }
}

void geometry_gpu_resource_is_external_ownership_boundary() {
    static_assert(!std::is_copy_constructible_v<vision::GeometryGpuResource>);
    static_assert(!std::is_copy_assignable_v<vision::GeometryGpuResource>);
    static_assert(!std::is_move_constructible_v<vision::GeometryGpuResource>);
    static_assert(!std::is_move_assignable_v<vision::GeometryGpuResource>);
}

void geometry_requires_explicit_command_stream_for_gpu_updates() {
    static_assert(std::is_same_v<decltype(&vision::Geometry::build_accel),
                                 void (vision::Geometry::*)(vision::Stream&)>);
    static_assert(std::is_same_v<decltype(&vision::Geometry::update_accel),
                                 void (vision::Geometry::*)(vision::Stream&)>);
    static_assert(std::is_same_v<decltype(&vision::Geometry::upload),
                                 void (vision::Geometry::*)(vision::Stream&)>);
    static_assert(std::is_same_v<decltype(&vision::Geometry::upload_bindless_array),
                                 void (vision::Geometry::*)(vision::Stream&)>);
    static_assert(std::is_same_v<decltype(&vision::Pipeline::upload_scene_bindless_array),
                                 void (vision::Pipeline::*)() noexcept>);
}

void scene_tables_accept_explicit_scene_gpu_bindless() {
    static_assert(std::is_same_v<
                  decltype(static_cast<void (vision::MaterialRegistry::*)(
                               vision::GpuBindlessArray&, vision::Device&) noexcept>(
                      &vision::MaterialRegistry::prepare)),
                  void (vision::MaterialRegistry::*)(
                      vision::GpuBindlessArray&, vision::Device&) noexcept>);
    static_assert(!std::is_invocable_v<
                  decltype(static_cast<void (vision::MaterialRegistry::*)(
                               vision::GpuBindlessArray&, vision::Device&) noexcept>(
                      &vision::MaterialRegistry::prepare)),
                  vision::MaterialRegistry*>);
    static_assert(std::is_same_v<
                  decltype(static_cast<void (vision::MediumRegistry::*)(
                               vision::GpuBindlessArray&, vision::Device&) noexcept>(
                      &vision::MediumRegistry::prepare)),
                  void (vision::MediumRegistry::*)(
                      vision::GpuBindlessArray&, vision::Device&) noexcept>);
    static_assert(!std::is_invocable_v<
                  decltype(static_cast<void (vision::MediumRegistry::*)(
                               vision::GpuBindlessArray&, vision::Device&) noexcept>(
                      &vision::MediumRegistry::prepare)),
                  vision::MediumRegistry*>);
    static_assert(std::is_same_v<
                  decltype(static_cast<void (vision::LightSampler::*)(
                               vision::GpuBindlessArray&, vision::Device&) noexcept>(
                      &vision::LightSampler::prepare)),
                  void (vision::LightSampler::*)(
                      vision::GpuBindlessArray&, vision::Device&) noexcept>);
    static_assert(std::is_same_v<
                  decltype(static_cast<void (vision::Renderer::*)(
                               vision::Scene&) noexcept>(
                      &vision::Renderer::prepare_lights)),
                  void (vision::Renderer::*)(vision::Scene&) noexcept>);
    static_assert(!std::is_invocable_v<
                  decltype(static_cast<void (vision::Renderer::*)(
                               vision::Scene&) noexcept>(
                      &vision::Renderer::prepare_lights)),
                  vision::Renderer*>);
}

void spectrum_accepts_scene_material_state() {
    static_assert(std::is_same_v<
                  decltype(&vision::Spectrum::set_scene_has_dispersive_materials),
                  void (vision::Spectrum::*)(bool) noexcept>);
    static_assert(requires(vision::Spectrum& spectrum, const vision::Spectrum& const_spectrum) {
        { spectrum.scene_has_dispersive_materials() } noexcept -> std::same_as<bool>;
        { const_spectrum.scene_has_dispersive_materials() } noexcept -> std::same_as<bool>;
    });
}

void image_pool_accepts_explicit_scene_gpu_bindless() {
    static_assert(std::is_same_v<
                  decltype(static_cast<vision::RegistrableTexture3D (vision::ImagePool::*)(
                               const vision::ShaderNodeDesc&,
                               vision::GpuBindlessArray&,
                               vision::Device&) noexcept>(
                      &vision::ImagePool::load_texture)),
                  vision::RegistrableTexture3D (vision::ImagePool::*)(
                      const vision::ShaderNodeDesc&,
                      vision::GpuBindlessArray&,
                      vision::Device&) noexcept>);
    static_assert(!std::is_invocable_v<
                  decltype(static_cast<vision::RegistrableTexture3D (vision::ImagePool::*)(
                               const vision::ShaderNodeDesc&,
                               vision::GpuBindlessArray&,
                               vision::Device&) noexcept>(
                      &vision::ImagePool::load_texture)),
                  vision::ImagePool*,
                  const vision::ShaderNodeDesc&>);
    static_assert(std::is_same_v<
                  decltype(static_cast<vision::RegistrableTexture3D& (vision::ImagePool::*)(
                               const vision::ShaderNodeDesc&,
                               vision::GpuBindlessArray&,
                               vision::Device&) noexcept>(
                      &vision::ImagePool::obtain_texture)),
                  vision::RegistrableTexture3D& (vision::ImagePool::*)(
                      const vision::ShaderNodeDesc&,
                      vision::GpuBindlessArray&,
                      vision::Device&) noexcept>);
    static_assert(!std::is_invocable_v<
                  decltype(static_cast<vision::RegistrableTexture3D& (vision::ImagePool::*)(
                               const vision::ShaderNodeDesc&,
                               vision::GpuBindlessArray&,
                               vision::Device&) noexcept>(
                      &vision::ImagePool::obtain_texture)),
                  vision::ImagePool*,
                  const vision::ShaderNodeDesc&>);
    static_assert(std::is_same_v<
                  decltype(static_cast<void (vision::ImagePool::*)(
                               vision::Stream&) noexcept>(
                      &vision::ImagePool::prepare)),
                  void (vision::ImagePool::*)(vision::Stream&) noexcept>);
    static_assert(!std::is_invocable_v<decltype(&vision::ImagePool::prepare),
                                       vision::ImagePool*>);
}

void material_lut_can_detect_the_active_bindless_owner() {
    static_assert(std::is_invocable_r_v<
                  vision::GpuBindlessArray*,
                  decltype(&vision::RegistrableTexture3D::bindless_array),
                  const vision::RegistrableTexture3D*>);
}


void scene_gpu_context_routes_material_lut_to_scene_bindless() {
    try {
        auto device = ocarina::Device{};
        vision::Global::instance().set_device(&device);

        auto first_scene_bindless = device.create_bindless_array();
        auto second_scene_bindless = device.create_bindless_array();
        const auto lut_name = std::string{"phase4_scene_context_lut"};
        const auto texel = vision::make_float4(1.f, 0.f, 0.f, 1.f);

        {
            vision::Global::SceneGpuContextScope scope{first_scene_bindless, device};
            expect(vision::Global::instance().scene_bindless_array() == &first_scene_bindless,
                   "scene GPU context should expose the active scene bindless");
            expect(vision::Global::instance().scene_device() == &device,
                   "scene GPU context should expose the active scene device");
            vision::MaterialLut::instance().load_lut(
                lut_name,
                vision::make_uint3(1u),
                vision::PixelStorage::FLOAT4,
                &texel);
            expect(&vision::MaterialLut::instance().bindless_array(lut_name) ==
                       &first_scene_bindless,
                   "MaterialLut loaded during first scene prepare should bind to first scene bindless");
        }

        {
            vision::Global::SceneGpuContextScope scope{second_scene_bindless, device};
            vision::MaterialLut::instance().load_lut(
                lut_name,
                vision::make_uint3(1u),
                vision::PixelStorage::FLOAT4,
                &texel);
            expect(&vision::MaterialLut::instance().bindless_array(lut_name) ==
                       &second_scene_bindless,
                   "same MaterialLut name should bind independently per scene bindless");
        }

        expect(vision::Global::instance().scene_bindless_array() == nullptr,
               "scene GPU context should restore after scope exit");
        vision::MaterialLut::instance().unload_lut(lut_name);
    } catch (const std::exception& e) {
        std::cout << "SKIP: Vulkan-backed scene GPU context integration unavailable: "
                  << e.what() << '\n';
    } catch (...) {
        std::cout << "SKIP: Vulkan-backed scene GPU context integration unavailable\n";
    }
}

void geometry_defaults_to_unbound_gpu_resource() {
    vision::Geometry geometry;
    expect(!geometry.has_gpu_resource(),
           "default Geometry should not allocate scene GPU resources by itself");
    expect(geometry.data() == nullptr,
           "default Geometry data should be absent until a GPU resource is bound");
    expect(!geometry.process_mediums(),
           "default Geometry should not read medium state from a global pipeline");
}

void geometry_medium_state_is_scene_owned() {
    vision::Geometry geometry;
    geometry.set_process_mediums(true);

    expect(geometry.process_mediums(),
           "Geometry medium state should be supplied by the owning scene");
}

void geometry_binds_external_scene_gpu_resource() {
    vision::Geometry geometry;
    auto* fake_gpu_resource =
        reinterpret_cast<vision::GeometryGpuResource*>(0x3000);
    std::shared_ptr<vision::GeometryGpuResource> shared_gpu_resource(
        fake_gpu_resource,
        [](vision::GeometryGpuResource*) {});

    geometry.bind_gpu_resource(shared_gpu_resource);

    expect(geometry.has_gpu_resource(),
           "Geometry should report a bound external scene GPU resource");
    expect(geometry.gpu_resource() == shared_gpu_resource,
           "Geometry should keep the exact shared scene GPU resource object");
}

void multiple_geometry_views_share_one_scene_gpu_resource() {
    auto* fake_gpu_resource =
        reinterpret_cast<vision::GeometryGpuResource*>(0x4000);
    std::shared_ptr<vision::GeometryGpuResource> shared_gpu_resource(
        fake_gpu_resource,
        [](vision::GeometryGpuResource*) {});

    vision::Geometry second_geometry_view;
    vision::Geometry ssat_geometry_view;
    second_geometry_view.bind_gpu_resource(shared_gpu_resource);
    ssat_geometry_view.bind_gpu_resource(shared_gpu_resource);

    expect(second_geometry_view.gpu_resource() == ssat_geometry_view.gpu_resource(),
           "different pipeline geometry views should reference the same scene GPU resource");
    expect(shared_gpu_resource.use_count() == 3,
           "shared scene GPU resource should be held once by each geometry view and once by the owner");
}

void shape_instance_mesh_constructor_is_cpu_only() {
    vision::Mesh mesh;
    vision::ShapeInstance instance(std::move(mesh));

    expect(instance.mesh() != nullptr,
           "ShapeInstance should keep a CPU mesh before scene GPU registration");
    expect(instance.handle().mesh_id == vision::InvalidUI32,
           "ShapeInstance(Mesh) should not register a mesh id during construction");
}

void scene_views_share_logical_scene_containers() {
    auto shared_scene = std::make_shared<vision::SceneData>();
    vision::Scene second_scene_view{shared_scene};
    vision::Scene ssat_scene_view{shared_scene};

    second_scene_view.groups().push_back({});
    second_scene_view.instances().push_back({});

    expect(second_scene_view.shared_data_identity() == ssat_scene_view.shared_data_identity(),
           "Scene views should share one logical SceneData identity");
    expect(ssat_scene_view.groups().size() == 1u,
           "groups should be shared logical scene state across Scene views");
    expect(ssat_scene_view.instances().size() == 1u,
           "instances should be shared logical scene state across Scene views");
    expect(&second_scene_view.image_pool() == &ssat_scene_view.image_pool(),
           "image textures should be shared scene state across Scene views");
    expect(&second_scene_view.material_registry() == &ssat_scene_view.material_registry(),
           "material registry should be shared scene state across Scene views");
    expect(&second_scene_view.medium_registry() == &ssat_scene_view.medium_registry(),
           "medium registry should be shared scene state across Scene views");
}

void independent_scene_data_owns_independent_scene_registries() {
    auto first_scene = std::make_shared<vision::SceneData>();
    auto second_scene = std::make_shared<vision::SceneData>();
    vision::Scene first_view{first_scene};
    vision::Scene second_view{second_scene};

    expect(&first_view.material_registry() != &second_view.material_registry(),
           "different logical scenes should not share material registries");
    expect(&first_view.medium_registry() != &second_view.medium_registry(),
           "different logical scenes should not share medium registries");
    expect(&first_view.material_registry() != &vision::MaterialRegistry::instance(),
           "scene-owned material registry should not alias the legacy singleton");
    expect(&first_view.medium_registry() != &vision::MediumRegistry::instance(),
           "scene-owned medium registry should not alias the legacy singleton");
}

vision::ProjectDesc make_empty_project_desc() {
    const vision::ParameterSet empty_ps{vision::DataWrap::object()};
    vision::ProjectDesc project_desc;
    project_desc.pipeline_desc.init(empty_ps);
    project_desc.renderer_desc.sampler_desc.init(empty_ps);
    project_desc.renderer_desc.spectrum_desc.init(empty_ps);
    project_desc.renderer_desc.light_sampler_desc.init(empty_ps);
    project_desc.renderer_desc.integrator_desc.init(empty_ps);
    project_desc.renderer_desc.render_setting.init(empty_ps);
    project_desc.scene_desc.sensor_desc.init(empty_ps);
    project_desc.output_desc.init(empty_ps);
    return project_desc;
}

#include "test_world_bounds_gpu.h"

void trace_updates_rebind_the_compiled_scene(bool require_grid) {
    using namespace ocarina;
    Device* device{};
    try {
        device = &world_bounds_test_device();
    } catch (const std::exception& e) {
        std::cout << "SKIP: Horizon device unavailable: " << e.what() << '\n';
        return;
    }
    const auto caps = trace_capabilities(device->capabilities());
    if (!caps.ray_query && !caps.ray_tracing_pipeline && !caps.software) {
        std::cout << "SKIP: device has no supported trace mode\n";
        return;
    }
    const bool clipmap = caps.software && ocarina::detail::software_clipmap_enabled();
    if (require_grid) expect(clipmap, "the software grid test must exercise the clipmap backend");

    vision::Geometry geometry;
    geometry.init(*device);
    auto stream = device->create_stream();
    const auto vertex = [](float x, float y) {
        return Vertex{make_float3(x, y, 0.f), make_float3(0.f, 0.f, 1.f), make_float2(0.f)};
    };
    auto mesh = geometry.data()->register_mesh(vision::Mesh{
        {vertex(-1.f, -1.f), vertex(1.f, -1.f), vertex(0.f, 1.f)}, {Triangle{0, 1, 2}}, true});
    geometry.data()->tidy_up_meshes();
    vector<SP<vision::ShapeInstance>> instances;
    for (float x : {0.f, 4.f}) {
        auto instance = std::make_shared<vision::ShapeInstance>(mesh);
        instance->fill_mesh_id();
        instance->set_o2w(transform::translation<H>(x, 0.f, 0.f));
        instances.push_back(std::move(instance));
    }
    geometry.update_instances(instances);
    auto& data = *geometry.data();
    auto& table = data.bindless_array();
    const auto initial_layout = data.instance_layout_revision();
    geometry.reset_device_buffer();
    expect(data.instance_layout_revision() != initial_layout,
           "replacing instance storage must invalidate the motion layout");
    const auto layout = data.instance_layout_revision();
    geometry.upload(stream);
    geometry.build_accel(stream);
    const auto uploaded = data.instance_upload_revision();
    const auto visibility = geometry.gpu_resource()->visibility_revision();
    geometry.update_dynamic_geometry(stream, {}, false);
    expect(uploaded != 0 && data.instance_upload_revision() == uploaded &&
               geometry.gpu_resource()->visibility_revision() == visibility,
           "a static tick must leave both motion revisions unchanged");
    // Lighting can republish instance handles without rebuilding the TLAS.
    data.upload_instances(stream);
    stream << synchronize() << commit();
    expect(data.instance_upload_revision() != uploaded &&
               geometry.gpu_resource()->visibility_revision() == visibility,
           "a handle-only upload must be visible to motion history independently of the TLAS");

    Kernel kernel = [&](Float x, BufferVar<TriangleHit> output) {
        const auto ray = make_ray(make_float3(x, 0.f, 5.f), make_float3(0.f, 0.f, -1.f));
        output.write(0u, geometry.trace_closest(ray));
    };
    const auto shader = device->compile(kernel, "vision-trace-updates");
    auto output = device->create_buffer<TriangleHit>(1);
    const auto trace = [&](float x) {
        TriangleHit hit{};
        stream << shader(x, output).dispatch(1u) << output.download(&hit) << synchronize() << commit();
        return hit.inst_id;
    };
    expect(trace(0.f) == 0u && trace(4.f) == 1u && trace(8.f) == InvalidUI32,
           "shared mesh traversal must return the instance table index");
    const auto old_pose = data.instance_upload_revision();
    instances[0]->set_o2w(transform::translation<H>(8.f, 0.f, 0.f));
    geometry.update_instances(instances);
    geometry.update_dynamic_geometry(stream, {}, true);
    expect(data.instance_layout_revision() == layout && data.instance_upload_revision() != old_pose,
           "an in-place transform upload must refresh the snapshot without invalidating the prior pose");
    expect(trace(0.f) == InvalidUI32 && trace(8.f) == 0u,
           "the original kernel must see a refitted TLAS");

    // Keep the host mesh in bind pose. Both trace modes must consume the
    // changed GPU stream that the skinning bridge would publish.
    auto moved = mesh->vertices();
    for (auto& v : moved) v.pos[0] += 1.25f;
    const auto pose = data.instance_upload_revision();
    const auto before_deform = geometry.gpu_resource()->visibility_revision();
    stream << mesh->upload_vertices(moved);
    geometry.update_dynamic_geometry(stream, {true}, false);
    expect(data.instance_upload_revision() == pose &&
               geometry.gpu_resource()->visibility_revision() != before_deform,
           "mesh deformation must remain visible without an instance upload");
    expect(trace(8.f) == InvalidUI32 && trace(9.25f) == 0u && trace(5.25f) == 1u,
           "the original kernel must see deformed vertices in both instances");

    Box3f bounds;
    for (const auto& v : moved) bounds.extend(v.position());
    mesh->set_deformed_bounds(bounds);
    const auto rebuild = [&] {
        geometry.upload(stream);
        geometry.build_accel(stream);
    };
    rebuild();
    expect(trace(8.f) == InvalidUI32 && trace(9.25f) == 0u,
           "a full rebuild must preserve the GPU deformation");
    stream << mesh->upload_vertices(mesh->vertices());
    geometry.update_dynamic_geometry(stream, {true}, false);
    mesh->set_deformed_bounds({});
    expect(trace(8.f) == 0u && trace(9.25f) == InvalidUI32,
           "restoring the bind pose must replace the deformed BLAS");

    if (clipmap) {
        // Alternate stationary and deformable slots. At x=4 the actor is in
        // front, at x=8 the stationary surface is closer to the camera.
        // Keep this mixed scene above the small-scene grid cutoff. The
        // extra faces are remote from all test rays and share no edges.
        std::vector<Vertex> wall_vertices{vertex(-1.f, -1.f), vertex(1.f, -1.f), vertex(0.f, 1.f)};
        std::vector<Triangle> wall_faces{Triangle{0, 1, 2}};
        for (uint j = 0; j < 16; ++j) {
            const uint first = uint(wall_vertices.size());
            const float x = 20.f + float(j);
            wall_vertices.insert(wall_vertices.end(), {vertex(x, 2.f), vertex(x + .5f, 2.f), vertex(x, 2.5f)});
            wall_faces.emplace_back(first, first + 1, first + 2);
        }
        auto wall = data.register_mesh(vision::Mesh{std::move(wall_vertices), std::move(wall_faces)});
        data.tidy_up_meshes();
        auto surface = [&](float x, float z) {
            auto inst = std::make_shared<vision::ShapeInstance>(wall);
            inst->fill_mesh_id();
            inst->set_o2w(transform::translation<H>(x, 0.f, z));
            return inst;
        };
        auto emitter = surface(-2.f, 1.f);
        emitter->update_light_id(0u);
        instances = {instances[0], surface(4.f, -1.f), instances[1], surface(8.f, 1.f), emitter, surface(14.f, 0.f)};
        geometry.update_instances(instances);
        geometry.reset_device_buffer();
        rebuild();
        expect(trace(4.f) == 2u && trace(8.f) == 3u,
               "hybrid closest-hit must compare static and dynamic distances in the original slots");
        TriangleHit light{};
        stream << shader(-2.f, output).dispatch(1u) << output.download(&light) << synchronize() << commit();
        expect(light.inst_id == 4u && std::abs(light.bary.x - .25f) < 1e-5f &&
                   std::abs(light.bary.y - .25f) < 1e-5f,
               "an area light sharing a static mesh must retain its exact projected point");

        auto old_pose_trace = shader(4.f, output).dispatch(1u);
        stream << mesh->upload_vertices(moved);
        geometry.update_dynamic_geometry(stream, {true, false}, false);
        TriangleHit old_actor{};
        stream << std::move(old_pose_trace) << output.download(&old_actor) << synchronize() << commit();
        expect(old_actor.inst_id == 2u && old_actor.prim_id == 0u &&
                   std::abs(old_actor.bary.x - .25f) < 1e-5f && std::abs(old_actor.bary.y - .25f) < 1e-5f,
               "a recorded trace must retain the actor's previous pose and original vertex weights");
        expect(trace(4.f) == 1u && trace(5.25f) == 2u && trace(9.25f) == 0u,
               "moving a shared actor must expose the static surface and update both instances");

        // Promote one rigid instance without moving the other shared copy.
        auto old_background = shader(4.f, output).dispatch(1u);
        instances[1]->set_o2w(transform::translation<H>(-4.f, 0.f, -1.f));
        geometry.update_instances(instances);
        geometry.update_dynamic_geometry(stream, {}, true);
        expect(trace(4.f) == InvalidUI32 && trace(-4.f) == 1u && trace(8.f) == 3u,
               "a moving rigid instance must leave the background without renumbering its neighbor");
        TriangleHit wall_before_move{};
        stream << std::move(old_background) << output.download(&wall_before_move) << synchronize() << commit();
        expect(wall_before_move.inst_id == 1u,
               "detaching a static instance must leave its recorded clipmap version intact");
        instances[1]->set_o2w(transform::translation<H>(4.f, 0.f, -1.f));
        geometry.update_instances(instances);
        geometry.update_dynamic_geometry(stream, {}, true);
        TriangleHit returned{};
        stream << shader(4.f, output).dispatch(1u) << output.download(&returned) << synchronize() << commit();
        expect(returned.inst_id == wall_before_move.inst_id && returned.prim_id == wall_before_move.prim_id &&
                   all(returned.bary == wall_before_move.bary) && trace(-4.f) == InvalidUI32,
               "returning to the baked transform must recover the original surface record");
        instances[0]->set_visible(false);
        instances[2]->set_visible(false);
        instances[1]->set_o2w(transform::translation<H>(-6.f, 0.f, -1.f));
        instances[5]->set_o2w(transform::translation<H>(16.f, 0.f, 0.f));
        geometry.update_instances(instances);
        geometry.update_dynamic_geometry(stream, {}, true);
        expect(trace(5.25f) == InvalidUI32 && trace(-4.f) == InvalidUI32 && trace(-6.f) == 1u,
               "hidden actors and stale rigid transforms must leave no ghost hits");
        expect(trace(4.f) == InvalidUI32 && trace(14.f) == InvalidUI32 && trace(16.f) == 5u && trace(8.f) == 3u,
               "a second promotion must retain the first hole and leave stationary geometry intact");
        stream << mesh->upload_vertices(mesh->vertices());
        geometry.update_dynamic_geometry(stream, {true, false}, false);
        instances[2]->set_visible(true);
        geometry.update_instances(instances);
        geometry.update_dynamic_geometry(stream, {}, true);
        expect(trace(4.f) == 2u && trace(5.25f) == InvalidUI32,
               "revealing an actor must pick up a pose uploaded while all instances were hidden");
        auto before_insert = shader(8.f, output).dispatch(1u);
        instances.insert(instances.begin(), surface(12.f, 0.f));
        geometry.update_instances(instances);
        geometry.reset_device_buffer();
        rebuild();
        expect(trace(12.f) == 0u && trace(8.f) == 4u && trace(4.f) == 3u && trace(-6.f) == 2u,
               "insertion before the background must remap surviving, dynamic and newly added instances");
        TriangleHit prior_slot{};
        stream << std::move(before_insert) << output.download(&prior_slot) << synchronize() << commit();
        expect(prior_slot.inst_id == 3u, "a recorded dispatch must keep the previous instance table");
        instances.erase(instances.begin());
        geometry.update_instances(instances);
        geometry.reset_device_buffer();
        rebuild();
        expect(trace(12.f) == InvalidUI32 && trace(8.f) == 3u && trace(4.f) == 2u,
               "removing the overlay must restore original slots without leaving an occluder");
        // The wall was away from its baked transform during both registry
        // changes. On return it must use the original sparse surface again.
        instances[2]->set_visible(false);
        instances[1]->set_o2w(transform::translation<H>(4.f, 0.f, -1.f));
        instances[5]->set_o2w(transform::translation<H>(14.f, 0.f, 0.f));
        geometry.update_instances(instances);
        geometry.update_dynamic_geometry(stream, {}, true);
        stream << shader(4.f, output).dispatch(1u) << output.download(&returned) << synchronize() << commit();
        expect(returned.inst_id == wall_before_move.inst_id && returned.prim_id == wall_before_move.prim_id &&
                   all(returned.bary == wall_before_move.bary) && trace(-6.f) == InvalidUI32 && trace(16.f) == InvalidUI32,
               "a refit after reorder must reattach both displaced walls");
        instances[2]->set_visible(true);
        auto twin = data.register_mesh(vision::Mesh{mesh->vertices(), mesh->triangles(), true});
        data.tidy_up_meshes();
        auto actor = std::make_shared<vision::ShapeInstance>(twin);
        actor->fill_mesh_id();
        actor->set_o2w(transform::translation<H>(-10.f, 0.f, 0.f));
        instances.push_back(actor);
        geometry.update_instances(instances);
        geometry.reset_device_buffer();
        rebuild();
        expect(trace(-10.f) == 6u && trace(4.f) == 2u,
               "identical bind poses must retain distinct instance IDs");
        vector<bool> changed(data.mesh_handles().host_buffer().size());
        changed[twin->index()] = true;
        stream << twin->upload_vertices(moved);
        geometry.update_dynamic_geometry(stream, changed, false);
        expect(trace(-10.f) == InvalidUI32 && trace(-8.75f) == 6u &&
                   trace(4.f) == 2u && trace(5.25f) == InvalidUI32,
               "changing one of two identical bind poses must split their snapshots");
        instances.clear();
    }

    // Republish slot zero without clearing the previous acceleration structure.
    const auto publish_instance = [&](float translation) {
        data.tidy_up_meshes();
        auto instance = std::make_shared<vision::ShapeInstance>(mesh);
        instance->fill_mesh_id();
        instance->set_o2w(transform::translation<H>(translation, 0.f, 0.f));
        geometry.update_instances({instance});
        geometry.reset_device_buffer();
        rebuild();
    };
    const auto publish_static = [&](float x, float translation) {
        data.clear_meshes();
        mesh = data.register_mesh(vision::Mesh{
            {vertex(x - 1.f, -1.f), vertex(x + 1.f, -1.f), vertex(x, 1.f),
             vertex(5.f, -1.f), vertex(7.f, -1.f), vertex(6.f, 1.f)}, {Triangle{0, 1, 2}}});
        publish_instance(translation);
    };
    publish_static(0.f, 0.f);
    expect(trace(0.f) == 0u, "the static mesh must replace the deformed scene");
    publish_static(0.f, 1.f);
    expect(trace(0.f) == InvalidUI32 && trace(1.f) == 0u,
           "reusing identical geometry must still apply the new instance transform");
    publish_static(2.f, 0.f);
    expect(trace(1.f) == InvalidUI32 && trace(2.f) == 0u,
           "the same mesh slot with different geometry must replace the BLAS");

    // Keep the same object, sizes and GPU buffers after caching the content hash.
    const auto initial_hash = mesh->hash();
    expect(data.get_mesh(initial_hash) == mesh, "the initial mesh hash must identify this slot");
    const auto upload_and_refit = [&] {
        geometry.upload(stream);
        geometry.update_accel(stream);
    };
    if (clipmap) {
        // Pipeline::update_geometry can upload a new mesh with an unchanged
        // instance table. Exercise both the background and a promoted grid.
        mesh->triangles()[0] = Triangle{3, 4, 5};
        upload_and_refit();
        expect(trace(2.f) == InvalidUI32 && trace(6.f) == 0u,
               "a changed upload must invalidate stationary geometry on refit");
        mesh->triangles()[0] = Triangle{0, 1, 2};
        upload_and_refit();
        expect(trace(2.f) == 0u && trace(6.f) == InvalidUI32,
               "a second changed upload must invalidate the promoted grid");
    }
    for (auto& v : mesh->vertices()) v.pos[0] += 1.f;
    rebuild();
    expect(trace(2.f) == InvalidUI32 && trace(3.f) == 0u,
           "an in-place vertex edit must invalidate static BLAS reuse");
    mesh->triangles()[0] = Triangle{3, 4, 5};
    rebuild();
    expect(trace(3.f) == InvalidUI32 && trace(7.f) == 0u,
           "an index-only edit must invalidate static BLAS reuse");

    // A dirty update must discard the prior static key even if a subsequent
    // full upload restores the exact original indices.
    mesh->triangles()[0] = Triangle{0, 1, 2};
    stream << mesh->upload_triangles(mesh->triangles());
    geometry.update_dynamic_geometry(stream, {true}, false);
    expect(trace(3.f) == 0u && trace(7.f) == InvalidUI32, "dirty mesh updates must replace the BLAS");
    mesh->triangles()[0] = Triangle{3, 4, 5};
    if (clipmap) {
        upload_and_refit();
        expect(trace(3.f) == InvalidUI32 && trace(7.f) == 0u,
               "restoring a pre-dirty upload key must invalidate the dirty grid on refit");
    }
    rebuild();
    expect(trace(3.f) == InvalidUI32 && trace(7.f) == 0u,
           "a full build after a dirty update must not hit the previous static key");

    // An explicit write can change just the index buffer without changing
    // either the CPU mesh or its cached registry key.
    auto alternate = mesh->triangles();
    alternate[0] = Triangle{0, 1, 2};
    mesh->upload_triangles_immediately(alternate);
    if (!device->software_trace() || clipmap) {
        geometry.build_accel(stream);
        expect(trace(3.f) == 0u && trace(7.f) == InvalidUI32,
               "an independently uploaded index buffer must not reuse the old static BLAS");
    }
    rebuild();
    auto restored = alternate;
    std::as_const(*mesh).triangle_buffer().download_immediately(restored.data());
    expect(restored[0].i == 3 && restored[0].j == 4 && restored[0].k == 5,
           "a direct buffer write must invalidate the static upload fingerprint");
    expect(trace(7.f) == 0u && trace(3.f) == InvalidUI32,
           "restoring the CPU indices must restore the original BLAS");
    mesh->triangle_buffer().upload_immediately(alternate.data());
    rebuild();
    std::as_const(*mesh).triangle_buffer().download_immediately(restored.data());
    expect(restored[0].i == 3 && restored[0].j == 4 && restored[0].k == 5,
           "a writable view must invalidate the previous upload");

    // Invalidate the registry hash only after detaching from the old key.
    expect(data.get_mesh(initial_hash) == mesh, "BLAS refresh must not rekey the mesh registry");
    data.clear_meshes();
    mesh->reset_hash();
    expect(mesh->hash() != initial_hash, "the refreshed mesh hash must reflect edited geometry");
    expect(data.register_mesh(mesh) == mesh && data.get_mesh(mesh->hash()) == mesh,
           "a detached edited mesh must register under its new hash");
    publish_instance(0.f);
    expect(trace(7.f) == 0u && trace(3.f) == InvalidUI32,
           "re-registering the edited geometry must preserve current hits");

    // Two full static BLAS batches and a partial tail must feed the same TLAS.
    std::vector<uint> order;
    for (uint i = 0; i < 129; ++i) order.push_back(i);
    const auto publish_triangles = [&] {
        data.clear_meshes();
        instances.clear();
        for (uint i : order) {
            const float x = 4.f * i;
            auto triangle = data.register_mesh(vision::Mesh{
                {vertex(x - 1.f, -1.f), vertex(x + 1.f, -1.f), vertex(x, 1.f)}, {Triangle{0, 1, 2}}});
            instances.push_back(std::make_shared<vision::ShapeInstance>(triangle));
        }
        data.tidy_up_meshes();
        for (const auto& instance : instances) {
            instance->fill_mesh_id();
            instance->set_o2w(transform::translation<H>(0.f, 0.f, 0.f));
        }
        geometry.update_instances(instances);
        geometry.reset_device_buffer();
        rebuild();
        data.for_each_mesh([&](vision::Mesh* m, uint i) {
            const auto& handle = data.mesh_handles().host_buffer()[i];
            expect(table.buffer_view<Vertex>(handle.vertex_buffer).native() == m->vertex_buffer().native() &&
                       table.buffer_view<Triangle>(handle.triangle_buffer).native() == m->triangle_buffer().native(),
                   "reused slots must reference the current mesh's shading buffers");
        });
    };
    publish_triangles();
    for (uint i : {0u, 63u, 64u, 127u, 128u}) {
        expect(trace(4.f * i) == i, "static BLAS batches must preserve instance indices across submissions");
    }
    const auto previous_slots = table.buffer_num();
    order.insert(order.begin(), 129u);
    publish_triangles();
    const auto max_slots = table.buffer_num();
    expect(max_slots <= previous_slots + 2, "one additional mesh needs at most two new buffer slots");
    expect(trace(4.f * 129) == 0u && trace(0.f) == 1u && trace(4.f * 128) == 129u,
           "inserting at the front must rebind every shifted mesh to its new instance");
    order.erase(order.begin() + 64);
    publish_triangles();
    expect(table.buffer_num() == max_slots, "deletion must preserve the captured table extent");
    expect(trace(4.f * 63) == InvalidUI32 && trace(4.f * 62) == 63u && trace(4.f * 64) == 64u,
           "removing a mesh must drop its hit and preserve both neighbors");
    auto pending = shader(4.f * 64, output).dispatch(1u);
    order[64] = 130u;
    publish_triangles();
    TriangleHit old_hit{};
    stream << std::move(pending) << output.download(&old_hit) << synchronize() << commit();
    expect(old_hit.inst_id == 64u, "a recorded dispatch must retain the TLAS before mesh replacement");
    expect(trace(4.f * 64) == InvalidUI32 && trace(4.f * 130) == 64u && trace(4.f * 65) == 65u,
           "replacing a single mesh must update its hit without disturbing adjacent meshes");
    expect(table.buffer_num() == max_slots, "replacement must reuse released mesh slots");
    if (!device->software_trace() || clipmap) {
        instances[0]->set_visible(false);
        geometry.update_instances(instances);
        geometry.update_dynamic_geometry(stream, {}, true);
        expect(trace(4.f * 129) == InvalidUI32 && trace(0.f) == 1u,
               "masked instances must not contribute hits or renumber adjacent instances");
        instances[0]->set_visible(true);
        geometry.update_instances(instances);
        geometry.update_dynamic_geometry(stream, {}, true);
        expect(trace(4.f * 129) == 0u, "restoring visibility must preserve the instance index");
    }
    for (uint i = 131; i <= 162; ++i) order.push_back(i);
    publish_triangles();
    expect(trace(4.f * 162) == 160u && trace(4.f * 130) == 64u,
           "growing the TLAS must preserve existing hits and expose its last new instance");
    order.resize(129);
    publish_triangles();
    expect(trace(4.f * 162) == InvalidUI32 && trace(4.f * 128) == 128u,
           "removed slots must not keep hits from a previous larger scene");
    const auto handles = data.mesh_handles().host_buffer();
    instances.clear();
    data.clear_meshes();
    for (const auto& handle : handles) {
        expect(!table.byte_buffer_view(handle.vertex_buffer).size_in_byte() &&
                   !table.byte_buffer_view(handle.triangle_buffer).size_in_byte(),
               "clearing the registry must release unused vertex and index buffers");
    }
}

void two_scene_views_bind_one_real_scene_gpu_resource() {
    try {
        auto device = ocarina::Device{};
        vision::Global::instance().set_device(&device);

        auto shared_gpu_resource =
            std::make_shared<vision::GeometryGpuResource>(device);
        vision::Scene second_scene_view;
        vision::Scene ssat_scene_view;

        second_scene_view.bind_geometry_gpu_resource(shared_gpu_resource);
        ssat_scene_view.bind_geometry_gpu_resource(shared_gpu_resource);

        expect(second_scene_view.geometry().gpu_resource() == shared_gpu_resource,
               "first Scene view should bind the shared scene GPU resource");
        expect(ssat_scene_view.geometry().gpu_resource() == shared_gpu_resource,
               "second Scene view should bind the same shared scene GPU resource");
        expect(second_scene_view.geometry().data() == ssat_scene_view.geometry().data(),
               "Scene geometry views should expose one shared GeometryData");
        expect(&second_scene_view.geometry().bindless_array() ==
                   &ssat_scene_view.geometry().bindless_array(),
               "Scene geometry views should expose one shared scene bindless array");
        expect(&second_scene_view.geometry().accel() ==
                   &ssat_scene_view.geometry().accel(),
               "Scene geometry views should expose one shared acceleration structure");
    } catch (const std::exception& e) {
        std::cout << "SKIP: Vulkan-backed GeometryGpuResource integration unavailable: "
                  << e.what() << '\n';
    } catch (...) {
        std::cout << "SKIP: Vulkan-backed GeometryGpuResource integration unavailable\n";
    }
}

void two_pipelines_consume_one_shared_logical_scene() {
    try {
        auto device = ocarina::Device{};
        vision::Global::instance().set_device(&device);

        Corona::Systems::Vision::VisionSceneResource scene_resource;
        auto shared_scene = scene_resource.ensure_logical_scene(
            [] { return std::make_shared<vision::SceneData>(); });
        auto project_desc = make_empty_project_desc();

        auto first = vision::Node::create_shared<vision::Pipeline>(
            project_desc.pipeline_desc);
        auto second = vision::Node::create_shared<vision::Pipeline>(
            project_desc.pipeline_desc);
        expect(first != nullptr && second != nullptr,
               "test should create two Vision pipelines");

        first->bind_shared_scene_data(shared_scene);
        second->bind_shared_scene_data(shared_scene);

        expect(first->shared_scene_data() == shared_scene,
               "first Pipeline should consume the VisionSceneResource logical scene");
        expect(second->shared_scene_data() == shared_scene,
               "second Pipeline should consume the same logical scene");
        expect(first->scene().shared_data_identity() ==
                   second->scene().shared_data_identity(),
               "two pipelines should expose one shared logical SceneData identity");
        expect(&first->scene().groups() == &second->scene().groups(),
               "groups should be shared logical scene data");
        expect(&first->scene().instances() == &second->scene().instances(),
               "instances should be shared logical scene data");
        expect(&first->image_pool() == &second->image_pool(),
               "two pipelines should expose one shared scene-owned image pool");
        expect(first->scene().shared_data_identity() == scene_resource.logical_scene_identity(),
               "pipeline Scene views should point at the VisionSceneResource logical scene");
    } catch (const std::exception& e) {
        std::cout << "SKIP: Vulkan-backed Pipeline shared-scene integration unavailable: "
                  << e.what() << '\n';
    } catch (...) {
        std::cout << "SKIP: Vulkan-backed Pipeline shared-scene integration unavailable\n";
    }
}

}  // namespace

int main(int argc, char** argv) {
    const bool trace_only = argc == 2 && std::string_view{argv[1]} == "--trace-updates";
    trace_updates_rebind_the_compiled_scene(trace_only);
    if (trace_only) return 0;
    if (argc == 2 && std::string_view{argv[1]} == "--world-bounds-gpu") {
        uniform_light_layout_regression();
        world_bounds_gpu_regressions();
        world_bounds_multiview_area_regression();
        return 0;
    }
    geometry_gpu_resource_is_external_ownership_boundary();
    geometry_requires_explicit_command_stream_for_gpu_updates();
    scene_tables_accept_explicit_scene_gpu_bindless();
    spectrum_accepts_scene_material_state();
    image_pool_accepts_explicit_scene_gpu_bindless();
    material_lut_can_detect_the_active_bindless_owner();
    scene_gpu_context_routes_material_lut_to_scene_bindless();
    geometry_defaults_to_unbound_gpu_resource();
    geometry_medium_state_is_scene_owned();
    geometry_binds_external_scene_gpu_resource();
    multiple_geometry_views_share_one_scene_gpu_resource();
    shape_instance_mesh_constructor_is_cpu_only();
    scene_views_share_logical_scene_containers();
    independent_scene_data_owns_independent_scene_registries();
    two_scene_views_bind_one_real_scene_gpu_resource();
    two_pipelines_consume_one_shared_logical_scene();
    return 0;
}
