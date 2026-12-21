#include <CoronaEngine.h>

#include <cstdio>

int main() {
    using namespace Corona::Sdk;

    EngineDesc desc{};
    desc.systems = kSystemScript;  // no script host module is linked into this test
    const Status status = Engine::instance().initialize(desc);
    if (status != Status::Unsupported) {
        std::fprintf(stderr, "expected Unsupported, got %s\n", to_string(status));
        return 1;
    }
    return 0;
}
