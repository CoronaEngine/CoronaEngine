#include <core/scene_runtime.h>

#include <concurrency/thread_pool.h>
#include <ecs/actor_world.h>
#include <ecs/structural_commands.h>
#include <ecs/world.h>
#include <kernel/core/kernel_context.h>
#include <kernel/system/i_system_manager.h>
#include <kernel/system/frame_parallel.h>
#include <resource/resource_manager.h>
#include <resource/types/audio.h>
#include <resource/types/image.h>
#include <resource/types/scene.h>
#include <resource/types/text.h>
#include <resource/types/video.h>
#include <core/shared_data_hub.h>
#include <core/runtime_support.h>
#include <systems/acoustics/acoustics_commands.h>
#include <systems/acoustics/acoustics_system.h>
#include <systems/geometry/geometry_commands.h>
#include <systems/geometry/geometry_system.h>
#include <systems/geometry/scene_commands.h>
#include <systems/mechanics/mechanics_commands.h>
#include <systems/mechanics/mechanics_structural_commands.h>
#include <systems/mechanics/mechanics_system.h>
#include <systems/optics/environment_commands.h>
#include <systems/optics/optics_commands.h>
#include <systems/optics/optics_system.h>
#include <horizon/core/logging.h>

#include <memory>
#include <string>

namespace Corona {

namespace {

constexpr std::uint32_t kSceneSystems = kEngineSystemGeometry | kEngineSystemMechanics |
                                        kEngineSystemOptics | kEngineSystemAcoustics;

void register_resource_parsers() {
    auto& manager = Resource::ResourceManager::get_instance();
    manager.register_parser<Resource::TextParser>();
    manager.register_parser<Resource::ImageParser>();
    {
        auto scene_parser = std::make_shared<Resource::SceneParser>();
        scene_parser->assimp_options.simplify_mesh = true;
        scene_parser->assimp_options.lod_options.enabled = true;
        manager.register_parser(scene_parser);
    }
    manager.register_parser<Resource::VideoParser>();
    manager.register_parser<Resource::AudioParser>();
}

bool configure_scene_dag(Kernel::ISystemManager* manager, const std::uint32_t systems,
                         const std::uint32_t tick_rate) {
    const auto has = [systems](const std::uint32_t flag) { return (systems & flag) != 0; };
    const bool with_mechanics = has(kEngineSystemMechanics);
    const bool with_geometry = has(kEngineSystemGeometry);

    Kernel::SystemDagConfig config;
    config.publish_tick = &Corona::publish_tick_snapshots;
    config.tick_rate = tick_rate == 0 ? 120u : tick_rate;
    config.worker_threads = static_cast<std::uint32_t>(Kernel::FrameParallel::default_worker_count());
    if (with_mechanics) config.nodes.push_back({"Mechanics", {}, 2, 0});
    if (with_geometry) {
        Kernel::SystemDagNode node{"Geometry", {}, 2, 0};
        if (with_mechanics) node.after = {"Mechanics"};
        config.nodes.push_back(std::move(node));
    }
    if (has(kEngineSystemAcoustics)) {
        Kernel::SystemDagNode node{"Acoustics", {}, 2, 0};
        if (with_mechanics) node.after = {"Mechanics"};
        config.nodes.push_back(std::move(node));
    }
    if (has(kEngineSystemOptics)) {
        Kernel::SystemDagNode node{"Optics", {}, 2, 0};
        if (with_geometry) node.after = {"Geometry"};
        config.nodes.push_back(std::move(node));
    }

    Corona::Ecs::StructuralCommandChannel::instance().notify_owner_expected();

    if (config.nodes.empty()) {
        CFW_LOG_ERROR("[SceneRuntime] no DAG nodes requested");
        return false;
    }

    std::string error;
    if (!manager->configure_dag(config, &error)) {
        CFW_LOG_ERROR("[SceneRuntime] DAG assembly failed: {}", error);
        return false;
    }

    manager->set_tick_boundary_hook(&Corona::run_tick_boundary_work);
    Corona::Ecs::StructuralCommandChannel::instance().notify_tick_boundary_installed();

    manager->set_dag_lifecycle_hooks(&Corona::Ecs::on_dag_thread_started,
                                     &Corona::Ecs::on_dag_thread_stopping);
    std::string order;
    for (const auto& node : config.nodes) {
        if (!order.empty()) order += " -> ";
        order += node.system;
    }
    CFW_LOG_NOTICE("[SceneRuntime] DAG enabled: {}Hz, {}, frame_parallel_helpers={}",
                   config.tick_rate, order, config.worker_threads);
    return true;
}

}  // namespace

SceneRuntime::SceneRuntime() = default;

SceneRuntime::~SceneRuntime() {
    if (initialized_) shutdown();
}

bool SceneRuntime::initialize(const EngineOptions& options) {
    if (initialized_) return true;
    if ((options.systems & ~kSceneSystems) != 0) {
        CFW_LOG_ERROR("[SceneRuntime] options request systems this runtime does not assemble");
        return false;
    }
    if (options.systems == 0) {
        CFW_LOG_ERROR("[SceneRuntime] no scene system requested");
        return false;
    }

    // Own the services: channels first, then the kernel, then the data plane, so teardown
    // releases them in the opposite order.
    context_ = std::make_unique<RuntimeContext>();
    context_->add<Corona::Ecs::StructuralCommandChannel>();
    context_->add<GeometryCommandChannel>();
    context_->add<SceneCommandChannel>();
    context_->add<MechanicsCommandChannel>();
    context_->add<MechanicsStructuralChannel>();
    context_->add<OpticsCommandChannel>();
    context_->add<EnvironmentCommandChannel>();
    context_->add<AcousticsCommandChannel>();
    kernel_ = &context_->add<Kernel::KernelContext>();
    if (!kernel_->initialize()) {
        return false;
    }
    (void)context_->add<Resource::ResourceManager>();
    (void)context_->add<Corona::Ecs::World>();
    (void)context_->add<Corona::Ecs::ActorWorld>();
    (void)context_->add<Corona::SharedDataHub>();

    auto* manager = kernel_->system_manager();
    if (manager == nullptr) return false;

    if ((options.systems & kEngineSystemOptics) != 0) {
        manager->register_system(std::make_shared<Systems::OpticsSystem>());
    }
    if ((options.systems & kEngineSystemGeometry) != 0) {
        manager->register_system(std::make_shared<Systems::GeometrySystem>());
    }
    if ((options.systems & kEngineSystemMechanics) != 0) {
        manager->register_system(std::make_shared<Systems::MechanicsSystem>());
    }
    if ((options.systems & kEngineSystemAcoustics) != 0) {
        manager->register_system(std::make_shared<Systems::AcousticsSystem>());
    }

    register_resource_parsers();

    if (!manager->initialize_all()) {
        CFW_LOG_CRITICAL("[SceneRuntime] system initialization failed");
        return false;
    }

    if (!configure_scene_dag(manager, options.systems, options.tick_rate)) {
        CFW_LOG_CRITICAL("[SceneRuntime] systems DAG is required for scene systems");
        return false;
    }

    Corona::Concurrency::ThreadPool::instance().start();

    initialized_ = true;
    return true;
}

bool SceneRuntime::start() {
    if (!initialized_ || kernel_ == nullptr) return false;
    if (running_) return true;
    auto* manager = kernel_->system_manager();
    if (manager == nullptr) return false;
    if (!manager->start_all()) return false;
    started_threads_ = true;
    running_ = true;
    return true;
}

void SceneRuntime::step() {
    // The DAG thread advances the systems; the full runtime's main-thread step is the WindowSystem
    // hook, which the scene runtime does not have.
}

bool SceneRuntime::pump_ui() {
    // No UI in this assembly.
    return false;
}

void SceneRuntime::shutdown() {
    if (!initialized_) return;
    if (kernel_ != nullptr) {
        auto* manager = kernel_->system_manager();
        if (manager != nullptr) {
            if (started_threads_) manager->stop_all();
            manager->shutdown_all();
        }
    }
    auto& pool = Corona::Concurrency::ThreadPool::instance();
    if (pool.started()) pool.stop();
    if (kernel_ != nullptr) kernel_->shutdown();

    initialized_ = false;
    running_ = false;
    started_threads_ = false;
}

void SceneRuntime::request_exit() {
    exit_requested_ = true;
}

bool SceneRuntime::exit_requested() const noexcept {
    return exit_requested_;
}

}  // namespace Corona
