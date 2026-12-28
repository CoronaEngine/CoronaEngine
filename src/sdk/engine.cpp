#include <CoronaEngine.h>

#include <ecs/structural_commands.h>
#include <resource/resource_manager.h>
#include <systems/geometry/scene_commands.h>
#include <systems/mechanics/mechanics_structural_commands.h>
#include <systems/optics/environment_commands.h>
#include <core/engine.h>
#include <core/engine_extensions.h>
#include <core/scene_runtime.h>
#include <core/shared_data_hub.h>
#include "scene_state.h"
#include "scene_events.h"
#include <atomic>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

namespace Corona::Sdk {

namespace {

struct Subscriber {
    Scene scene;
    SceneListener notify;
    std::uint64_t cursor;
    bool ended = false;
};

std::mutex subscribers_mutex;
std::vector<std::weak_ptr<Subscriber>> subscribers;

void dispatch_changes() {
    // tick and poll_host can run concurrently or be re-entered from a callback.
    static std::atomic_flag draining = ATOMIC_FLAG_INIT;
    if (draining.test_and_set()) return;
    struct Reset {
        ~Reset() { draining.clear(); }
    } reset;
    std::vector<std::weak_ptr<Subscriber>> snapshot;
    {
        std::lock_guard lock(subscribers_mutex);
        std::erase_if(subscribers, [](const auto& entry) { return entry.expired(); });
        snapshot = subscribers;
    }
    for (const auto& entry : snapshot) {
        auto sub = entry.lock();
        if (!sub || sub->ended) continue;
        const auto batch = sub->scene.changes_since(sub->cursor);
        if (batch.events.empty() && !batch.reset_required) continue;
        sub->cursor = batch.sequence;
        sub->ended = std::any_of(batch.events.begin(), batch.events.end(),
                                 [](const auto& event) { return event.kind == "SceneReset"; });
        try {
            sub->notify(batch);
        } catch (...) {
            // A faulty consumer must not interrupt other listeners or the engine loop.
        }
    }
}

// The SDK's flags and the runtime's flags describe the same systems; the mapping lives here so
// the public header never has to name an internal type.
std::uint32_t to_runtime_systems(std::uint32_t systems) {
    std::uint32_t runtime = 0;
    if ((systems & kSystemGeometry) != 0) runtime |= Corona::kEngineSystemGeometry;
    if ((systems & kSystemMechanics) != 0) runtime |= Corona::kEngineSystemMechanics;
    if ((systems & kSystemOptics) != 0) runtime |= Corona::kEngineSystemOptics;
    if ((systems & kSystemDisplay) != 0) runtime |= Corona::kEngineSystemDisplay;
    if ((systems & kSystemAcoustics) != 0) runtime |= Corona::kEngineSystemAcoustics;
    if ((systems & kSystemScript) != 0) runtime |= Corona::kEngineSystemScript;
    if ((systems & kSystemNetwork) != 0) runtime |= Corona::kEngineSystemNetwork;
    if ((systems & kSystemUi) != 0) runtime |= Corona::kEngineSystemUi;
    if ((systems & kSystemHtml) != 0) runtime |= Corona::kEngineSystemHtml;
    return runtime;
}


}  // namespace

SceneSubscription subscribe_scene(Scene scene, SceneListener listener) {
    if (!listener || !scene) return {};
    const auto cursor = scene.changes_since(0).sequence;
    if (!scene) return {};
    auto sub = std::make_shared<Subscriber>(Subscriber{scene, std::move(listener), cursor});
    std::lock_guard lock(subscribers_mutex);
    subscribers.emplace_back(sub);
    return sub;
}

struct Engine::Impl {
#ifdef CORONA_SDK_SCENE_RUNTIME
    // SHARED SDK：场景专用装配，避免把 UI / Script / CEF / Python 拖进 DLL。
    std::unique_ptr<Corona::SceneRuntime> owned;
    Corona::SceneRuntime* runtime = nullptr;
#else
    std::unique_ptr<Corona::EngineRuntime> owned;
    Corona::EngineRuntime* runtime = nullptr;
#endif
    std::uint32_t systems = 0;
    bool started_once = false;  ///< a runtime has been assembled and then torn down
    /// Guards `scenes`; a Scene's own state is guarded by Scene::Impl::mutex.
    mutable std::mutex scenes_mutex;
    std::vector<std::shared_ptr<Scene::Impl>> scenes;
    /// Serializes the host entries that drive the runtime (`tick` / `flush` / `initialize` /
    /// `shutdown`). It is not held by the SDK's Scene/Actor/Camera calls, so a scene write never
    /// waits behind a frame.
    mutable std::mutex host_mutex;
    /// Serializes `pump_ui()`; shutdown takes it too, so a frame cannot be pumped into a runtime
    /// that is being torn down. Never held by `tick()`, which is what lets a host pump on one
    /// thread and step on another.
    mutable std::mutex ui_mutex;
};

Engine::Engine() : impl_(std::make_unique<Impl>()) {}

Engine::~Engine() { shutdown(); }

Engine& Engine::instance() {
    static Engine engine;
    return engine;
}

Engine::operator bool() const noexcept {
    return impl_ != nullptr && impl_->runtime != nullptr;
}

Status Engine::initialize(const EngineDesc& desc) {
    if (impl_ == nullptr) return Status::Internal;
    std::lock_guard<std::mutex> host_lock(impl_->host_mutex);
    if (impl_->runtime != nullptr) return Status::Ok;

    // A torn-down runtime cannot be assembled again in this process: the GPU stack does not
    // survive a second device creation. Say so instead of crashing halfway through.
    if (impl_->started_once) return Status::Unsupported;

    // Refuse an inconsistent set here so the public entry reports InvalidArgument instead of
    // assembling half a stack and failing later with Internal.
    const std::uint32_t runtime_systems = to_runtime_systems(desc.systems);
    if (!Corona::engine_systems_valid(runtime_systems)) return Status::InvalidArgument;

#ifdef CORONA_SDK_SCENE_RUNTIME
    // 场景专用装配只认识场景系统：其它开关直接拒绝，而不是装配出半个运行时。
    if ((desc.systems & ~Corona::Sdk::kSystemsScene) != 0) return Status::InvalidArgument;
    impl_->owned = std::make_unique<Corona::SceneRuntime>();
#else
    if (((desc.systems & kSystemScript) != 0 &&
         !Corona::has_engine_system_provider(Corona::kEngineSystemScript)) ||
        ((desc.systems & kSystemHtml) != 0 &&
         !Corona::has_engine_system_provider(Corona::kEngineSystemHtml)) ||
        ((desc.systems & kSystemUi) != 0 &&
         !Corona::has_engine_system_provider(Corona::kEngineSystemUi))) {
        return Status::Unsupported;
    }
    impl_->owned = std::make_unique<Corona::EngineRuntime>();
#endif
    if (!impl_->owned->initialize(Corona::EngineOptions{
            .systems = runtime_systems,
            .tick_rate = desc.tick_rate,
        })) {
        impl_->owned.reset();
        return Status::Internal;
    }
    if (!impl_->owned->start()) {
        impl_->owned->shutdown();
        impl_->owned.reset();
        return Status::Internal;
    }
    impl_->runtime = impl_->owned.get();
    impl_->systems = desc.systems;
    impl_->started_once = true;
    return Status::Ok;
}

void Engine::shutdown() {
    if (impl_ == nullptr) return;
    // Serializes against a concurrent tick/flush; the contexts below are not safe to tear down
    // under a frame in progress. `ui_mutex` keeps a pump that is already running out of the
    // teardown window.
    std::lock_guard<std::mutex> host_lock(impl_->host_mutex);
    std::lock_guard<std::mutex> ui_lock(impl_->ui_mutex);
    if (impl_->runtime == nullptr) return;

    // Scenes die first: their proxies must see a dead scene before the runtime goes away.
    std::vector<std::shared_ptr<Scene::Impl>> scenes;
    {
        std::lock_guard<std::mutex> lock(impl_->scenes_mutex);
        scenes = impl_->scenes;
        impl_->scenes.clear();
    }
    for (auto& state : scenes) {
        if (!state) continue;
        std::lock_guard<std::recursive_mutex> scene_lock(state->mutex);
        state->alive = false;
        state->scene_handle = 0;
        detail::release_scene_actors(*state);
    }

    impl_->owned->shutdown();
    impl_->owned.reset();
    impl_->runtime = nullptr;
    impl_->systems = 0;
}

void Engine::tick(double delta_seconds) {
    if (impl_ == nullptr) return;
    // Two host threads ticking at once would pump the UI system twice and step the DAG twice.
    // The lock serializes them; it is not held by any Scene/Actor/Camera call.
    std::unique_lock host_lock(impl_->host_mutex);
    if (impl_->runtime == nullptr) return;

    const auto started = std::chrono::steady_clock::now();
    const auto before = Corona::tick_boundary_count();
    const auto& hub = Corona::SharedDataHub::instance();
    const auto target = hub.submitted_transform_sequence();
    impl_->runtime->step();

    // The boundary counter only advances when a shared tick boundary is installed by the systems
    // DAG hook (the full runtime or the scene runtime). A runtime assembled without any DAG
    // systems has no such boundary, so waiting would burn the full budget on every frame; that
    // path gets pacing only.
    if (Corona::Ecs::StructuralCommandChannel::instance().tick_boundary_installed()) {
        // Advance: when tick() returns, at least one engine frame has run. Bounded so a paused
        // DAG cannot hang the host.
        const auto deadline = started + std::chrono::milliseconds(200);
        while ((Corona::tick_boundary_count() == before ||
                hub.published_transform_sequence() < target) &&
               std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    // Pace: honour the host's requested wall time for this frame.
    if (delta_seconds > 0.0) {
        const auto wanted = std::chrono::duration<double>(delta_seconds);
        const auto elapsed = std::chrono::steady_clock::now() - started;
        if (elapsed < wanted) {
            std::this_thread::sleep_for(wanted - elapsed);
        }
    }
    host_lock.unlock();
    dispatch_changes();
}

void Engine::poll_host() {
    if (impl_ == nullptr) return;
    // Retain lifetime protection, but never queue the event loop behind a
    // synchronous SDK flush. A missed poll is retried on the next iteration.
    std::unique_lock lock(impl_->host_mutex, std::try_to_lock);
    if (!lock || !impl_->runtime) return;
    impl_->runtime->step();
    lock.unlock();
    dispatch_changes();
}

bool Engine::pump_ui() {
    if (impl_ == nullptr) return false;
    // Not the host mutex: the pump must not queue behind a tick, or ticking on a worker thread
    // would stall the UI.
    std::lock_guard<std::mutex> ui_lock(impl_->ui_mutex);
    if (impl_->runtime == nullptr) return false;
    return impl_->runtime->pump_ui();
}

Status Engine::flush() {
    if (impl_ == nullptr) return Status::ShuttingDown;
    std::lock_guard<std::mutex> host_lock(impl_->host_mutex);
    if (impl_->runtime == nullptr) return Status::ShuttingDown;

    // A drained transform can still be in simulation. Wait for the snapshot covering this
    // call's edits, without chasing newer edits submitted by concurrent producers.
    auto& structural = Corona::Ecs::StructuralCommandChannel::instance();
    const auto& hub = Corona::SharedDataHub::instance();
    const auto target = hub.submitted_transform_sequence();
    const auto settled = [&] {
        return hub.published_transform_sequence() >= target &&
               structural.commands().empty() && structural.pending_destroy_count() == 0 &&
               Corona::SceneCommandChannel::instance().commands().empty() &&
               Corona::MechanicsStructuralChannel::instance().commands().empty() &&
               Corona::EnvironmentCommandChannel::instance().commands().empty();
    };

    using Clock = std::chrono::steady_clock;
    // A transform receipt can include a slow first render. Preserve the shorter
    // queue-only timeout when no transform is awaiting publication.
    const auto deadline = Clock::now() + (hub.published_transform_sequence() < target
        ? structural.no_progress_budget() : std::chrono::milliseconds(100));
    while (!settled()) {
        if (structural.stopped() || !structural.tick_boundary_installed() ||
            structural.affinity().is_owner_thread() || Clock::now() >= deadline) {
            // The boundary is not advancing: the DAG is paused or wedged. Report it instead of
            // pretending the writes landed.
            return Status::Internal;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return Status::Ok;
}


void Engine::request_exit() {
    if (impl_ == nullptr || impl_->runtime == nullptr) return;
    impl_->runtime->request_exit();
}

bool Engine::should_exit() const {
    // An inert engine reports "done": a host loop must not spin on a tick() that does nothing.
    if (impl_ == nullptr || impl_->runtime == nullptr) return true;
    return impl_->runtime->exit_requested();
}

Result<Scene> Engine::create_scene(const SceneDesc& desc) {
    if (impl_ == nullptr || impl_->runtime == nullptr) return Status::ShuttingDown;

    auto state = std::make_shared<Scene::Impl>();
    // The structural create waits for a DAG boundary; no engine lock is held across it.
    const auto scene_handle = Corona::Ecs::request_create_scene(Corona::Ecs::CreateScenePayload{});
    if (scene_handle == 0) return Status::Internal;
    state->scene_handle = scene_handle;
    state->name = desc.name;

    {
        std::lock_guard<std::mutex> lock(impl_->scenes_mutex);
        if (impl_->runtime == nullptr) {
            (void)Corona::Ecs::request_destroy_entity(scene_handle, "destroy_scene");
            return Status::ShuttingDown;
        }
        impl_->scenes.push_back(state);
    }

    // 场景创建即应用默认环境：EnvironmentDesc 的默认值就是新场景的环境，
    // 调用方（包括编辑器前端）不需要也不应该去覆盖它。
    Scene scene(state);
    EnvironmentDesc environment{};
    corona_environment_desc_default(&environment);
    (void)scene.set_environment(environment);
    return scene;
}

Status Engine::destroy_scene(Scene scene) {
    if (impl_ == nullptr || !scene) return Status::InvalidArgument;

    std::shared_ptr<Scene::Impl> state;
    {
        std::lock_guard<std::mutex> lock(impl_->scenes_mutex);
        const auto found = std::find(impl_->scenes.begin(), impl_->scenes.end(), scene.impl_);
        if (found == impl_->scenes.end()) return Status::NotFound;
        state = *found;
        impl_->scenes.erase(found);
    }

    std::lock_guard<std::recursive_mutex> scene_lock(state->mutex);
    state->alive = false;
    const auto handle = state->scene_handle;
    state->scene_handle = 0;
    if (handle != 0) {
        // Retire the ActorWorld relation entities too. Structural destroy is applied before
        // scene commands, so DestroyScene must not depend on the SceneDevice still existing.
        Corona::push_scene_command(handle, Corona::SceneCommandKind::DestroyScene);
        (void)Corona::Ecs::request_destroy_entity(handle, "destroy_scene");
    }
    detail::release_scene_actors(*state);
    return Status::Ok;
}

std::vector<Scene> Engine::scenes() const {
    std::vector<Scene> result;
    if (impl_ == nullptr) return result;
    std::lock_guard<std::mutex> lock(impl_->scenes_mutex);
    result.reserve(impl_->scenes.size());
    for (const auto& state : impl_->scenes) result.push_back(Scene(state));
    return result;
}

}  // namespace Corona::Sdk
