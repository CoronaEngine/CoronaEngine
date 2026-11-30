#include <corona/sdk/engine.h>

#include <corona/engine.h>

#include <chrono>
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

struct Engine::Impl {
    std::unique_ptr<Corona::EngineRuntime> owned;
    Corona::EngineRuntime* runtime = nullptr;
    std::uint32_t systems = 0;
};

Engine::Engine() : impl_(std::make_unique<Impl>()) {}
Engine::~Engine() = default;
Engine::Engine(Engine&&) noexcept = default;
Engine& Engine::operator=(Engine&&) noexcept = default;

Engine::operator bool() const noexcept {
    return impl_ != nullptr && impl_->runtime != nullptr;
}

Result<Engine> Engine::create(const EngineDesc& desc) {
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

}  // namespace Corona::Sdk
