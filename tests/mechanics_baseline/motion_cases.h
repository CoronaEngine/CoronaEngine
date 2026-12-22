#pragma once

// Included by main.cpp so the legacy and migrated builds use identical fixtures
// and tolerances. All queries operate on the public collision pipeline.
void motion_cases(Json& out) {
    using MechanicsInternal::CollisionMesh;
    using MechanicsInternal::TriangleOctree;
    Collision gpu;
    auto install = [&](std::uint64_t key, const CollisionMesh& mesh, float y = 0.f) {
        TriangleOctree tree;
        tree.build(mesh.vertices, mesh);
        gpu.set_mesh(key, 1, mesh, tree);
        Collision::Instance instance{key, identity};
        instance.transform[13] = y;
        return instance;
    };

    // A triangle entirely inside a closed tetrahedron. Its closest surface is
    // y=0, even though no edges cross and the gap exceeds the contact margin.
    CollisionMesh plate;
    plate.vertices = {{.5f, 0.f, .5f}, {.5f, 0.f, 1.f}, {1.f, 0.f, .5f}};
    plate.triangles = {{0, 1, 2}};
    const auto inside = install(1, plate, .125f);
    CollisionMesh tetra;
    tetra.vertices = {{0.f, 0.f, 0.f}, {4.f, 0.f, 0.f}, {0.f, 4.f, 0.f}, {0.f, 0.f, 4.f}};
    tetra.triangles = {{0, 1, 3}, {0, 2, 1}, {0, 3, 2}, {1, 2, 3}};
    const auto solid = install(2, tetra);
    const auto contacts = gpu.contacts(std::array{Collision::Pair{inside, solid}, Collision::Pair{solid, inside}});
    for (unsigned i = 0; i < 2; ++i) {
        const auto& c = contacts.at(i);
        check(c.has_contact && c.triangle_a == 0 && c.triangle_b == 0, "enclosed contact witness");
        near(c.penetration, .125f, "interior depth");
        near(c.normal, {0.f, i ? -1.f : 1.f, 0.f}, "ordered contact normal");
        near(c.point, {2.f / 3.f, .0625f, 2.f / 3.f}, "interior contact midpoint");
        out["contacts"].push_back({{"depth", c.penetration}, {"normal", c.normal}, {"point", c.point}});
    }

    // The only usable triangle is in the second workgroup. Test the transformed
    // vertices against a CPU-refitted tree with an explicit x/z axis exchange.
    plate.triangles.insert(plate.triangles.begin(), 64, {0, 0, 1});
    auto moving = install(3, plate, 2.f);
    auto transformed = moving;
    transformed.transform = {0, 0, -2, 0, 0, 1, 0, 0, 3, 0, 0, 0, 1, 2, -3, 1};
    auto vertices = plate.vertices;
    for (auto& v : vertices) v = {3 * v.z + 1, 2.f, -2 * v.x - 3};
    TriangleOctree tree;
    tree.build(plate.vertices, plate);
    tree.refit(vertices, plate);
    float height{};
    ktm::fvec3 normal{};
    check(tree.query_ground_height(vertices, plate, {3.f, 3.f, -4.25f}, 2.f, height, &normal), "CPU support");
    const auto ground = gpu.ground(std::array{Collision::GroundQuery{transformed, {3, 3, -4.25f}, 2}}).at(0);
    check(ground.found && ground.triangles_tested > 0, "transformed support");
    near(ground.height, height, "CPU/GPU support height");
    near(ground.normal, {normal.x, normal.y, normal.z}, "CPU/GPU support normal");
    const auto lowest = gpu.sample_vertices(std::array{Collision::VertexQuery{transformed, {}}}).at(0);
    near(lowest.lowest_world, {2.5f, 2.f, -4.f}, "column-major transform");
    check(lowest.lowest_vertex == 0, "lowest vertex tie");
    out["transformed"] = {{"lowest", lowest.lowest_world}, {"height", ground.height}, {"normal", ground.normal}};

    CollisionMesh line;
    line.vertices = {{0.f, 0.f, .75f}, {1.f, 0.f, .75f}, {2.f, 0.f, .75f}};
    line.triangles = {{0, 1, 2}};
    const auto degenerate = install(4, line);
    const auto miss = gpu.ground(std::array{Collision::GroundQuery{degenerate, {.625f, 1.f, .75f}, 2}}).at(0);
    check(!miss.found && miss.triangles_tested == 1, "degenerate ground must be rejected");
    const auto free = gpu.move_mesh(moving, std::array{degenerate}, {0, -50, 0}, false);
    check(!free.collided && !free.grounded && !free.ceiling && free.obstacle == -1, "degenerate sweep");
    near(free.displacement, {0, -50, 0}, "unobstructed sweep");
    out["degenerate"] = {{"triangles_tested", miss.triangles_tested}, {"travel", free.displacement}};

    // Both planes lie inside the sweep. The nearer one is obstacle 1. Its
    // millimetre contact margin clips Y only. The slide ends beyond the edge,
    // so the final ground probe must clear the transient support flag.
    CollisionMesh plane;
    plane.vertices = {{-10.f, 0.f, -10.f}, {0.f, 0.f, 10.f}, {10.f, 0.f, -10.f}};
    plane.triangles = {{0, 1, 2}};
    const auto lower = install(5, plane, -2.f);
    const auto floor = install(6, plane);
    const auto before = gpu.submission_count();
    const auto slide = gpu.move_mesh_async(moving, std::array{lower, floor}, {12.f, -50.f, .5f}, true).get();
    check(gpu.submission_count() == before + 1, "one submission per sweep and slide");
    check(slide.collided && !slide.grounded && !slide.ceiling && slide.obstacle == 1 &&
          slide.triangle == 64 && slide.obstacle_triangle == 0, "nearest sweep witness");
    near(slide.displacement, {12.f, -1.999f, .5f}, "fast sweep and slide");
    near(slide.normal, {0, 1, 0}, "landing normal");
    out["slide"] = {{"travel", slide.displacement}, {"normal", slide.normal}, {"grounded", slide.grounded},
                    {"witness", {slide.obstacle, slide.triangle, slide.obstacle_triangle}}};

    moving.transform[13] = -2.f;
    const auto ceiling = gpu.move_mesh(moving, std::array{floor}, {0, 50, 0}, false);
    check(ceiling.collided && ceiling.ceiling && !ceiling.grounded, "ceiling flags");
    near(ceiling.displacement, {0, 1.999f, 0}, "ceiling stop");
    near(ceiling.normal, {0, -1, 0}, "ceiling normal");
    moving.transform[13] = .08f;
    const auto hover = gpu.move_mesh(moving, std::array{floor}, {}, false);
    const auto snap = gpu.move_mesh(moving, std::array{floor}, {}, true);
    check(!hover.collided && !hover.grounded && snap.grounded && snap.collided, "optional support probe");
    check(snap.obstacle == 0 && snap.triangle == 64 && snap.obstacle_triangle == 0, "support witness");
    near(snap.normal, {0, 1, 0}, "support normal");
    near(hover.displacement, {}, "short probe");
    near(snap.displacement, {0, -.079f, 0}, "ground snap");
    out["vertical"] = {{"ceiling", ceiling.displacement}, {"normal", ceiling.normal},
                       {"hover", hover.displacement}, {"snap", snap.displacement}, {"grounded", snap.grounded}};

    // A radius-two edge turns toward the plane z=-1. Conservative advancement
    // stops within 0.5 mm plus one 1e-5 step of the arc's first intersection.
    CollisionMesh blade;
    blade.vertices = {{0.f, 0.f, 0.f}, {2.f, 0.f, 0.f}, {2.f, 1.f, 0.f}};
    blade.triangles = {{0, 1, 2}};
    const auto rotor = install(7, blade);
    plane.vertices = {{-10.f, -10.f, -1.f}, {10.f, -10.f, -1.f}, {0.f, 10.f, -1.f}};
    const auto wall = install(8, plane);
    const auto turn = gpu.move_mesh(rotor, std::array{wall}, {}, false, 1.5f);
    check(turn.collided && turn.obstacle == 0 && turn.triangle == 0 && turn.obstacle_triangle == 0, "turn witness");
    near(turn.turn, std::asin(.9995f / 2), "limited angular sweep");
    near(turn.displacement, {}, "pivot remains fixed");
    const auto away = gpu.move_mesh(rotor, std::array{wall}, {}, false, -.75f);
    check(!away.collided, "turn away from obstacle");
    near(away.turn, -.75f, "unobstructed turn");
    out["turn"] = {{"limited", turn.turn}, {"away", away.turn}};

    const auto submitted = gpu.submission_count();
    rejects([&] { (void)gpu.move_mesh(rotor, std::array{rotor}, {}, false); });
    rejects([&] { (void)gpu.move_mesh(rotor, std::array{wall}, {}, false, .5f, {}, {0, 2, 0}); });
    check(gpu.submission_count() == submitted, "rejected motion submitted");
    out["submissions"] = submitted;
}
