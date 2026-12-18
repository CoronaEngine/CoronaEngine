// Supplying a capability snapshot keeps this shutdown test independent of Vulkan.
#include <systems/optics/optics_system.h>
#include "base/mgr/global.h"
#include "gpu_runtime/runtime.h"

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace Corona::Systems {
struct VisionDeviceLifetimeTest {
    static inline std::vector<std::string> events;

    static void require(bool condition, const char* message) {
        if (!condition) {
            std::cerr << "FAIL: " << message << '\n';
            std::exit(1);
        }
    }

    static void attach_device(OpticsSystem& optics, bool initialized) {
        optics.vision_device_ = std::make_unique<ocarina::Device>(ocarina::TargetCapabilities{});
        optics.vision_initialized_ = initialized;
        vision::Global::instance().set_device(optics.vision_device_.get());
        auto resource = std::shared_ptr<Vision::VisionSceneResource>(
            new Vision::VisionSceneResource{}, [&optics, expected = optics.vision_device_.get()](auto* value) {
                require(optics.vision_device_.get() == expected,
                        "scene resources must retire before the Vision device is detached");
                events.emplace_back("scene");
                delete value;
            });
        optics.vision_scene_resource_ = std::move(resource);
    }

    static void run() {
        OpticsSystem optics;
        optics.shutdown_vision_backend();
        require(events.empty(), "unused Vision should not create or destroy a device");

        attach_device(optics, true);
        // Scene unload must release dependent resources but keep the device reusable.
        optics.clear_vision_runtimes();
        require(events == std::vector<std::string>{"scene"} && optics.vision_device_,
                "scene unload destroyed the reusable compute device");
        optics.shutdown_vision_backend();
        require(events == std::vector<std::string>{"scene"}, "shutdown released the scene twice");
        require(!optics.vision_device_ && !optics.vision_initialized_, "shutdown left stale owner state");
        optics.shutdown_vision_backend();
        require(events.size() == 1 && !optics.vision_device_, "repeated shutdown changed owner state");

        events.clear();
        attach_device(optics, false); // Device creation succeeded but scene initialization failed.
        optics.shutdown_vision_backend();
        require(events == std::vector<std::string>{"scene"}, "partial initialization leaked the scene");
        require(!optics.vision_device_ && !optics.vision_initialized_, "partial shutdown left stale state");
        std::cout << "Vision device lifetime CPU tests passed\n";
    }
};
}

int main() {
    Corona::Systems::VisionDeviceLifetimeTest::run();
}
