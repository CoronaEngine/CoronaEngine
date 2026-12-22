// Exercise the native renderer with its diagnostic readbacks. Slice zero holds
// temporal candidates. Slice one is the spatial result fed back next frame.
#include "vision_restir_scene.h"
#include "base/integral/integrator.h"
#include "base/sensor/sensor.h"
#include "math/transform.h"
#include "render_core/integrator/restir/gi/reservoir.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace vision;

void expect(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

void environment(const char *name, const std::string &value) {
#ifdef _WIN32
    expect(_putenv_s(name, value.c_str()) == 0, "could not set diagnostic environment");
#else
    expect(setenv(name, value.c_str(), 1) == 0, "could not set diagnostic environment");
#endif
}

template<class T>
std::vector<T> read_pixels(const fs::path &file, size_t count) {
    std::vector<T> pixels(count);
    const auto bytes = static_cast<std::streamsize>(count * sizeof(T));
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    if (!input || static_cast<std::streamoff>(input.tellg()) != bytes ||
        !input.seekg(0).read(reinterpret_cast<char *>(pixels.data()), bytes))
        throw std::runtime_error("missing or incomplete native GI readback " + file.string());
    return pixels;
}

// The native codec stores the three FP32 hit-position words without rounding.
// Even when weights or encoded radiance change, a temporal winner must come
// from the preceding spatial output of this exact camera and age by one.
using Winner = std::array<float, 4>;
struct HistoryFrame {
    std::set<Winner> winners;
    std::vector<float4> radiance;
    std::vector<TriangleHit> hits;
    std::vector<GIReservoir> reservoirs;
    unsigned covered{}, moving{};
};

HistoryFrame render(Pipeline &pipeline, const fs::path &capture, const char *label, unsigned frame,
                    const HistoryFrame *previous) {
    std::cout << "GI " << label << " frame=" << frame << std::endl;
    expect(pipeline.frame_index() == frame, "unexpected per-camera sample index");
    expect(pipeline.renderer().integrator()->impl_type() == "rt", "expected the real ReSTIR integrator");
    const auto records = capture / "gi_reservoirs.bin", image = capture / "raw_indirect.f32";
    fs::remove(records);
    fs::remove(image);
    environment("VISION_EVAL_DEBUG_FRAME", std::to_string(frame));
    pipeline.upload_data();
    pipeline.display(1.0 / 60.0);
    expect(pipeline.frame_index() == frame + 1u, "native ReSTIR failed to advance");
    const size_t n = pipeline.pixel_num();
    auto *fb = pipeline.frame_buffer();
    HistoryFrame result;
    result.reservoirs = read_pixels<GIReservoir>(records, 2 * n);
    result.radiance = read_pixels<float4>(image, n);
    result.hits.resize(n);
    std::vector<float2> motion(n);
    pipeline.stream() << fb->cur_visibility_buffer_view(frame).download(result.hits.data())
                      << fb->motion_vectors().download(motion.data()) << synchronize() << ocarina::commit();

    double energy = 0.;
    unsigned reused = 0, spatial = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto &hit = result.hits[i];
        expect(hit.inst_id == 0 || hit.inst_id == 2, "unexpected primary surface");
        const auto &v = motion[i];
        expect(std::isfinite(v.x) && std::isfinite(v.y), "non-finite motion");
        result.covered += hit.inst_id == 2;
        result.moving += std::abs(v.x) > .05f;
        for (unsigned c = 0; c < 3; ++c) {
            const float x = result.radiance[i][c];
            expect(std::isfinite(x) && x >= 0.f, "invalid raw indirect radiance");
            energy += x;
        }
        for (size_t slice = 0; slice < 2; ++slice) {
            const auto &r = result.reservoirs[slice * n + i];
            const auto &pos = r.sample.sp.pos;
            expect(std::isfinite(r.W) && r.W >= 0.f && std::isfinite(pos[0]) &&
                   std::isfinite(pos[1]) && std::isfinite(pos[2]), "invalid native GI reservoir");
            if (!previous)
                expect(r.sample.age == 0.f && (slice || r.C <= 1.f), "first frame retained old GI history");
            if (slice) {
                if (r.C > 0.f) result.winners.insert({pos[0], pos[1], pos[2], r.sample.age + 1.f});
                spatial += r.C > 1.f;
            } else if (r.sample.age > 0.f) {
                expect(previous && previous->winners.contains({pos[0], pos[1], pos[2], r.sample.age}),
                       "temporal winner not found in this camera's preceding spatial output");
                reused += r.W > 0.f;
            }
        }
    }
    std::cout << "GI pixels=" << n << " reused=" << reused << " merged=" << spatial
              << " covered=" << result.covered << " moving=" << result.moving
              << " mean=" << energy / (3 * n) << '\n';
    expect(energy > 0. && spatial > 0, "expected nonzero indirect light and spatial reuse");
    if (previous) expect(reused > 0, "no weighted temporal winners on a continuous frame");
    return result;
}

void run(const fs::path &root) {
    const auto capture = root / "capture";
    environment("VISION_DISABLE_DENOISER", "1");
    environment("VISION_RESTIR_PRIMARY_JITTER", "0");
    environment("VISION_EVAL_GI_STORAGE_DEBUG", "1");
    environment("VISION_EVAL_DEBUG_FRAMES", "");
    environment("VISION_EVAL_DEBUG_DIR", capture.string());
    std::ofstream(root / "receiver.obj") << "v -4 -4 -1\nv 4 -4 -1\nv 0 4 -1\nvn 0 0 1\nf 1//1 2//1 3//1\n";
    std::ofstream(root / "bounce.obj") << "v -4 -4 1\nv 0 4 1\nv 4 -4 1\nvn 0 0 -1\nf 1//1 2//1 3//1\n";
    std::ofstream(root / "panel.obj") <<
        "v -0.12 -1 -0.5\nv 0.12 -1 -0.5\nv 0.12 1 -0.5\nv -0.12 1 -0.5\nvn 0 0 1\n"
        "f 1//1 2//1 3//1\nf 1//1 3//1 4//1\n";
    auto scene = Corona::Tests::restir_test_scene(false, true);
    scene["pipeline"]["param"]["frame_buffer"]["param"]["resolution"] = {32, 24};
    scene["render"]["integrator"]["param"]["indirect"]["backend"] = "restir_gi";
    auto &shapes = scene["scene"]["shapes"];
    auto shape = shapes[0];
    shape["param"]["fn"] = "bounce.obj";
    shapes.push_back(shape);
    shape["param"]["fn"] = "panel.obj";
    shape["param"]["material"] = "panel";
    shapes.push_back(shape);
    auto panel = scene["scene"]["materials"][0];
    panel["name"] = "panel";
    panel["param"]["color"] = {.04f, .04f, .04f};
    scene["scene"]["materials"].push_back(panel);
    auto p = Corona::Tests::make_vision_test_pipeline(scene, root);
    auto &pipeline = *p;
    pipeline.frame_buffer()->set_enable_accumulation(false);
    pipeline.prepare();
    pipeline.frame_buffer()->prepare_view_texture();
    if (const char *reason = pipeline.renderer().integrator()->render_incompatibility())
        throw std::runtime_error(reason);
    expect(pipeline.scene().instances().size() == 3, "expected receiver, bounce surface and panel");
    auto move_panel = [&](float x) {
        auto &world = pipeline.scene();
        world.instances()[2]->set_o2w(ocarina::translation<H>(x, 0.f, 0.f));
        world.update_geometry_instances();
        world.geometry().update_dynamic_geometry(pipeline.stream(), {}, true);
        pipeline.invalidate_dynamic_geometry();
    };
    move_panel(1.f);
    const auto first = render(pipeline, capture, "first", 0, nullptr);
    const auto stable = render(pipeline, capture, "stationary", 1, &first);
    expect(!stable.covered && !stable.moving, "stationary receiver changed");
    expect(pipeline.create_view_context(42, pipeline.resolution()), "second camera creation failed");
    pipeline.frame_buffer()->set_enable_accumulation(false);
    pipeline.scene().sensor()->set_position(make_float3(.13f, 0.f, 0.f));
    const auto other = render(pipeline, capture, "other camera", 0, nullptr);
    render(pipeline, capture, "other camera history", 1, &other);
    expect(pipeline.activate_view_context(0), "original camera lost");
    const auto resumed = render(pipeline, capture, "original camera", 2, &stable);
    expect(!resumed.moving, "switching cameras leaked motion into the original view");
    pipeline.scene().sensor()->set_position(make_float3(.04f, 0.f, 0.f));
    const auto pan = render(pipeline, capture, "camera motion", 3, &resumed);
    expect(pan.moving == pipeline.pixel_num(), "camera translation did not move the receiver");

    // The new panel is much darker than the receiver, so even the fallback
    // matching pass must reject receiver history at newly covered pixels.
    move_panel(.04f);
    const auto covered = render(pipeline, capture, "occlusion", 4, &pan);
    expect(covered.covered > 0 && covered.moving == covered.covered, "missing moving occluder");
    for (size_t i = 0; i < covered.hits.size(); ++i)
        if (covered.hits[i].inst_id == 2)
            expect(covered.reservoirs[i].C <= 1.f && covered.reservoirs[i].sample.age == 0.f,
                   "panel inherited receiver history");
    move_panel(.065f);
    const auto moved = render(pipeline, capture, "rigid motion", 5, &covered);
    expect(moved.covered && moved.moving == moved.covered, "only the rigid panel should move");
    move_panel(1.f);
    const auto exposed = render(pipeline, capture, "disocclusion", 6, &moved);
    expect(!exposed.covered && !exposed.moving, "stationary receiver did not reappear");
    // Permutation reads at most three pixels away. Interior pixels have no
    // possible matching receiver in the preceding frame.
    const auto size = pipeline.resolution();
    unsigned interior = 0;
    for (unsigned y = 0; y < size.y; ++y) for (unsigned x = 3; x + 3 < size.x; ++x) {
        const auto i = y * size.x + x;
        if (moved.hits[i - 3].inst_id == 2 && moved.hits[i + 3].inst_id == 2) {
            expect(exposed.reservoirs[i].C <= 1.f && exposed.reservoirs[i].sample.age == 0.f,
                   "disoccluded receiver inherited panel history");
            ++interior;
        }
    }
    expect(interior > 0, "no disocclusion interior tested");
    pipeline.scene().sensor()->set_position(make_float3(0.f));
    pipeline.invalidate();
    const auto restarted = render(pipeline, capture, "reset", 0, nullptr);
    for (size_t i = 0; i < first.radiance.size(); ++i) for (unsigned c = 0; c < 3; ++c)
        expect(std::abs(first.radiance[i][c] - restarted.radiance[i][c]) < 1e-6f,
               "reset did not reproduce the original GI image");
    render(pipeline, capture, "restored history", 1, &restarted);
    // Resize without an explicit invalidate so this exercises GI's own reset.
    pipeline.change_resolution(make_uint2(29u, 19u));
    expect(pipeline.pixel_num() == 29u * 19u, "resolution did not change");
    const auto resized = render(pipeline, capture, "odd size", pipeline.frame_index(), nullptr);
    render(pipeline, capture, "odd size history", pipeline.frame_index(), &resized);
}
} // namespace

int main() {
    const auto root = std::filesystem::temp_directory_path() /
        ("corona_gi_history_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        expect(std::filesystem::create_directory(root), "could not create unique GI fixture");
        static ocarina::Device device;
        vision::Global::instance().set_device(&device);
        run(root);
        std::filesystem::remove_all(root);
        std::cout << "PASS: native GI temporal and spatial reuse, two cameras, motion, occlusion, reset and resize\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << "\nPreserved fixture " << root.string() << '\n';
        return 1;
    }
}
