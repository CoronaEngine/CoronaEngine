#include "mechanics_internal.h"
#include "gpu_collision.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace Corona::Systems {
struct GpuCollisionInstanceTest {
    using Pipeline = GpuCollisionPipeline;
    using Source = Pipeline::VertexSource;
    using Update = Pipeline::VertexUpdate;
    using Mesh = MechanicsInternal::CollisionMesh;
    using Tree = MechanicsInternal::TriangleOctree;

    static void require(bool condition, const char* message) {
        if (!condition) throw std::runtime_error(message);
    }
    static Mesh plane(float y) {
        using MechanicsInternal::make_fvec3;
        Mesh mesh;
        mesh.vertices = {make_fvec3(-1, y, -1), make_fvec3(-1, y, 1),
                         make_fvec3(1, y, 1), make_fvec3(1, y, -1)};
        mesh.triangles = {{0, 1, 2}, {0, 2, 3}};
        mesh.total_vertex_count = 4;
        return mesh;
    }
    static Source source(float y, std::uint64_t revision) {
        std::array<std::array<float, 8>, 4> data{};
        const auto mesh = plane(y);
        for (std::size_t i = 0; i < data.size(); ++i) {
            const auto& p = mesh.vertices[i];
            data[i] = {p.x, p.y, p.z};
        }
        Source s;
        s.buffer = HardwareBuffer(4, sizeof(data[0]), HardwareBuffer::Usage::StorageBuffer);
        require(s.buffer.copyFromData(data.data(), sizeof(data)), "upload skin positions");
        s.vertex_count = 4;
        s.revision = revision;
        return s;
    }
    static void run() {
        Pipeline gpu;
        auto mesh = plane(0);
        Tree tree;
        tree.build(mesh.vertices, mesh);
        auto attach = [&](std::uint64_t key) {
            gpu.set_mesh_impl(key, 42, mesh, tree, /*share_model=*/true);
        };
        auto instance = [](std::uint64_t key) { return Pipeline::Instance{key, Source{}.transform}; };
        auto check_height = [&](std::uint64_t key, float y, bool snapshot = false) {
            const Pipeline::GroundQuery q{instance(key), {.25f, 20.f, .5f}, 25.f, snapshot};
            const auto hit = gpu.ground(std::span(&q, 1)).front();
            require(hit.found && std::abs(hit.height - y) < 1.e-5f, "shared topology changed another ground");
        };

        attach(1);
        attach(2);
        attach(3);
        const std::array<std::uint64_t, 2> alive{2, 3};
        gpu.retain(alive); // The creator never submitted its pending uploads.
        check_height(3, 0);
        auto a = source(2, 1), b = source(4, 1);
        std::array<Update, 2> updates{{{2, std::span(&a, 1), .5f}, {3, std::span(&b, 1), .5f}}};
        gpu.update_vertices(updates, false);
        check_height(2, 2);
        check_height(3, 4);
        gpu.snapshot_ground(alive);
        a = source(3, 2);
        gpu.update_vertices(updates);
        check_height(2, 3);
        check_height(2, 2, true);
        check_height(3, 4);
        const std::array<Pipeline::VertexQuery, 2> queries{{{instance(2), {}}, {instance(3), {}}}};
        const auto results = gpu.sample_vertices(queries);
        require(std::abs(results[0].surface_velocity[1] - 2.f) < 1.e-5f &&
                std::abs(results[1].surface_velocity[1]) < 1.e-5f, "shared pose history or stale velocity");
        const auto submissions = gpu.submission_count();
        gpu.update_vertices(updates);
        require(submissions == gpu.submission_count(), "unchanged actors resubmitted");
        // Partial edits must preserve the other three vertices of this
        // actor, including after exchanging full pose buffers.
        auto patch = source(5, 3);
        patch.vertex_count = 1;
        gpu.update_vertices(2, std::span(&patch, 1), .5f);
        const auto partial = gpu.sample_vertices(queries);
        require(std::abs(partial[0].lowest_world[1] - 3.f) < 1.e-5f &&
                std::abs(partial[1].lowest_world[1] - 4.f) < 1.e-5f, "partial pose lost unchanged vertices");
        gpu.update_vertices(updates);
        attach(1);
        check_height(1, 0);
        check_height(2, 3);

        // Public revisions need not be unique across keys.
        auto other = plane(6);
        gpu.set_mesh(4, 42, other, tree);
        check_height(4, 6);
        check_height(3, 4);
        gpu.retain({});
        mesh = plane(7);
        attach(2);
        check_height(2, 7);

        // Cross a full 128-row dispatch and test its short tail. Each
        // segment can use the same source positions as a different actor.
        std::array<Source, 130> inputs;
        std::array<Update, 130> crowd;
        for (unsigned j = 0; j < inputs.size(); ++j) {
            attach(100 + j);
            inputs[j] = j >= 128 ? b : a;
            inputs[j].transform[13] = j == 129 ? 2.f : 1.f;
            crowd[j] = Update{100u + j, std::span(&inputs[j], 1), .5f};
        }
        gpu.update_vertices(crowd, false);
        check_height(100, 4);
        check_height(227, 4);
        check_height(228, 5);
        check_height(229, 6);
        check_height(2, 7);
    }
};
} // namespace Corona::Systems

int main() {
    try {
        Corona::Systems::GpuCollisionInstanceTest::run();
        std::puts("PASS: shared bind meshes keep independent positions, snapshots and velocities");
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
