#include <corona/sdk/corona_sdk.h>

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

bool near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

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

    // ---- environment -----------------------------------------------------------------
    EnvironmentDesc env{};
    corona_environment_desc_default(&env);
    env.sun_intensity = 3.5f;
    env.gravity = ktm::fvec3{0.0f, -3.0f, 0.0f};
    env.floor_y = -1.0f;

    CHECK(scene.set_environment(env) == Status::Ok);
    engine.tick(0.0);
    engine.tick(0.0);

    const auto read_back = scene.environment();
    CHECK(near(read_back.sun_intensity, 3.5f));
    CHECK(near(read_back.gravity.y, -3.0f));
    CHECK(near(read_back.floor_y, -1.0f));

    // ---- audio -----------------------------------------------------------------------
    // A path that does not exist must fail loudly instead of minting a handle.
    SoundDesc missing{};
    corona_sound_desc_default(&missing);
    missing.path = "definitely-not-audio.wav";
    CHECK(!static_cast<bool>(scene.play_sound(missing)));
    CHECK(scene.sound_count() == 0);

    if (g_failures == 0) std::printf("SdkEnvironmentAudioTests: all checks passed\n");
    Engine::instance().shutdown();
    return g_failures == 0 ? 0 : 1;
}