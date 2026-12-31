#pragma once

// Exercise production geometry/light refresh with a deterministic Vulkan consumer.
// The probe replaces only the image integrator's compilation, not the scene,
// light sampler, encoded buffers, bindless tables, or geometry update paths.
class WorldBoundsProbePipeline final : public vision::Pipeline {
    std::unordered_map<const vision::Renderer*, vision::Shader<void(vision::Buffer<vision::float4>)>> probes_;
public:
    explicit WorldBoundsProbePipeline(const vision::PipelineDesc& desc) : Pipeline(desc) {}
    vision::string_view impl_type() const noexcept override { return "WorldBoundsProbePipeline"; }
    vision::string_view category() const noexcept override { return "pipeline"; }
    void render(double) noexcept override {}
    unsigned compilations{};
    void compile() noexcept override {
        using namespace vision;
        activate_global_context();
        Global::SceneGpuContextScope scope{scene().geometry().bindless_array(), device()};
        Kernel kernel = [&](BufferVar<float4> output) {
            auto& sampler = renderer().light_sampler();
            LightSampleContext ref{make_float3(0.f), make_float3(0, 1, 0), make_float3(0, 1, 0)};
            sampler->for_each([&](TLight light, uint index) {
                if (light->match(LightType::Area)) {
                    auto [type_id, inst_id] = sampler->extract_light_id(Uint{index});
                    sampler->dispatch_light(type_id, inst_id, [&](const Light* decoded) {
                        output.write(1u, make_float4(decoded->PMF(0u), decoded->PMF(1u), 0.f, 0.f));
                    });
                }
                if (light->impl_type() == "spherical") {
                    sampler->dispatch_environment([&](const Environment* env) {
                        LightSurfacePoint point{};
                        point.bary = make_float2(.5f);
                        auto ctx = env->compute_light_eval_context(ref, point);
                        output.write(2u, make_float4(ctx.pos, 0.f));
                    });
                }
                if (!light->match(LightType::DeltaDirection)) return;
                // Probe both halves of the distribution. Updating the PMF
                // buffer alone would leave alias selection stale.
                Float selected = 0.f;
                $for(Uint i = 0u; i < 1024u; ++i) {
                    auto sample = sampler->select_light(ref, (cast<float>(i) + .5f) / 1024.f);
                    selected += select(sample.light_index == index, 1.f, 0.f);
                };
                output.write(3u, make_float4(selected / 1024.f));
                auto [type_id, inst_id] = sampler->extract_light_id(Uint{index});
                sampler->dispatch_light(type_id, inst_id, [&](const Light* decoded) {
                    auto ctx = decoded->compute_light_eval_context(ref, LightSurfacePoint{});
                    output.write(0u, make_float4(ctx.pos, sampler->PMF(ref, Uint{index})));
                });
            });
        };
        probes_[&renderer()] = device().compile(kernel, "world_bounds_light_probe");
        ++compilations;
    }
    void add_probe_view(uint64_t id) {
        using namespace vision;
        auto context = make_unique<ViewContext>();
        context->renderer.set_frame_buffer(Node::create_shared<FrameBuffer>(frame_buffer_desc_));
        view_contexts_.emplace(id, std::move(context));
        activate_view_context(id);
        renderer().pre_init(renderer_desc_);
        renderer().init(renderer_desc_, scene());
        frame_buffer()->set_enable_accumulation(false);
        activate_view_context(0u);
    }
    vision::float4 read_probe(uint64_t view = 0, unsigned element = 0) {
        using namespace vision;
        activate_view_context(view);
        auto result = device().create_buffer<float4>(4, "world_bounds_result");
        float4 host[4]{};
        stream() << probes_.at(&renderer())(result).dispatch(1u) << result.download(host)
                 << synchronize() << commit();
        return host[element];
    }
};

inline vision::Device& world_bounds_test_device() {
    using namespace vision;
    // Global keeps a non-owning pointer across both probe fixtures.
    static Device device;
    Global::instance().set_device(&device);
    return device;
}

// The same two light topologies must address different flat ranges without
// embedding the number of area emitters in the program.
inline void uniform_light_layout_regression() {
    using namespace vision;
    auto& device = world_bounds_test_device();
    for (uint areas : {1u, 4u}) {
        auto desc = make_empty_project_desc();
        desc.renderer_desc.light_sampler_desc.sub_type = "uniform";
        desc.renderer_desc.render_setting.polymorphic_mode = ETopology;
        for (uint i = 0; i <= areas; ++i) {
            LightDesc light;
            light.init(ParameterSet{DataWrap::parse(i == areas
                ? R"({"type":"spherical","param":{"color":[1,1,1]}})"
                : R"({"type":"area","param":{"width":1,"height":1,"color":[1,1,1]}})")});
            desc.scene_desc.light_descs.push_back(light);
        }
        auto pipeline = std::make_shared<WorldBoundsProbePipeline>(desc.pipeline_desc);
        pipeline->initialize_(desc.pipeline_desc);
        pipeline->init_project(desc);
        pipeline->frame_buffer()->set_enable_accumulation(false);
        auto& scene = pipeline->scene();
        scene.register_instance_meshes();
        scene.tidy_up();
        scene.fill_instances();
        pipeline->prepare_geometry();
        pipeline->renderer().prepare_lights(scene);
        pipeline->upload_scene_bindless_array();
        pipeline->upload_bindless_array();
        auto& sampler = pipeline->renderer().light_sampler();
        const uint count = areas + 1u;
        expect(sampler->light_num() == count && sampler->lights().topology_num() == 2u,
               "light layout fixture requires area instances and one sky");
        Kernel probe = [&](BufferVar<uint4> output, Uint size) {
            const Uint i = dispatch_id();
            LightSampleContext ref{make_float3(0.f), make_float3(0, 1, 0), make_float3(0, 1, 0)};
            auto pick = sampler->select_light(ref, (cast<float>(i) + .5f) / cast<float>(size));
            auto [type, instance] = sampler->extract_light_id(pick.light_index);
            output.write(i, make_uint4(type, instance, sampler->combine_to_light_index(type, instance),
                                       as<uint>(pick.PMF)));
        };
        auto shader = device.compile(probe, "uniform_light_layout");
        auto output = device.create_buffer<uint4>(count, "uniform light results");
        vector<uint4> host(count);
        pipeline->stream() << shader(output, count).dispatch(count) << output.download(host.data())
                           << synchronize() << commit();
        for (uint i = 0; i < count; ++i) {
            const auto expected = sampler->lights().topology_index(sampler->lights()[i].get());
            expect(host[i].x == expected && host[i].z == i, "light selection and topology round trip");
            expect(host[i].y == (expected ? i - sampler->lights().instance_num(0u) : i),
                   "light index within its topology");
            expect(std::abs(ocarina::bit_cast<float>(host[i].w) - 1.f / count) < 1e-6f,
                   "uniform PMF must track the current scene");
        }
    }
}

inline void check_shared_area_light_instances(vision::Pipeline& pipeline, const vision::SP<vision::Mesh>& mesh) {
    using namespace vision;
    auto& scene = pipeline.scene();
    LightDesc desc;
    desc.init(ParameterSet{DataWrap::parse(R"({
        "type":"area", "name":"shared emitter",
        "node_tab":{"radiance":{"type":"number","param":{"value":[2,4,8]}}},
        "param":{"inst_id":0,"two_sided":true,"scale":3,
                 "color":{"node":"radiance","channels":"xyz"},
                 "strength":{"channels":"zyx","node":{"type":"image","param":{"fn":"test-strength.exr"}}}}
    })")});
    pipeline.image_pool().register_source(desc.slot("strength", make_float3(.5f), Number).node,
        Image::pure_color(make_float4(.25f, .5f, .75f, 1.f), LINEAR));
    auto owner = std::make_shared<ShaderGraph>();
    owner->set_graph_blueprint(desc.node_map);
    owner->initialize_root_graph();
    auto constructor_desc = desc;
    constructor_desc.node_map.clear();
    auto source = Node::create_shared<IAreaLight>(constructor_desc);
    source->initialize_attached(owner, desc);
    scene.add_light(TLight{source});
    auto first = std::make_shared<ShapeInstance>(mesh);
    auto second = std::make_shared<ShapeInstance>(mesh);
    first->set_o2w(make_float4x4(1.f));
    second->set_o2w(scale<H>(make_float3(2.f)));
    first->set_emission(source);
    second->set_emission(source);
    scene.instances().push_back(first);
    scene.instances().push_back(second);
    scene.fill_instances();

    const auto expected_power = make_float3(2, 4, 8) * (3.f * 2.f * Pi * first->surface_areas()[0]);
    auto check_clone = [&] {
        auto light = second->emission();
        expect(light != first->emission() && light->instance() == second.get() &&
                   first->emission()->instance() == first.get() && first->handle().light_id != second->handle().light_id,
               "shared emission must become independently bound lights with distinct encoded IDs");
        expect(light->two_sided() && light->name() == "shared emitter" &&
                   all(abs(light->power() - 4.f * expected_power) < make_float3(1e-3f)),
               "cloned emission must preserve its name, sidedness and normalized radiance on the scaled instance");
        const auto* strength = light->input_slot("strength");
        expect(strength && strength->node()->impl_type() == "image" &&
                   strength->average() == vector<float>{.75f,.5f,.25f},
               "cloned emission must preserve the inline image and strength channel swizzle");
        return light;
    };
    auto clone = check_clone();
    expect(all(abs(source->power() - expected_power) < make_float3(1e-3f)), "source must retain its original power");
    owner->get_node("radiance")->update_value({0.f, 0.f, 0.f});
    expect(all(source->power() == make_float3(0.f)) && check_clone() == clone,
           "editing the source graph must leave the cloned radiance independent");
    scene.fill_instances();
    expect(second->emission() == clone, "repeated instance binding must reuse an independent light");
}

inline void world_bounds_gpu_regressions() {
    using namespace vision;
    world_bounds_test_device();
    auto desc = make_empty_project_desc();
    desc.renderer_desc.light_sampler_desc.sub_type = "power";
    desc.renderer_desc.render_setting.min_world_radius = 1.f;
    for (const auto* light_json : {
             R"({"type":"directional","param":{"direction":[0,-1,0],"color":[1,1,1]}})",
             R"({"type":"area","param":{"width":1,"height":1,"scale":4,"color":[1,1,1]}})"}) {
        LightDesc light;
        light.init(ParameterSet{DataWrap::parse(light_json)});
        desc.scene_desc.light_descs.push_back(light);
    }
    auto pipeline = std::make_shared<WorldBoundsProbePipeline>(desc.pipeline_desc);
    pipeline->initialize_(desc.pipeline_desc);
    pipeline->init_project(desc);
    pipeline->frame_buffer()->set_enable_accumulation(false);
    auto mesh = std::make_shared<Mesh>(
        vector<Vertex>{Vertex{make_float3(-1, 0, 0), make_float3(0, 0, 1), make_float2(0)},
                       Vertex{make_float3(1, 0, 0), make_float3(0, 0, 1), make_float2(0)},
                       Vertex{make_float3(0, 2, 0), make_float3(0, 0, 1), make_float2(0)}},
        vector<Triangle>{Triangle{0, 1, 2}});
    ShapeInstance instance{mesh};
    instance.set_o2w(make_float4x4(1.f));
    auto group = std::make_shared<ShapeGroup>(std::move(instance));
    const auto group_index = static_cast<uint>(pipeline->scene().groups().size());
    pipeline->scene().add_shape(group);
    pipeline->scene().register_instance_meshes();
    pipeline->scene().tidy_up();
    pipeline->scene().fill_instances();
    pipeline->prepare_geometry();
    pipeline->renderer().prepare_lights(pipeline->scene());
    pipeline->upload_scene_bindless_array();
    pipeline->upload_bindless_array();
    pipeline->compile();
    auto verify = [&](float radius, float3 center, float area_power_factor = 4.f) {
        auto actual = pipeline->read_probe();
        expect(std::abs(pipeline->read_probe(0, 3).x - actual.w) < .001f,
               "alias sampling frequency must match the directional PMF");
        // Unit colors: directional power = pi*r^2; the fixed unit-area quad
        // at scale 4 contributes 4*pi, independently of the moving triangle.
        float pmf = radius * radius / (radius * radius + area_power_factor);
        std::cout << "WorldBounds probe expected_radius=" << radius << " actual=("
                  << actual.x << ',' << actual.y << ',' << actual.z << ") pmf="
                  << actual.w << " expected_pmf=" << pmf << std::endl;
        // The shadow endpoint must lie beyond the bounding sphere, including
        // its displacement from the reference at the origin.
        const float enclosing_distance = length(center) + radius;
        expect(actual.y > enclosing_distance &&
                   actual.y < enclosing_distance + std::max(radius * 1e-3f, 1e-2f) &&
                   actual.x == 0.f && actual.z == 0.f,
               "Vulkan directional-light endpoint must enclose current world bounds");
        expect(std::abs(actual.w - pmf) < 1e-4f,
               "Vulkan power sampler PMF must use current world radius");
        expect(all(abs(pipeline->scene().world_center() - center) < make_float3(1e-5f)), "CPU world center must match current scene bounds");
        for (auto light : pipeline->scene().light_manager().lights()) {
            if (light->match(LightType::Area))
                expect(!static_cast<const IAreaLight*>(light.get())->two_sided(), "area lights must default to one-sided emission");
        }
    };
    // The fixed XZ quad extends the triangle's bounds to z = +/-0.5.
    verify(1.5f, make_float3(0, 1, 0));
    // Exercise the same per-view GBuffer snapshot as a display pass. A static
    // frame must submit no copy, but the next in-place upload must leave the
    // prior rendered transform intact until after_render().
    auto* fb = pipeline->frame_buffer();
    fb->resize(make_uint2(1920u, 1080u));
    fb->prepare_visibility_buffer();
    const auto& actors = pipeline->scene().instances();
    size_t index = 0;
    while (index < actors.size() && actors[index].get() != &group->instance(0)) ++index;
    expect(index < actors.size(), "motion probe must identify the moving triangle");
    auto capture = [&](bool expect_copy) {
        fb->prepare_motion_history();
        const auto serial = pipeline->stream().last_submission().serial;
        fb->after_render();
        expect((pipeline->stream().last_submission().serial != serial) == expect_copy,
               "motion history must submit only the first or a changed rigid snapshot");
    };
    auto check_previous = [&](float scale_x) {
        fb->prepare_motion_history();
        const auto param = fb->gbuffer_param(0u);
        expect(param.motion_history_valid != 0, "a rigid update must preserve the previous frame");
        GpuBuffer<InstanceData> history{param.previous_instances};
        InstanceData old{};
        pipeline->stream() << history.view(index, 1).download(&old) << synchronize() << commit();
        expect(old.o2w()[0].x == scale_x, "an in-place instance upload must not overwrite the previous pose");
    };
    capture(true);
    capture(false);
    auto initial_slots = pipeline->bindless_array().buffer_num();
    const auto before_motion = pipeline->compilations;
    group->instance(0).set_o2w(scale<H>(make_float3(20.f)));
    group->instance(0).init_aabb();
    group->aabb = group->instance(0).aabb;
    pipeline->update_geometry();
    verify(std::sqrt(800.25f), make_float3(0, 20, 0));
    check_previous(1.f);
    capture(true);
    capture(false);
    check_previous(20.f);
    group->instance(0).set_o2w(make_float4x4(1.f));
    group->instance(0).init_aabb();
    group->aabb = group->instance(0).aabb;
    pipeline->update_geometry();
    verify(1.5f, make_float3(0, 1, 0));
    expect(pipeline->compilations == before_motion, "expanding and shrinking bounds must reuse the compiled kernel");
    check_previous(20.f);
    capture(true);
    check_previous(1.f);
    pipeline->geometry().data()->upload_instances(pipeline->stream());
    pipeline->stream() << synchronize() << commit();
    capture(true);
    capture(false);
    expect(pipeline->bindless_array().buffer_num() == initial_slots,
           "bounds refresh must reuse light-sampling bindless slots");
    auto compiles = pipeline->compilations;
    pipeline->update_geometry();
    expect(pipeline->compilations == compiles, "unchanged bounds must not recompile lights");
    fb->set_enable_accumulation(true);
    fb->auto_manage_accumulation_buffer(true);
    const auto pixel = fb->display_source_buffer().view(0, 1);
    float4 history = make_float4(1.f);
    pipeline->stream() << pixel.upload(&history);
    pipeline->renderer().integrator()->increase_frame_index();
    group->instance(0).set_o2w(scale<H>(make_float3(0.f)));
    group->instance(0).init_aabb();
    group->aabb = group->instance(0).aabb;
    pipeline->update_geometry();
    verify(1.f, make_float3(0));
    pipeline->stream() << pixel.download(&history) << synchronize() << commit();
    expect(pipeline->frame_index() == 0 && all(history == make_float4(0.f)),
           "transform changes must reset accumulation and clear the previous image");
    fb->set_enable_accumulation(false);
    pipeline->scene().remove_shape(group_index);
    pipeline->rebuild_geometry_gpu();
    verify(1.f, make_float3(0));
    group->instance(0).set_o2w(make_float4x4(1.f));
    group->instance(0).init_aabb();
    group->aabb = group->instance(0).aabb;
    pipeline->scene().add_shape(group);
    pipeline->rebuild_geometry_gpu();
    verify(1.5f, make_float3(0, 1, 0));
    if (pipeline->device().software_trace()) {
        // A deformed mesh changes the union even inside the previous sphere.
        auto actor = std::make_shared<Mesh>(
            vector<Vertex>{Vertex{make_float3(-.1f, .9f, .8f), make_float3(0, 0, 1), make_float2(0)},
                           Vertex{make_float3( .1f, .9f, .8f), make_float3(0, 0, 1), make_float2(0)},
                           Vertex{make_float3(0.f, 1.1f, .8f), make_float3(0, 0, 1), make_float2(0)}},
            vector<Triangle>{Triangle{0, 1, 2}}, true);
        auto animated = std::make_shared<ShapeGroup>(ShapeInstance{actor});
        auto& pose = animated->instance(0);
        pose.set_o2w(make_float4x4(1.f));
        pose.init_aabb();
        animated->aabb = pose.aabb;
        pipeline->scene().add_shape(animated);
        pipeline->scene().register_instance_meshes();
        pipeline->scene().tidy_up();
        pipeline->scene().fill_instances();
        actor->upload_immediately();
        actor->set_deformed_bounds(pose.aabb);
        compiles = pipeline->compilations;
        pipeline->prepare_geometry();
        verify(std::sqrt(2.f + .65f * .65f), make_float3(0, 1, .15f));
        pose.set_o2w(transform::translation<H>(0.f, 0.f, 2.f));
        pose.init_aabb();
        animated->aabb = pose.aabb;
        pipeline->update_geometry();
        expect(pipeline->compilations == compiles, "deformed bounds must reuse the light kernel");
        verify(std::sqrt(2.f + 1.65f * 1.65f), make_float3(0, 1, 1.15f));
    }
    // With only the directional light left, move the center at fixed radius.
    pipeline->scene().clear_shapes();
    pipeline->scene().add_shape(group);
    pipeline->rebuild_geometry_gpu();
    verify(std::sqrt(2.f), make_float3(0, 1, 0), 0.f);
    compiles = pipeline->compilations;
    group->instance(0).set_o2w(transform::translation<H>(3.f, 0.f, 0.f));
    group->instance(0).init_aabb();
    group->aabb = group->instance(0).aabb;
    pipeline->update_geometry();
    verify(std::sqrt(2.f), make_float3(3, 1, 0), 0.f);
    expect(pipeline->compilations == compiles, "center-only motion must reuse the light kernel");

    // Preserve empty-scene coverage after removing the last object.
    pipeline->scene().clear_shapes();
    pipeline->rebuild_geometry_gpu();
    expect(pipeline->scene().light_manager().lights().size() == 1,
           "empty-scene rebuild must remove area lights and retain the directional light");
    verify(1.f, make_float3(0), 0.f);
    pipeline->stream() << synchronize() << commit();
    check_shared_area_light_instances(*pipeline, mesh);
    std::cout << "WorldBounds Vulkan radius and power-PMF regressions passed\n";
}

inline void world_bounds_multiview_area_regression() {
    using namespace vision;
    world_bounds_test_device();
    auto desc = make_empty_project_desc();
    desc.renderer_desc.light_sampler_desc.sub_type = "power";
    desc.renderer_desc.render_setting.polymorphic_mode = EInstance;
    desc.renderer_desc.render_setting.min_world_radius = 1.f;
    for (const auto* type : {"directional", "area", "spherical"}) {
        LightDesc light;
        light.init(ParameterSet{DataWrap::parse(
            std::string{"{\"type\":\""} + type + "\",\"param\":{\"direction\":[0,-1,0]}}")});
        desc.scene_desc.light_descs.push_back(light);
    }
    auto pipeline = std::make_shared<WorldBoundsProbePipeline>(desc.pipeline_desc);
    pipeline->initialize_(desc.pipeline_desc);
    pipeline->init_project(desc);
    pipeline->frame_buffer()->set_enable_accumulation(false);
    pipeline->add_probe_view(7);
    auto group = std::make_shared<ShapeGroup>();
    group->aabb = Box3f(make_float3(-2.f), make_float3(2.f));
    pipeline->scene().add_shape(group);
    pipeline->scene().register_instance_meshes();
    pipeline->scene().tidy_up();
    pipeline->scene().fill_instances();
    pipeline->prepare_geometry(true);
    const auto compiles = pipeline->compilations;
    auto initial_slots = pipeline->bindless_array().buffer_num();
    for (unsigned step = 0; step < 8; ++step) {
        const float extent = step % 2 ? 2.f : 4.f;
        group->aabb = Box3f(make_float3(-extent), make_float3(extent));
        pipeline->activate_view_context(7u);
        auto* active = &pipeline->renderer();
        pipeline->update_geometry();
        expect(&pipeline->renderer() == active, "updating geometry must preserve the active view");
        for (auto view : {0u, 7u}) {
            auto direction = pipeline->read_probe(view);
            const float radius = std::sqrt(3.f) * extent;
            expect(direction.y > radius && direction.y < radius + 1e-2f,
                   "every view must consume current directional bounds in EInstance mode");
            expect(std::abs(pipeline->read_probe(view, 3).x - direction.w) < .003f,
                   "both views must sample their current light distribution");
            auto sky = pipeline->read_probe(view, 2);
            expect(std::abs(length(make_float3(sky.x, sky.y, sky.z)) - 2.f * radius) < 1e-4f,
                   "every view must sample the environment at the current diameter");
            auto area = pipeline->read_probe(view, 1);
            expect(std::abs(area.x - .5f) < 1e-6f && std::abs(area.y - .5f) < 1e-6f,
                   "every view must consume live area-light sampling buffers");
        }
        expect(pipeline->compilations == compiles, "bounds changes must reuse both compiled views");
        expect(pipeline->bindless_array().buffer_num() == initial_slots,
               "repeated multiview refresh must not leak area/environment/power slots");
    }
    std::cout << "WorldBounds two-view EInstance area/environment lifecycle regressions passed\n";
    pipeline->scene().clear_shapes();
    pipeline->rebuild_geometry_gpu();
    expect(pipeline->scene().light_manager().lights().size() == 2,
           "empty multiview rebuild must preserve directional and environment lights only");
    for (auto view : {0u, 7u}) {
        auto direction = pipeline->read_probe(view);
        expect(direction.y > 1.f && direction.y < 1.01f,
               "every view must consume the empty-scene directional bounds");
    }
}
