#pragma once

// Fixed workload for comparing warm steps separately from GPU initialization,
// shader compilation and the short, heterogeneous correctness cases.
void steady_steps(Json& out) {
    constexpr unsigned warmup = 120, samples = 600, pairs = 65, count = pairs * 2;
    constexpr float dt = 1.f / 60;
    Skin skin;
    Skin::Matrix palette = identity;
    std::array<Corona::Resource::Vertex, 513> vertices{};
    std::array<Corona::Resource::BoneWeights, 513> weights{};
    for (unsigned i = 0; i < vertices.size(); ++i) {
        vertices[i] = {{float(i), 0, 0}, {0, 1, 0}, {0, 0}};
        weights[i].ids = {0, -1, -1, -1};
        weights[i].weights = {1, 0, 0, 0};
    }
    Skin::Request request;
    request.key = request.revision = 1;
    request.vertices = vertices;
    request.weights = weights;
    request.readback = false;

    Floor floor;
    Rigid rigid;
    Broad broad({64});
    Solver solver;
    GpuSubmissionBatch batch;
    std::array<Rigid::VelocityInput, count> metadata{};
    std::array<Floor::ResidentSleepInput, count> flags{};
    std::array<std::uint64_t, count> ids{};
    std::iota(ids.begin(), ids.end(), 1u);
    Rigid::VelocityParams params;
    params.dt = dt;
    params.gravity = {0, -1, 0};
    std::array<Broad::Body, count> boxes{};
    std::array<std::uint32_t, count> indices{};
    std::iota(indices.begin(), indices.end(), 0u);
    const Broad::Scene scene{indices};
    std::array<Solver::Body, count> bodies{};
    std::array<Solver::Contact, pairs> contacts{};
    for (unsigned i = 0; i < count; ++i) {
        const float x = float(i + i / 2);
        boxes[i] = {{x, 0, 0}, {x + 1, 1, 1}};
        bodies[i].velocity[0] = i % 2 ? -1.f : 1.f;
        bodies[i].restitution = 1;
    }
    Collision collision;
    MechanicsInternal::CollisionMesh mesh;
    mesh.vertices = {{-1.f, 0.f, -1.f}, {0.f, 0.f, 1.f}, {1.f, 0.f, -1.f}};
    mesh.triangles = {{0, 1, 2}};
    MechanicsInternal::TriangleOctree tree;
    tree.build(mesh.vertices, mesh);
    collision.set_mesh(1, 1, mesh, tree);
    Collision::Instance platform{1, identity};

    std::array<double, samples> times{};
    for (unsigned frame = 0; frame < warmup + samples; ++frame) {
        if (frame == warmup) perf::reset();
        palette[13] = platform.transform[13] = float(frame % 32) / 64.f;
        const auto start = std::chrono::steady_clock::now();
        const auto skinned = skin.update(std::span(&request, 1), std::span(&palette, 1));
        floor.begin_resident(ids, &batch);
        auto velocity = rigid.update_velocities_device(metadata, floor.initial_velocities(), params, &batch);
        floor.set_velocities(velocity, &batch);
        const auto state = floor.finish_sleep_resident(flags, {.dt = dt}, &batch);
        const auto candidates = broad.pairs(boxes, std::span(&scene, 1));
        check(candidates.size() == pairs, "steady pair count");
        for (unsigned i = 0; i < pairs; ++i) {
            const auto [a, b] = candidates[i];
            contacts[i].a = a;
            contacts[i].b = b;
            contacts[i].normal = {1, 0, 0};
        }
        const auto result = solver.solve(bodies, contacts, {});
        const auto hit = collision.ground(std::array{Collision::GroundQuery{platform, {0, 1, 0}, 2}});
        const auto end = std::chrono::steady_clock::now();

        check(skinned.at(0).vertices.empty() && skinned[0].pose_changed, "steady resident skin");
        near(skinned[0].max_xyz, {512, palette[13], 0}, "steady bounds");
        check(state.size() == count && !state.back().sleeping, "steady resident state");
        check(result.iterations == 2 && result.contacts.size() == pairs, "steady solver convergence");
        near(result.bodies.front().velocity, {-1, 0, 0}, "steady impulse");
        check(hit.at(0).found, "steady ground");
        near(hit[0].height, platform.transform[13], "steady ground height");
        if (frame >= warmup)
            times[frame - warmup] = std::chrono::duration<double, std::milli>(end - start).count();
    }
    out = {{"warmup", warmup}, {"samples", samples}, {"dt", dt}, {"bodies", count},
           {"pairs", pairs}, {"vertices", vertices.size()}, {"step_ms", times}};
}
