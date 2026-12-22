#pragma once

// Supplemental M3 probe. Keep it separate from the seven frozen P0 workloads.
void constraint_cases(Json& out) {
    // A single sweep row spans multiple pages. The unpaired box overlaps on
    // the sweep axis but must fail the full XYZ test.
    constexpr unsigned page = 8;
    Broad broad({page});
    for (unsigned n : {0u, 7u, 8u, 9u, 17u}) {
        std::vector<Broad::Body> boxes(n + 2);
        const auto axis = n % 2 + 1;
        boxes[0].max[axis] = float(n + 1);
        std::vector<Broad::Pair> expected;
        for (unsigned i = 1; i <= n; ++i) {
            boxes[i].min[axis] = float(i);
            boxes[i].max[axis] = float(i) + .25f;
            expected.push_back({0u, i});
        }
        boxes.back() = boxes[0];
        boxes.back().min[0] = boxes.back().max[0] = 1.f;
        std::vector<std::uint32_t> ids(boxes.size());
        std::iota(ids.rbegin(), ids.rend(), 0u);
        const auto before = broad.submission_count();
        const auto pairs = broad.pairs(boxes, std::array{Broad::Scene{ids}});
        const auto submissions = broad.submission_count() - before;
        check(pairs == expected, "broadphase split row lost or duplicated a pair");
        check(submissions == 1 + (n + page - 1) / page, "broadphase split row page count");
        out["split_rows"].push_back({{"pairs", pairs}, {"submissions", submissions}});
    }

    Solver solver;
    Solver::Params p;
    p.iterations = 1;
    p.friction = p.static_friction = 0.f;
    // One pass over three equal masses distinguishes ordered Gauss-Seidel
    // updates from parallel contact updates and from a reordered contact list.
    std::array<Solver::Body, 3> stack{};
    for (auto& body : stack) body.restitution = 0.f;
    stack[0].velocity[0] = 1.f;
    std::array contacts{Solver::Contact{0, 1, {1, 0, 0}}, Solver::Contact{1, 2, {1, 0, 0}}};
    for (bool reverse : {false, true}) {
        if (reverse) std::reverse(contacts.begin(), contacts.end());
        const auto solved = solver.solve(stack, contacts, p);
        check(solved.iterations == 1, "stack iteration count");
        const Vec3 speeds{solved.bodies.at(0).velocity[0], solved.bodies.at(1).velocity[0],
                          solved.bodies.at(2).velocity[0]};
        near(speeds, reverse ? Vec3{.5f, .5f, 0.f} : Vec3{.5f, .25f, .25f}, "stack velocities");
        near(solved.contacts.at(0).accumulated_j, reverse ? 0.f : .5f, "stack first impulse");
        near(solved.contacts.at(1).accumulated_j, reverse ? .5f : .25f, "stack second impulse");
        out["stack"].push_back(speeds);
    }

    // All dynamic bodies share the same read-only ground. Only the last island
    // reaches the exit threshold exactly. Dropping a partial 64-way chunk, or
    // using <= instead of <, would stop one iteration too soon.
    p.iterations = 3;
    p.early_exit_velocity = 1.f;
    for (unsigned n : {1u, 63u, 64u, 65u, 4095u, 4096u, 4097u}) {
        std::vector<Solver::Body> bodies(n + 1);
        bodies.back().dynamic = false;
        for (auto& body : bodies) body.restitution = 0.f;
        std::vector<Solver::Contact> row;
        for (unsigned i = 0; i < n; ++i) row.push_back({i, n, {1, 0, 0}});
        bodies[n - 1].velocity[0] = 1.f;
        const auto solved = solver.solve(bodies, row, p);
        check(solved.iterations == 2, "island reduction missed the final maximum at " + std::to_string(n));
        check(solved.contacts.size() == n && solved.bodies.size() == n + 1, "reduction output size");
        for (unsigned i = 0; i < n; ++i) {
            near(solved.contacts[i].accumulated_j, i == n - 1 ? 1.f : 0.f, "island normal impulse");
            near(solved.bodies[i].velocity, {}, "island velocity");
        }
        near(solved.bodies.back().velocity, {}, "shared ground velocity");
        out["reductions"].push_back({{"islands", n}, {"iterations", solved.iterations},
                                     {"last_impulse", solved.contacts.back().accumulated_j}});
    }

    // Rotate the body's principal X inertia onto world Y. A Z lever arm
    // against a fixed body gives effective mass 1/(1+3), or 1 with Y locked.
    p.iterations = 1;
    std::array<Solver::Body, 2> bodies{};
    bodies[1].dynamic = false;
    bodies[0].restitution = bodies[1].restitution = 0.f;
    bodies[0].velocity[0] = 1.f;
    bodies[0].rotation = {0, 1, 0, -1, 0, 0, 0, 0, 1};
    bodies[0].inertia_inv = {3, 1, 2};
    std::array lever{Solver::Contact{0, 1, {1, 0, 0}, {0, 0, 1}}};
    for (bool locked : {false, true}) {
        bodies[0].angular_lock = locked ? 2u : 0u;
        const auto solved = solver.solve(bodies, lever, p);
        const auto& body = solved.bodies.at(0);
        near(body.velocity, {locked ? 0.f : .75f, 0, 0}, "rotated inertia linear response");
        near(body.angular_velocity, {0, locked ? 0.f : -.75f, 0}, "rotated inertia angular response");
        near(solved.contacts.at(0).accumulated_j, locked ? 1.f : .25f, "constrained effective mass");
        out["angular"].push_back({{"v", body.velocity}, {"w", body.angular_velocity}});
    }

    // At the center of mass only the translational impulse contributes.
    // One tangent lies below the static threshold and one hits the sliding cap.
    bodies[0].angular_lock = 0;
    lever[0].point = {};
    p.friction = .0078125f;
    p.static_friction = .5f;
    for (float speed : {.015625f, .75f}) {
        bodies[0].velocity = {1, speed, 0};
        const auto solved = solver.solve(bodies, lever, p);
        const auto jt = solved.contacts.at(0).accumulated_jt;
        near(jt, speed < .02f ? -speed : -.0078125f, "tangential impulse");
        near(solved.bodies.at(0).velocity, {0, speed + jt, 0}, "sliding response");
        out["friction"].push_back(jt);
    }
    bodies[0].velocity = {-.25f, 0, 0};
    lever[0].accumulated_j = 1.5f;
    const auto separating = solver.solve(bodies, lever, p);
    const auto& impulse = separating.contacts.at(0);
    near(impulse.v_n_initial, -.25f, "incoming speed before warm start");
    near(impulse.last_j, -1.5f, "excessive warm start removal");
    near(impulse.accumulated_j, 0.f, "separating contact accumulated impulse");
    near(separating.bodies.at(0).velocity, bodies[0].velocity, "separating velocity");
    out["warm_start"] = {impulse.v_n_initial, impulse.last_j, impulse.accumulated_j};
    out["submissions"] = broad.submission_count() + solver.submission_count();
}
