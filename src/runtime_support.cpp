#include "runtime_support.h"

#include "scene_command_pipeline.h"

#include <engine.h>

#include <atomic>

namespace Corona {
namespace {

std::atomic<std::uint64_t> g_tick_boundaries{0};

}  // namespace

std::uint64_t tick_boundary_count() noexcept {
    return g_tick_boundaries.load(std::memory_order_acquire);
}

void record_tick_boundary() noexcept {
    g_tick_boundaries.fetch_add(1, std::memory_order_release);
}

void run_tick_boundary_work() {
    SceneCommandPipeline::instance().apply_tick_boundary();
}

bool engine_systems_valid(std::uint32_t systems) noexcept {
    // The dependencies the DAG relies on. Each one is real: Optics reads the geometry soup that
    // Geometry builds, Display consumes Optics' images, and both Geometry and Acoustics read the
    // transforms and bodies Mechanics produces.
    if ((systems & kEngineSystemOptics) != 0 && (systems & kEngineSystemGeometry) == 0) {
        return false;  // Optics needs Geometry
    }
    if ((systems & kEngineSystemDisplay) != 0 && (systems & kEngineSystemOptics) == 0 &&
        (systems & kEngineSystemUi) == 0) {
        // Display consumes the images Optics renders. A UI-only runtime (the CEF/OSR
        // window being brought up on macOS and Linux) registers its own presentation
        // surface and supplies those frames, so it does not need the scene stack.
        return false;  // Display needs Optics unless the UI system presents instead
    }
    if ((systems & kEngineSystemGeometry) != 0 && (systems & kEngineSystemMechanics) == 0) {
        return false;  // Geometry needs Mechanics
    }
    if ((systems & kEngineSystemAcoustics) != 0 && (systems & kEngineSystemMechanics) == 0) {
        return false;  // Acoustics needs Mechanics
    }
    return true;
}

}  // namespace Corona
