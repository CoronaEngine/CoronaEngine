#include "probe.h"
#include "hotfix_runtime/engine_hotfix.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
namespace fs = std::filesystem;
using namespace std::chrono_literals;

void require(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

const fs::path fixture{PROBE_DIRECTORY};
const fs::path leaf = fixture / "detail/value.slang";

void reload(const char *replacement) {
    std::ofstream output{leaf};
    output << replacement;
    output.close();
    require(output.good(), "cannot edit nested shader");

    // Horizon's file watcher accepts only .cpp. Request a patch by touching
    // the wrapper, leaving its contents and both parent shaders unchanged.
    const auto wrapper = fixture / "probe.cpp";
    const auto old_time = fs::last_write_time(wrapper);
    fs::last_write_time(wrapper, (std::max)(fs::file_time_type::clock::now(), old_time + 1s));
    auto &system = vision::HotfixSystem::instance();
    require(system.check_and_build(), "shader patch was not requested");
    while (system.is_working()) {
        Corona::Hotfix::pump();
        std::this_thread::sleep_for(10ms);
    }
}

struct Shutdown {
    ~Shutdown() {
        Corona::Hotfix::shutdown();
        std::ofstream{leaf} << "#define PROBE_OFFSET 1.0f\n";
    }
};
} // namespace

int main() {
    try {
        require(Corona::Hotfix::initialize(), "hotfix backend unavailable");
        Shutdown shutdown;
        using shader_fixture::Probe;
        vision::HotfixSlot<std::shared_ptr<Probe>> live{
            vision::ModuleInterface::instance().construct_shared<Probe>()};
        const auto start = Corona::Hotfix::revision();
        require(live->evaluate(10.f) == 11.f, "unexpected initial shader value");
        reload("#define PROBE_OFFSET 2.0f\n");
        require(Corona::Hotfix::revision() == start + 1 && live->evaluate(10.f) == 12.f,
                "staged module did not load the changed nested shader");

        auto *previous = live.get();
        reload("#error deliberate shader hotfix failure\n");
        require(Corona::Hotfix::revision() == start + 1 && live.get() == previous && live->evaluate(10.f) == 12.f,
                "bad shader replaced the last working module");
        reload("#define PROBE_OFFSET 1.0f\n");
        require(Corona::Hotfix::revision() == start + 2 && live->evaluate(10.f) == 11.f,
                "corrected shader could not be loaded after failed compilation");
        std::cout << "PASS: nested Slang IR on GPU, hotfix, failure retention and retry\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
