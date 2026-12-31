#include <CoronaEngine.h>
#include <kernel/execution/read_scope.h>

#include <cmath>
#include <cstdio>

namespace {

int g_failures = 0;
void check(bool condition, const char* what, int line) {
    if (!condition) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++g_failures;
    }
}
#define CHECK(expr) check((expr), #expr, __LINE__)

bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

}  // namespace

int main() {
    using namespace Corona::Sdk;

    const Status engine_status = Engine::instance().initialize();
    CHECK(engine_status == Status::Ok);
    if (engine_status != Status::Ok) return 1;
    Engine& engine = Engine::instance();

    auto scene_result = engine.create_scene();
    CHECK(static_cast<bool>(scene_result));
    if (!scene_result) return 1;
    Scene scene = std::move(scene_result).value();

    CameraDesc desc{};
    corona_camera_desc_default(&desc);
    desc.pose.position = ktm::fvec3{10.0f, 20.0f, 30.0f};
    desc.pose.forward = ktm::fvec3{0.0f, 0.0f, -1.0f};
    desc.pose.fov = 60.0f;
    desc.view.open = true;
    desc.view.width = 1280;
    desc.view.height = 720;
    desc.projection.near_plane = 0.05f;
    desc.projection.far_plane = 500.0f;

    auto camera_result = scene.create_camera(desc);
    CHECK(static_cast<bool>(camera_result));
    if (!camera_result) return 1;
    Camera camera = std::move(camera_result).value();
    CHECK(static_cast<bool>(camera));
    CHECK(scene.camera_count() == 1);
    // 枚举接口：返回场景里所有相机，且与查询接口一致。
    const auto cameras = scene.cameras();
    CHECK(cameras.size() == 1);
    CHECK(cameras.empty() || cameras.front().id().bits == camera.id().bits);

    engine.tick(0.0);
    engine.tick(0.0);

    const auto pose = camera.pose();
    CHECK(near(pose.fov, 60.0f));
    CHECK(near(pose.position.x, 10.0f));
    CHECK(near(pose.position.z, 30.0f));

    const auto view = camera.view();
    CHECK(view.open);
    CHECK(view.width == 1280);
    CHECK(view.height == 720);

    const auto projection = camera.projection();
    CHECK(!projection.mirrored);
    CHECK(near(projection.near_plane, 0.05f));
    CHECK(near(projection.far_plane, 500.0f));

    // Writing one complete pose is one operation.
    Pose moved = pose;
    moved.position = ktm::fvec3{-1.0f, 0.0f, 0.0f};
    const auto cursor = scene.changes_since(0).sequence;
    CHECK(exchange_operation_id("camera-test").empty());
    CHECK(camera.set_pose(moved) == Status::Ok);
    CHECK(exchange_operation_id("") == "camera-test");
    engine.tick(0.0);
    CHECK(near(camera.pose().position.x, -1.0f));

    CHECK(camera.set_projection(Projection{0.1f, 250.0f, true}) == Status::Ok);
    engine.tick(0.0);
    CHECK(camera.projection().mirrored);
    CHECK(camera.set_projection(Projection{-1.0f, 250.0f, false}) == Status::InvalidArgument);
    CHECK(camera.set_view(view) == Status::Ok);
    CHECK(scene.set_active_camera(camera) == Status::Ok);
    const auto updates = scene.changes_since(cursor);
    CHECK(!updates.reset_required && updates.events.size() == 4);
    if (updates.events.size() == 4) {
        for (const auto& event : updates.events) CHECK(event.kind == "CameraChanged");
        CHECK(updates.events[0].operation_id == "camera-test");
        CHECK(updates.events[0].property == "pose");
        CHECK(updates.events[1].property == "projection");
        CHECK(updates.events[2].property == "view");
        CHECK(updates.events[3].property == "active");
    }

    // A destroyed camera invalidates its proxies.
    const auto id = camera.id();
    // Vision settings: reads are snapshot-backed, writes go through the camera command queue.
    const auto initial_vision = camera.vision();
    CHECK(initial_vision.render_mode == "restir");
    CHECK(initial_vision.denoiser == "relax");
    CHECK(initial_vision.denoise);
    VisionSettings vision{};
    CHECK(vision.render_mode == initial_vision.render_mode && vision.denoiser == initial_vision.denoiser &&
          vision.denoise == initial_vision.denoise);
    vision.render_mode = "path_tracing";
    vision.denoiser = "reblur";
    vision.denoise = true;
    {
        Corona::Kernel::State::ReadScope read;
        // No scene enumeration. A pose read also fixes the other camera fields.
        CHECK(near(camera.pose().position.x, -1.0f));
        CHECK(camera.set_vision(vision) == Status::Ok);
        auto resized = view;
        resized.width = 640;
        CHECK(camera.set_view(resized) == Status::Ok);
        CHECK(camera.view().width == view.width);
        CHECK(camera.vision().render_mode == initial_vision.render_mode);
        CHECK(!read.valid());
    }
    CHECK(camera.view().width == 640);
    engine.tick(0.0);
    engine.tick(0.0);
    const auto read_vision = camera.vision();
    CHECK(read_vision.render_mode == "path_tracing");
    CHECK(read_vision.denoiser == "reblur");
    CHECK(read_vision.denoise);

    // Screenshot requests are asynchronous: argument/camera errors are synchronous, the actual
    // capture completes through a promise and is polled via screenshot_state().
    ScreenshotDesc shot{};
    CHECK(!static_cast<bool>(scene.request_screenshot(shot)));  // empty path
    shot.path = "sdk-screenshot-test.png";
    shot.camera = CameraId{0xDEADBEEFu};
    CHECK(!static_cast<bool>(scene.request_screenshot(shot)));  // unknown camera
    shot.camera = camera.id();
    auto request = scene.request_screenshot(shot);
    CHECK(static_cast<bool>(request));
    if (request) {
        const auto state = scene.screenshot_state(request.value());
        CHECK(state.status == Status::NotReady || state.status == Status::Internal);
    }
    CHECK(scene.screenshot_state(ScreenshotId{0}).status == Status::StaleHandle);

    CHECK(scene.destroy_camera(camera) == Status::Ok);
    engine.tick(0.0);
    CHECK(!static_cast<bool>(camera));
    CHECK(scene.camera_count() == 0);
    CHECK(!static_cast<bool>(scene.camera(id)));
    CHECK(scene.destroy_camera(camera) == Status::StaleHandle);

    if (g_failures == 0) std::printf("SdkCameraTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}