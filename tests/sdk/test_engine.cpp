#include <corona/sdk/corona_sdk.h>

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

}  // namespace

int main() {
    using namespace Corona::Sdk;

    // Stage 1: the smallest stack that holds scene data. If this hangs, the problem is not
    // Optics/Vision/Acoustics, it is the kernel or the DAG.
    std::printf("stage 1: geometry + mechanics\n");
    std::fflush(stdout);
    {
        EngineDesc desc{};
        corona_engine_desc_default(&desc);
        desc.systems = kSystemGeometry | kSystemMechanics;

        auto created = Engine::create(desc);
        CHECK(static_cast<bool>(created));
        if (!created) return 1;

        Engine engine = std::move(created).value();
        CHECK(static_cast<bool>(engine));
        CHECK(engine.capabilities() != 0);
        engine.tick(0.0);
        CHECK(engine.flush() == Status::Ok);
    }

    // Stage 2: the SDK default, which adds Optics and Acoustics on top.
    std::printf("stage 2: scene default (geometry + mechanics + optics + acoustics)\n");
    std::fflush(stdout);
    {
        auto created = Engine::create();
        CHECK(static_cast<bool>(created));
        if (created) {
            Engine engine = std::move(created).value();
            CHECK(engine.capabilities() != 0);
            engine.tick(0.0);
            engine.tick(0.0);
        }
    }

    // Stage 3: an empty engine is inert, not a crash.
    {
        Engine empty;
        CHECK(!static_cast<bool>(empty));
        empty.tick(0.0);
        CHECK(empty.flush() == Status::ShuttingDown);
        CHECK(empty.capabilities() == 0);
    }

    if (g_failures == 0) std::printf("SdkEngineTests: all checks passed\n");
    return g_failures == 0 ? 0 : 1;
}
