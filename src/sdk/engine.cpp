#include <corona/sdk/engine.h>

#include <corona/ecs/structural_commands.h>
#include <corona/engine.h>
#include "scene_state.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <vector>
#include <thread>

namespace Corona::Sdk {

namespace {

// The SDK's flags and the runtime's flags describe the same systems; the mapping lives here so
// the public header never has to name an internal type.
std::uint32_t to_runtime_systems(std::uint32_t systems) {
    std::uint32_t runtime = 0;
    if ((systems & kSystemGeometry) != 0) runtime |= Corona::kEngineSystemGeometry;
    if ((systems & kSystemMechanics) != 0) runtime |= Corona::kEngineSystemMechanics;
    if ((systems & kSystemOptics) != 0) runtime |= Corona::kEngineSystemOptics;
    if ((systems & kSystemDisplay) != 0) runtime |= Corona::kEngineSystemDisplay;
    if ((systems & kSystemAcoustics) != 0) runtime |= Corona::kEngineSystemAcoustics;
    if ((systems & kSystemNetwork) != 0) runtime |= Corona::kEngineSystemNetwork;
    return runtime;
}

std::uint64_t to_sdk_capabilities(std::uint32_t systems) {
    std::uint64_t caps = 0;
    if ((systems & kSystemGeometry) != 0) caps |= 1ull << 0;
    if ((systems & kSystemMechanics) != 0) caps |= 1ull << 1;
    if ((systems & kSystemOptics) != 0) caps |= 1ull << 2;
    if ((systems & kSystemAcoustics) != 0) caps |= 1ull << 4;
    if ((systems & kSystemDisplay) != 0) caps |= 1ull << 3;
    if ((systems & kSystemNetwork) != 0) caps |= 1ull << 6;
    return caps;
}

}  // namespace

// One engine per process: the runtime context is process-wide, so a second engine would make
// the first one resolve its services against the second. Scenes are the supported way to
// hold several worlds at once.
std::atomic<bool> g_engine_alive{false};

struct Engine::Impl {
    ~Impl() {
        if (runtime != nullptr) {
            g_engine_alive.store(false);
        }
    }
    std::unique_ptr<Corona::EngineRuntime> owned;
    Corona::EngineRuntime* runtime = nullptr;
    std::uint32_t systems = 0;
    std::vector<std::shared_ptr<Scene::Impl>> scenes;
};

Engine::Engine() : impl_(std::make_unique<Impl>()) {}
Engine::~Engine() = default;
Engine::Engine(Engine&&) noexcept = default;
Engine& Engine::operator=(Engine&&) noexcept = default;

Engine::operator bool() const noexcept {
    return impl_ != nullptr && impl_->runtime != nullptr;
}

Result<Engine> Engine::create(const EngineDesc& desc) {
    if (g_engine_alive.exchange(true)) {
        return Status::Internal;
    }
    Engine engine;
    engine.impl_->owned = std::make_unique<Corona::EngineRuntime>();
    if (!engine.impl_->owned->initialize(Corona::EngineOptions{
            .systems = to_runtime_systems(desc.systems),
            .tick_rate = desc.tick_rate,
        })) {
        return Status::Internal;
    }
    if (!engine.impl_->owned->start()) {
        engine.impl_->owned->shutdown();
        return Status::Internal;
    }
    engine.impl_->runtime = engine.impl_->owned.get();
    engine.impl_->systems = desc.systems;
    return engine;
}

Result<Engine> Engine::attach(const EngineAttachment& attachment) {
    if (attachment.runtime == nullptr) {
        return Status::InvalidArgument;
    }
    if (g_engine_alive.exchange(true)) {
        return Status::Internal;
    }
    Engine engine;
    engine.impl_->runtime = static_cast<Corona::EngineRuntime*>(attachment.runtime);
    engine.impl_->systems = 0;
    return engine;
}

void Engine::tick(double delta_seconds) {
    if (!impl_ || impl_->runtime == nullptr) return;
    impl_->runtime->step();
    if (delta_seconds > 0.0) {
        std::this_thread::sleep_for(std::chrono::duration<double>(delta_seconds));
    }
}

Status Engine::flush() {
    if (!impl_ || impl_->runtime == nullptr) return Status::ShuttingDown;
    // Until the SDK owns the frame loop there is nothing to settle outside a tick.
    return Status::Ok;
}

std::uint64_t Engine::capabilities() const {
    if (impl_ == nullptr || impl_->runtime == nullptr) return 0;
    return to_sdk_capabilities(impl_->systems);
}

Result<Scene> Engine::create_scene(const SceneDesc& desc) {
    if (impl_ == nullptr || impl_->runtime == nullptr) return Status::ShuttingDown;
    auto state = std::make_shared<Scene::Impl>();
    state->scene_handle = Corona::Ecs::request_create_scene(Corona::Ecs::CreateScenePayload{});
    if (state->scene_handle == 0) return Status::Internal;
    state->name = desc.name;
    impl_->scenes.push_back(state);
    return Scene(state);
}

Status Engine::destroy_scene(Scene scene) {
    if (impl_ == nullptr || !scene) return Status::InvalidArgument;
    const auto found = std::find(impl_->scenes.begin(), impl_->scenes.end(), scene.impl_);
    if (found == impl_->scenes.end()) return Status::NotFound;
    auto state = *found;
    state->alive = false;
    if (state->scene_handle != 0) {
        Corona::Ecs::request_destroy_entity(state->scene_handle, "destroy_scene");
        state->scene_handle = 0;
    }
    impl_->scenes.erase(found);
    return Status::Ok;
}

std::vector<Scene> Engine::scenes() const {
    std::vector<Scene> result;
    if (impl_ == nullptr) return result;
    result.reserve(impl_->scenes.size());
    for (const auto& state : impl_->scenes) result.push_back(Scene(state));
    return result;
}

}  // namespace Corona::Sdk