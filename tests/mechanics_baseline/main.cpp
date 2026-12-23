#include "mechanics_internal.h"
#include "../horizon_baseline/timing/flush.h"
#ifdef near
#undef near  // Windows defines this token as a legacy pointer qualifier.
#endif
#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace Corona::Systems;
namespace perf = Corona::Systems::GpuPerformance;
using Json = nlohmann::json;
using Vec3 = std::array<float, 3>;
using Skin = GpuSkinningPipeline;
using Rigid = GpuRigidIntegrationPipeline;
using Floor = GpuFloorSleepPipeline;
using Solver = GpuContactSolverPipeline;
using Broad = GpuBroadphasePipeline;
using Collision = GpuCollisionPipeline;

constexpr Skin::Matrix identity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
constexpr std::array<unsigned, 9> counts{0, 1, 7, 8, 9, 63, 64, 65, 513};

void check(bool condition, const std::string& detail) {
    if (!condition) throw std::runtime_error(detail);
}

void near(float actual, float expected, const std::string& label) {
    if (!std::isfinite(actual) || std::abs(actual - expected) > 2e-5f * (1.0f + std::abs(expected)))
        throw std::runtime_error(label + ": got " + std::to_string(actual) +
                                 ", expected " + std::to_string(expected));
}

template<std::size_t N>
void near(const std::array<float, N>& actual, const std::array<float, N>& expected, const std::string& label) {
    for (std::size_t i = 0; i < N; ++i) near(actual[i], expected[i], label + "[" + std::to_string(i) + "]");
}

template<class F>
void rejects(F&& action) {
    try { action(); }
    catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("invalid input did not raise invalid_argument");
}

void skinning(Json& out) {
    using Corona::Resource::Vertex;
    using Corona::Resource::BoneWeights;
    Skin gpu;
    Skin::Matrix matrix = identity;
    matrix[0] = 2;
    matrix[5] = 0.5f;
    matrix[12] = 3;
    matrix[13] = -1;
    matrix[14] = 4;
    const std::array palette{matrix, identity};
    for (auto n : counts) {
        std::vector<Vertex> vertices(n);
        std::vector<BoneWeights> weights(n);
        for (unsigned i = 0; i < n; ++i) {
            vertices[i] = {{float(i), float(i % 13), -float(i % 7)}, {1, 1, 0}, {0.25f, 0.75f}};
            // The last slot in each group keeps its bind pose, including the original normal.
            weights[i].ids = i % 3 == 2 ? std::array{-1, 9, 1, 0} : std::array{0, 1, -1, 9};
            weights[i].weights = i % 3 == 2 ? std::array{1.f, 2.f, 0.f, -1.f} : std::array{3.f, 1.f, 5.f, 3.f};
        }
        Skin::Request req;
        req.key = n + 1;
        req.revision = 1;
        req.vertices = vertices;
        req.weights = weights;
        req.reuse_unchanged = true;
        const auto before = gpu.submission_count();
        const auto result = gpu.update(std::span(&req, 1), palette).at(0);
        check(gpu.submission_count() == before + (n != 0) && result.pose_changed == (n != 0), "skin submission");
        check(result.vertices.size() == n * sizeof(Vertex), "skin readback size");
        if (!n) continue;
        Vec3 lo{}, hi{};
        lo.fill(std::numeric_limits<float>::max());
        hi.fill(std::numeric_limits<float>::lowest());
        for (unsigned i = 0; i < n; ++i) {
            Vertex actual;
            std::memcpy(&actual, result.vertices.data() + sizeof(Vertex) * i, sizeof(Vertex));
            auto expected = vertices[i];
            if (i % 3 != 2) {
                auto& p = expected.position;
                p = {1.75f * p[0] + 2.25f, 0.625f * p[1] - 0.75f, p[2] + 3};
                const float length = std::hypot(0.625f, 1.75f);
                expected.normal = {0.625f / length, 1.75f / length, 0};
            }
            near(actual.position, expected.position, "skin position");
            near(actual.normal, expected.normal, "inverse-transpose normal");
            near(actual.tex_coords, expected.tex_coords, "skin UV");
            for (unsigned a = 0; a < 3; ++a) {
                lo[a] = std::min(lo[a], expected.position[a]);
                hi[a] = std::max(hi[a], expected.position[a]);
            }
        }
        near(result.min_xyz, lo, "reduced minimum");
        near(result.max_xyz, hi, "reduced maximum");
        const auto cached = gpu.update(std::span(&req, 1), palette).at(0);
        check(!cached.pose_changed && result.pose_revision == cached.pose_revision &&
              cached.vertices == result.vertices && gpu.submission_count() == before + 1, "skin cache miss");
        out["bounds"].push_back({{"n", n}, {"min", result.min_xyz}, {"max", result.max_xyz}});
    }
    out["submissions"] = gpu.submission_count();
}

void rigid(Json& out) {
    Rigid gpu;
    Rigid::VelocityParams params;
    params.dt = 1.f / 60;
    params.gravity = {0, -6, 0};
    params.rot_damping_factor = 1;
    params.max_linear_speed = 5;
    for (auto n : counts) {
        std::vector<Rigid::VelocityInput> inputs(n);
        for (unsigned i = 0; i < n; ++i) {
            auto& v = inputs[i];
            v.velocity = {6, 0, 8};
            v.angular_velocity = {0, 1, 2};
            v.linear_lock = 1;
            v.angular_lock = 4;
            v.sleeping = i % 4 == 1 || i % 4 == 2;
            v.reset_velocity = i % 4 == 2;
            if (i % 4 == 3) v.damping = 0.25f;
        }
        const auto before = gpu.submission_count();
        auto results = gpu.update_velocities(inputs, params);
        check(results.size() == n && gpu.submission_count() == before + (n != 0), "rigid submission");
        for (unsigned i = 0; i < n; ++i) {
            const float scale = 5.f / std::sqrt(100.01f);
            const std::array<Vec3, 4> linear{{{0, -0.1f * scale, 8 * scale}, {6, 0, 8}, {}, {0, -0.1f, 2}}};
            const std::array<Vec3, 4> angular{{{0, 1, 0}, {0, 1, 2}, {}, {0, 0.9f, 0}}};
            near(results[i].velocity, linear[i % 4], "velocity");
            near(results[i].angular_velocity, angular[i % 4], "angular velocity");
        }
        if (n) out["last_velocity"].push_back({{"n", n}, {"linear", results.back().velocity},
                                                {"angular", results.back().angular_velocity}});
    }
    std::array<Rigid::PoseInput, 2> p{};
    p[0].velocity = {2, 3, 4};
    p[0].correction = {1, 2, 3};
    p[0].linear_lock = 2;
    p[0].angular_velocity = {0, 0, 4};
    p[1].advance = false;
    p[1].orientation[3] = -2;
    auto poses = gpu.integrate_poses(p, 0.5f);
    near(poses.at(0).position, {2, 0, 5}, "locked pose");
    near(poses.at(0).orientation, {0, 0, std::sqrt(0.5f), std::sqrt(0.5f)}, "pose normalization");
    near(poses.at(1).orientation, p[1].orientation, "paused pose");
    const auto before = gpu.submission_count();
    rejects([&] { (void)gpu.integrate_poses(p, -1); });
    check(gpu.submission_count() == before, "rejected pose submitted");
    out["orientation"] = poses[0].orientation;
    out["submissions"] = before;
}

void broadphase(Json& out) {
    constexpr unsigned page = 64;
    Broad gpu({page});
    for (auto n : {0u, 1u, 64u, 65u, 66u}) {
        std::vector<Broad::Body> boxes(n);
        std::vector<std::uint32_t> indices(n);
        std::iota(indices.begin(), indices.end(), 0u);
        std::vector<Broad::Pair> expected;
        for (unsigned i = 0; i < n; ++i) {
            boxes[i] = {{float(i), 0, 0}, {float(i + 1), 1, 1}};
            if (i) expected.push_back({i - 1, i});
        }
        if (n) indices.push_back(0);
        const Broad::Scene scene{indices};
        const auto before = gpu.submission_count();
        auto pairs = gpu.pairs(boxes, std::span(&scene, 1));
        check(pairs == expected, "inclusive touching pair sequence");
        const auto submissions = gpu.submission_count() - before;
        check(submissions == (n <= 1 ? 0 : 1 + (expected.size() + page - 1) / page), "pair page count");
        out["pages"].push_back({{"bodies", n}, {"pairs", pairs.size()}, {"submissions", submissions}});
    }
    const std::array<Broad::Body, 3> overlapping{};
    const std::array ids{2u, 1u, 0u, 2u};
    const Broad::Scene duplicate{ids};
    auto pairs = gpu.pairs(overlapping, std::array{duplicate, duplicate});
    check(pairs == std::vector<Broad::Pair>{{0, 1}, {0, 2}, {1, 2}}, "scene deduplication");
    const auto before = gpu.submission_count();
    rejects([&] { (void)gpu.pairs({}, std::span(&duplicate, 1)); });
    check(gpu.submission_count() == before, "invalid scene submitted");
    out["unique"] = pairs;
    out["submissions"] = before;
}

void contact_solver(Json& out) {
    Solver gpu;
    // One contact per island. The 65th island forces a second reduction level.
    std::vector<Solver::Body> bodies(130);
    std::vector<Solver::Contact> contacts(65);
    for (unsigned i = 0; i < contacts.size(); ++i) {
        auto& c = contacts[i];
        c.a = 2 * i;
        c.b = c.a + 1;
        c.normal = {1, 0, 0};
        bodies[c.a].velocity[0] = 1;
        bodies[c.b].velocity[0] = -1;
        bodies[c.a].restitution = bodies[c.b].restitution = 1;
    }
    auto solved = gpu.solve(bodies, contacts, {});
    check(solved.iterations == 2 && solved.contacts.size() == contacts.size(), "elastic pair convergence");
    for (unsigned i = 0; i < contacts.size(); ++i) {
        near(solved.bodies.at(2 * i).velocity, {-1, 0, 0}, "elastic A");
        near(solved.bodies.at(2 * i + 1).velocity, {1, 0, 0}, "elastic B");
        near(solved.contacts[i].accumulated_j, 2, "normal impulse");
    }
    check(gpu.submission_count() == 1, "solver submission");
    out = {{"islands", contacts.size()}, {"iterations", solved.iterations},
           {"impulse", solved.contacts.back().accumulated_j}, {"submissions", gpu.submission_count()}};
}

void floor_response(Json& out) {
    Floor gpu;
    std::array<Floor::Velocity, 3> input{};
    input[0].velocity = input[1].velocity = {0, -2, 0};
    gpu.begin(input);
    std::array<Floor::FloorInput, 2> floor{};
    floor[1].body = 1;
    for (auto& row : floor) row.bottom = -0.25f;
    Floor::FloorParams params;
    params.floor_eps = 0;
    params.restitution = 0.5f;
    params.dt = 1.f / 60;
    auto contacts = gpu.evaluate_floor(floor, params);
    check(contacts.at(0).contact && contacts.at(1).contact, "floor candidates");
    near(contacts[0].delta_y, 0.25f, "floor correction");
    gpu.commit_floor(std::array<std::uint8_t, 2>{1, 0});
    auto result = gpu.finish_sleep(std::array<Floor::SleepInput, 3>{}, {.dt = 0.5f});
    near(result.at(0).velocity[1], 1, "accepted rebound");
    near(result.at(1).velocity[1], -2, "rejected rebound");
    check(result.at(2).sleeping && result.at(2).was_awake, "sleep transition");
    check(gpu.submission_count() == 4, "floor submissions");
    out = {{"accepted_vy", result[0].velocity[1]}, {"rejected_vy", result[1].velocity[1]},
           {"sleeping", result[2].sleeping}, {"submissions", gpu.submission_count()}};
}

void resident_batch(Json& out) {
    Floor floor;
    Rigid rigid;
    GpuSubmissionBatch batch;
    floor.begin_resident(std::array<std::uint64_t, 2>{41, 42}, &batch);
    const std::array<Rigid::VelocityInput, 2> metadata{};
    Rigid::VelocityParams params;
    params.dt = 0.25f;
    params.gravity = {0, -8, 0};
    auto velocity = rigid.update_velocities_device(metadata, floor.initial_velocities(), params, &batch);
    floor.set_velocities(velocity, &batch);
    check(batch.submission_count() == 0, "premature resident submission");
    const std::array<Floor::ResidentSleepInput, 2> flags{};
    const auto state = floor.finish_sleep_resident(flags, {.dt = params.dt}, &batch);
    check(!state.at(0).sleeping && !state.at(1).sleeping, "moving body fell asleep");
    check(batch.submission_count() == 1 && batch.wait_count() == 1, "resident batch boundary");
    floor.begin_resident(std::array<std::uint64_t, 2>{42, 43}, &batch);
    std::array<Rigid::ResidentPoseInput, 2> poses{};
    poses[1].velocity_index = 1;
    auto result = rigid.predict_poses_from_velocities(poses, floor.initial_velocities(), 0.5f, &batch);
    near(result.at(0).position, {0, -1, 0}, "remapped survivor");
    near(result.at(1).position, {0, 0, 0}, "new identity");
    check(batch.submission_count() == 2 && batch.wait_count() == 2 && !batch.flush(), "resident flush count");
    check(!rigid.submission_count() && !floor.submission_count(), "unexpected separate submissions");

    // Reverse solver order, then scatter to floor order with one projected velocity.
    Solver solver;
    std::array<Solver::Body, 2> bodies{};
    const std::array mapping{1u, 0u};
    (void)solver.solve_from_velocities(bodies, {}, {}, floor.initial_velocities(), mapping);
    auto snapshot = rigid.integrate_poses_from_velocities(poses, solver.velocity_view(), 0.5f);
    near(snapshot.at(0).pose.position, {0, 0, 0}, "solver gather new");
    near(snapshot.at(1).pose.position, {0, -1, 0}, "solver gather survivor");
    near(snapshot[1].velocities.velocity, {0, -2, 0}, "solver velocity snapshot");
    poses[1].pose.linear_lock = 2;
    auto scattered = rigid.integrate_poses_to_velocities(
        poses, solver.velocity_view(), floor.velocity_target(), mapping, 0.5f);
    near(scattered.at(1).position, {0, 0, 0}, "projected pose");
    const auto state_after = floor.readback_velocities();
    near(state_after.at(0).velocity, {0, 0, 0}, "projected floor velocity");
    out = {{"survivor", result[0].position}, {"new", result[1].position},
           {"gather", snapshot[1].velocities.velocity}, {"scatter", state_after[0].velocity},
           {"batch_submissions", batch.submission_count()}, {"batch_waits", batch.wait_count()},
           {"submissions", batch.submission_count() + rigid.submission_count() +
                           solver.submission_count() + floor.submission_count()}};
}

void collision(Json& out) {
    MechanicsInternal::CollisionMesh mesh;
    mesh.vertices = {{-1.f, 0.f, -1.f}, {0.f, 0.f, 1.f}, {1.f, 0.f, -1.f}};
    mesh.triangles = {{0, 1, 2}};
    MechanicsInternal::TriangleOctree octree;
    octree.build(mesh.vertices, mesh);
    Collision gpu;
    gpu.set_mesh(1, 1, mesh, octree);
    gpu.set_mesh(2, 1, mesh, octree);
    const Collision::Instance platform{1, identity};
    const auto before = gpu.ground(std::array{
        Collision::GroundQuery{platform, {0, 1, 0}, 2},
        Collision::GroundQuery{platform, {0, 1, 0}, 0.25f},
        Collision::GroundQuery{platform, {4, 1, 0}, 2}});
    check(before.at(0).found && !before.at(1).found && !before.at(2).found, "ground hit/drop/XZ");
    near(before[0].height, 0, "initial floor height");
    near(before[0].normal, {0, 1, 0}, "ground normal");
    gpu.snapshot_ground(std::array<std::uint64_t, 1>{1});

    Skin skin;
    std::array<Corona::Resource::Vertex, 3> vertices{};
    std::array<Corona::Resource::BoneWeights, 3> weights{};
    for (unsigned i = 0; i < 3; ++i) {
        auto p = mesh.vertices[i];
        vertices[i].position = {p.x, p.y, p.z};
        weights[i].add_influence(0, 1);
    }
    Skin::Request req;
    req.key = 1;
    req.vertices = vertices;
    req.weights = weights;
    req.readback = false;
    auto matrix = identity;
    matrix[13] = 0.5f;
    const auto pose = skin.update(std::span(&req, 1), std::span(&matrix, 1)).at(0);
    check(pose.vertices.empty() && pose.output && pose.pose_revision != 0, "device-only skin");
    const Collision::VertexSource source{pose.output, 0, 3, identity, pose.pose_revision};
    const Collision::VertexUpdate update{1, std::span(&source, 1), 1.f / 60};
    gpu.update_vertices(std::span(&update, 1), false);
    auto current = gpu.ground(std::array{
        Collision::GroundQuery{platform, {0, 1, 0}, 2, false},
        Collision::GroundQuery{platform, {0, 1, 0}, 2, true}});
    check(current.at(0).found && current.at(1).found, "missing deformed or snapshot ground");
    near(current[0].height, 0.5f, "live floor height");
    near(current[1].height, 0, "snapshot floor height");
    const std::array query{Collision::VertexQuery{platform, {0, 0, 0}}};
    auto sample = gpu.sample_vertices(query).at(0);
    near(sample.lowest_world[1], 0.5f, "lowest animated vertex");
    near(sample.surface_velocity, {0, 0, 0}, "initial surface");

    Collision::Instance other{2, identity};
    other.transform[13] = 0.51f;
    const Collision::Pair pair{platform, other};
    auto contact = gpu.contacts(std::span(&pair, 1)).at(0);
    check(contact.has_contact, "nearby parallel triangles should be in contact");
    near(contact.penetration, -0.01f, "contact margin");
    const auto submitted = gpu.submission_count();
    check(gpu.contacts(std::span(&pair, 1)).at(0).has_contact && gpu.submission_count() == submitted, "contact cache");
    other.transform[13] = 1.5f;
    check(!gpu.contacts(std::array{Collision::Pair{platform, other}}).at(0).has_contact, "separated triangles");
    matrix[13] = 1.0f;
    const auto next = skin.update(std::span(&req, 1), std::span(&matrix, 1)).at(0);
    check(next.pose_revision != pose.pose_revision, "stale revision after bone movement");
    const std::array sources{Collision::VertexSource{next.output, 0, 3, identity, next.pose_revision}};
    gpu.update_vertices(1, sources, 1.f / 60);
    const auto moving = gpu.sample_vertices(query).at(0);
    near(moving.surface_velocity, {0, 30, 0}, "moving surface");
    const auto before_reuse = gpu.submission_count();
    gpu.update_vertices(1, sources, 1.f / 60);
    check(gpu.submission_count() == before_reuse, "stationary pose resubmitted");
    near(gpu.sample_vertices(query).at(0).surface_velocity, {0, 0, 0}, "stationary surface");
    out = {{"current", current[0].height}, {"snapshot", current[1].height}, {"normal", before[0].normal},
           {"surface_velocity", moving.surface_velocity},
           {"gap", contact.penetration}, {"triangles", {contact.triangle_a, contact.triangle_b}},
           {"submissions", gpu.submission_count() + skin.submission_count()}};
}


// The extended suite runs on both versions without changing the frozen
// seven cases or their submission, readback and timing boundaries.
void palette_cases(Json& out) {
    Skin skin;
    std::array<Corona::Resource::Vertex, 65> vertices{};
    std::array<Corona::Resource::BoneWeights, 65> weights{};
    for (unsigned i = 0; i < vertices.size(); ++i) {
        vertices[i] = {{float(i), 2, 3}, {1, 0, 0}, {.125f, .25f}};
        weights[i].ids = {0, 1, 2, 3};
        weights[i].weights = {.25f, .25f, .25f, .25f};
    }
    std::array<Skin::Request, 2> requests{};
    for (unsigned i = 0; i < 2; ++i) {
        requests[i].key = i + 1;
        requests[i].revision = 1;
        requests[i].vertices = vertices;
        requests[i].weights = weights;
        requests[i].reuse_unchanged = true;
    }
    std::array<Skin::Matrix, 1> first{identity};
    first[0][0] = -2.f;
    first[0][12] = 1.f;
    std::array second{identity, identity, identity, identity};
    for (unsigned i = 0; i < second.size(); ++i) second[i][13] = float(i * 2);
    const std::array batches{
        Skin::Batch{std::span(requests).first(1), first},
        Skin::Batch{std::span(requests).last(1), second}};
    auto results = skin.update_batch(batches);
    auto last = [](const Skin::Result& result) {
        Corona::Resource::Vertex v;
        check(result.vertices.size() == 65 * sizeof(v), "packed vertices");
        std::memcpy(&v, result.vertices.data() + 64 * sizeof(v), sizeof(v));
        near(v.tex_coords[0], .125f, "u preserved");
        near(v.tex_coords[1], .25f, "v preserved");
        return v;
    };
    const auto mirrored = last(results.at(0));
    near(mirrored.position[0], -127.f, "single bone with three invalid indices");
    near(mirrored.normal[0], -1.f, "reflected inverse transpose");
    near(last(results.at(1)).position[1], 5.f, "four bones in second palette");
    const auto revision = results[1].pose_revision;
    second[3][13] += 4.f;
    results = skin.update_batch(batches);
    check(!results.at(0).pose_changed && results.at(1).pose_changed &&
          results[1].pose_revision != revision, "pose cache not isolated");
    near(last(results[1]).position[1], 6.f, "new palette");
    out = {{"min", results[0].min_xyz}, {"max", results[1].max_xyz},
           {"submissions", skin.submission_count()}};
}

#include "rigid_cases.h"
#include "constraint_cases.h"
#include "motion_cases.h"
#include "steady.h"

Json counters() {
    Json stages = Json::object();
    for (const auto& [stage, s] : perf::snapshot()) {
        stages[stage] = {{"calls", s.calls}, {"commits", s.commit_calls}, {"waits", s.wait_calls},
                         {"dispatches", s.dispatches}, {"upload_bytes", s.upload_bytes},
                         {"readback_bytes", s.readback_bytes}, {"device_copy_bytes", s.device_copy_bytes},
                         {"work_items", s.work_items}, {"host_inclusive_ms", s.wall_ms},
                         {"host_commit_ms", s.commit_ms}, {"host_wait_ms", s.wait_ms}};
    }
    return stages;
}
}  // namespace

int main(int argc, char** argv) {
    const bool extended = argc == 3 && std::string_view(argv[2]) == "--extended";
    const bool steady = argc == 3 && std::string_view(argv[2]) == "--steady";
    if (argc != 2 && !extended && !steady) {
        std::cerr << "Usage: mechanics_baseline <report.json> [--extended|--steady]\n";
        return 2;
    }
    const perf::Capture capture;
    Json report = {{"schema", 1}, {"engine", ENGINE_HEAD}, {"horizon", HORIZON_HEAD},
                   {"config", BUILD_CONFIG}, {"passed", true}, {"complete", false}};
    auto save = [&] {
        std::ofstream file(argv[1]);
        file << report.dump(2) << '\n';
        file.close();
        if (!file) throw std::runtime_error("failed writing result JSON");
    };
    auto run = [&](const char* name, auto test) {
        std::cout << "Running " << name << std::endl;
        perf::reset();
        Json& row = report["cases"][name];
        const auto start = std::chrono::steady_clock::now();
        try {
            test(row["outputs"]);
            row["passed"] = true;
        } catch (const std::exception& error) {
            row["passed"] = false;
            report["passed"] = false;
            row["failure"] = error.what();
            std::cerr << name << " failed: " << error.what() << std::endl;
        }
        row["host_total_ms"] = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count();
        row["profile"] = counters();
        save();
    };
    save();
    if (steady) {
        report["suite"] = "steady";
        run("steps", steady_steps);
    } else if (extended) {
        report["suite"] = "extended";
        run("palettes", palette_cases);
        run("resident_history", rigid_cases);
        run("constraints", constraint_cases);
        run("motion", motion_cases);
    } else {
        run("skinning", skinning);
        run("rigid", rigid);
        run("broadphase", broadphase);
        run("solver", contact_solver);
        run("floor", floor_response);
        run("resident_batch", resident_batch);
        run("collision", collision);
    }
    flush_gpu_timestamps();
    report["complete"] = true;
    save();
    return report["passed"].get<bool>() ? 0 : 1;
}
