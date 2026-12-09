#include "corona/engine.h"
#include "runtime_support.h"

#include <corona/concurrency/thread_pool.h>
#include <corona/ecs/actor_world.h>
#include <corona/ecs/structural_commands.h>
#include <corona/ecs/world.h>
#include <corona/shared_data_hub.h>
#include <corona/kernel/runtime_context.h>
#include <corona/events/engine_events.h>
#include <corona/systems/geometry/geometry_commands.h>
#include <corona/systems/geometry/scene_commands.h>
#include <corona/systems/optics/environment_commands.h>
#include <corona/systems/optics/optics_commands.h>
#include <corona/systems/acoustics/acoustics_commands.h>
#include <corona/systems/mechanics/mechanics_commands.h>
#include <corona/systems/mechanics/mechanics_structural_commands.h>
#include <corona/kernel/event/i_event_stream.h>
#include <horizon/core/logging.h>
#include <corona/resource/resource_manager.h>
#include <corona/resource/types/audio.h>
#include <corona/resource/types/image.h>
#include <corona/resource/types/scene.h>
#include <corona/resource/types/text.h>
#include <corona/resource/types/video.h>
#include <corona/systems/acoustics/acoustics_system.h>
#include <corona/systems/display/display_system.h>
#include <corona/systems/geometry/geometry_system.h>
#include <corona/systems/mechanics/mechanics_system.h>
#include <corona/systems/network/network_system.h>
#include <corona/systems/optics/optics_system.h>
#include <corona/systems/script/script_system.h>
#if CORONA_ENABLE_CEF
#include <corona/systems/ui/ui_system.h>
#endif

#include <chrono>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

namespace Corona {

namespace {
}  // namespace



// The shutdown subscription must outlive one poll, so the runtime owns it. It lives behind a
// pointer to keep the event types out of the public header.
struct EngineRuntime::ExitRequests {
    Kernel::EventSubscription<Events::EngineShutdownEvent> shutdown;
};

// 保存 UiSystem 指针，用于主循环中直接调用
#if CORONA_ENABLE_CEF
static Systems::UiSystem* g_ui_system_ = nullptr;
#endif

// ============================================================================
// 系统 DAG 装配
// ============================================================================

/**
 * @brief 把结构命令的**两帧诊断阈值**对齐到真实帧周期。
 *
 * 结构命令是**同步应答**：调用方要等一次 tick 边界（spec §5.1）。等待本身按
 * **存活性**判定（无进展预算，默认 10s），帧周期只决定"多久算慢"的诊断阈值：
 * 30Hz（CORONA_SYSTEMS_DAG_TICK 接受 30..480）下两帧是 67ms，120Hz 下是 17ms。
 * 超过阈值写一条 WARNING，但请求继续等 —— 项目加载期 Optics 的 render_dispatch
 * 会占住 DAG 3–4s，那是慢 tick，不是卡死。
 * `CORONA_ECS_STRUCTURAL_NO_PROGRESS_MS`（兼容旧名 ..._TIMEOUT_MS）仍是显式覆盖。
 */
static void configure_structural_command_frame_period(std::uint32_t tick_rate) {
    const std::uint32_t rate = tick_rate == 0 ? 120u : tick_rate;
    auto& channel = Corona::Ecs::StructuralCommandChannel::instance();
    channel.set_tick_period(std::chrono::microseconds{1'000'000 / rate});
    CFW_LOG_NOTICE(
        "[Ecs/StructuralCommand] wait policy: no-progress budget = {}{}, slow-wait diagnostic "
        "threshold = {}ms (two frames at {}Hz)",
        channel.no_progress_budget().count(),
        channel.no_progress_budget_is_override() ? "ms (explicit override)" : "ms (default)",
        channel.slow_wait_diagnostic_threshold().count(), rate);
}

/**
 * @brief DAG 降级路径（`CORONA_SYSTEMS_DAG=0` 或装配失败）下对齐结构命令的帧周期。
 *
 * 降级模式没有 tick 边界钩子，结构命令由 `GeometrySystem::update()` 的兜底 drain
 * 应用，因此帧周期取 Geometry 的目标帧率（它自己 `set_target_fps(60)`）。
 */
static void configure_structural_command_frame_period(Kernel::ISystemManager* sys_mgr) {
    int fps = 0;
    if (sys_mgr != nullptr) {
        auto geometry = sys_mgr->get_system("Geometry");
        fps = geometry ? geometry->get_target_fps() : 0;
    }
    configure_structural_command_frame_period(
        fps > 0 ? static_cast<std::uint32_t>(fps) : 60u);
}

/**
 * @brief 装配默认的五系统 DAG
 *
 * 拓扑来自实际数据流（不是 priority）：
 * - Mechanics 先跑：它写 skinned vertices / 刚体位姿，下游要读
 * - Geometry 与 Acoustics 互不依赖，排在同一层
 *   （Geometry 要 Mechanics 的蒙皮结果；Acoustics 只想读相机与变换）
 * - Optics 要读 Geometry 上传后的可画几何
 * - Display 消费 Optics 产出的图像
 *
 * 速率门控按 M-β：120Hz tick 上，重链路各 60Hz（period_ticks = 2），
 * Display 每 tick 都跑但内容一致时会自己跳过 present。
 */
static void configure_systems_dag(Kernel::ISystemManager* sys_mgr, const EngineOptions& options) {
    // 从此刻起"会有线程来 drain 结构命令队列"：装配期（系统线程还不存在）的
    // 结构变更由调用线程直接应用，装配完成后一律排队结算。降级路径同样适用。
    Corona::Ecs::StructuralCommandChannel::instance().notify_owner_expected();

    const char* dag_env = std::getenv("CORONA_SYSTEMS_DAG");
    if (dag_env != nullptr && std::string_view{dag_env} == "0") {
        configure_structural_command_frame_period(sys_mgr);
        CFW_LOG_NOTICE("Systems DAG disabled by CORONA_SYSTEMS_DAG=0 (legacy per-system threads)");
        return;
    }

    std::uint32_t tick_rate = options.tick_rate != 0 ? options.tick_rate : 120;
    if (const char* rate_env = std::getenv("CORONA_SYSTEMS_DAG_TICK")) {
        const int parsed = std::atoi(rate_env);
        if (parsed >= 30 && parsed <= 480) {
            tick_rate = static_cast<std::uint32_t>(parsed);
        }
    }

    const auto has = [&options](std::uint32_t flag) {
        return (options.systems & flag) != 0;
    };
    const bool with_mechanics = has(kEngineSystemMechanics);
    const bool with_geometry = has(kEngineSystemGeometry);

    Kernel::SystemDagConfig config;
    config.tick_rate = tick_rate;
    if (with_mechanics) {
        config.nodes.push_back({"Mechanics", {}, 2, 0});
    }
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
    if (has(kEngineSystemDisplay)) {
        Kernel::SystemDagNode node{"Display", {}, 1, 0};
        if (has(kEngineSystemOptics)) node.after = {"Optics"};
        config.nodes.push_back(std::move(node));
    }

    if (config.nodes.empty()) {
        configure_structural_command_frame_period(sys_mgr);
        CFW_LOG_NOTICE("No DAG nodes requested; the assembled systems run on their own threads");
        return;
    }

    std::string error;
    if (!sys_mgr->configure_dag(config, &error)) {
        // 装配失败会退回"一系统一线程"：结构命令的帧周期同样取 Geometry 的更新周期。
        configure_structural_command_frame_period(sys_mgr);
        CFW_LOG_ERROR("Failed to configure systems DAG ({}); falling back to per-system threads", error);
        return;
    }

    configure_structural_command_frame_period(tick_rate);

    // tick 边界阶段（P4）：结构变更与全局环境参数必须在所有节点开始遍历之前落地。
    // Environment 跨 Optics（光照）与 Mechanics（重力/固定步长）两个消费者，
    // 且 Mechanics 在 DAG 里排在 Optics 之前 —— 只有在边界应用才能同 tick 生效。
    sys_mgr->set_tick_boundary_hook([]() {
        Corona::record_tick_boundary();
        // 结构命令最先应用：它们决定"本 tick 存在哪些实体"（ECS 单写者边界，P1）。
        // 必须在场景成员命令之前 —— 同 tick 的成员命令要能看到刚创建出来的实体。
        Corona::Ecs::apply_pending_structural_commands();
        // 场景成员其次：它决定"本 tick 存在哪些 actor / camera"，
        // 结构命令与全局环境参数都建立在成员集合之上。
        Corona::apply_pending_scene_commands();
        // 结构命令先应用：它们决定"本 tick 存在什么、能调到什么"。
        Corona::apply_pending_mechanics_structural_commands();
        // 全局环境参数：Optics 与 Mechanics 必须在同一 tick 看到同一个值。
        Corona::apply_pending_environment_updates();
    });

    // 标记 tick 边界已安装：GeometrySystem::update() 的降级兜底从此不再 drain，
    // 保证"实体集合在一个 tick 内不变"。
    Corona::Ecs::StructuralCommandChannel::instance().notify_tick_boundary_installed();

    // DAG 线程的启停钩子（P1）：结构命令通道必须知道"拥有者线程何时上线/下线"。
    // 停止时把仍在等待的请求以失败结算，而不是让调用方空等到超时。
    sys_mgr->set_dag_lifecycle_hooks(&Corona::Ecs::on_dag_thread_started,
                                     &Corona::Ecs::on_dag_thread_stopping);

    std::string order;
    for (const auto& node : config.nodes) {
        if (!order.empty()) order += " -> ";
        order += node.system;
    }
    CFW_LOG_NOTICE("Systems DAG enabled: {}Hz tick, {} node(s): {}", tick_rate,
                   config.nodes.size(), order);
}

// ============================================================================
// 构造与析构
// ============================================================================

EngineRuntime::EngineRuntime()
    : initialized_(false),
      running_(false),
      exit_requested_(false),
      frame_number_(0),
      last_frame_time_(0.0f) {
}

EngineRuntime::~EngineRuntime() {
    if (running_.load()) {
        shutdown();
    }
}

// ============================================================================
// 生命周期管理
// ============================================================================

bool EngineRuntime::initialize() { return initialize(EngineOptions{}); }

bool EngineRuntime::initialize(const EngineOptions& options) {
    if (initialized_.load()) {
        return true;
    }

    if (!engine_systems_valid(options.systems)) {
        CFW_LOG_CRITICAL(
            "Requested system set 0x{:x} is inconsistent: Optics needs Geometry, Display needs "
            "Optics, and Geometry/Acoustics need Mechanics",
            options.systems);
        return false;
    }

    // 0. 让本运行时拥有命令通道实例：通道随运行时创建/销毁，而不是活到进程退出。
    context_ = std::make_unique<RuntimeContext>();
    context_->add<Corona::Ecs::StructuralCommandChannel>();
    context_->add<GeometryCommandChannel>();
    context_->add<SceneCommandChannel>();
    context_->add<MechanicsCommandChannel>();
    context_->add<MechanicsStructuralChannel>();
    context_->add<OpticsCommandChannel>();
    context_->add<EnvironmentCommandChannel>();
    context_->add<AcousticsCommandChannel>();

    // 1. 初始化 KernelContext（由本运行时拥有）
    kernel_ = &context_->add<Kernel::KernelContext>();
    if (!kernel_->initialize()) {
        CFW_LOG_CRITICAL("Failed to initialize KernelContext");
        return false;
    }

    CFW_LOG_NOTICE("====================================");
    CFW_LOG_NOTICE("CoronaEngine Initializing...");
    CFW_LOG_NOTICE("====================================");

    // 2. 注册核心系统
    if (!register_systems(options.systems)) {
        CFW_LOG_CRITICAL("Failed to register systems");
        return false;
    }

    auto& resource_manager = context_->add<Resource::ResourceManager>();
    // ECS 世界持有组件（含 GPU 句柄）：放在资源管理器之后加入，析构时先于它释放。
    (void)context_->add<Corona::Ecs::World>();
    (void)context_->add<Corona::Ecs::ActorWorld>();
    // 数据面（快照/命令通道/图像租约）最后加入，析构时最先释放。
    (void)context_->add<Corona::SharedDataHub>();
    resource_manager.register_parser<Resource::TextParser>();
    resource_manager.register_parser<Resource::ImageParser>();
    // 交互式项目导入启用网格简化和自适应 LOD，降低大量物体场景的运行时几何量。
    {
        auto scene_parser = std::make_shared<Resource::SceneParser>();
        scene_parser->assimp_options.simplify_mesh = true;
        scene_parser->assimp_options.lod_options.enabled = true;
        resource_manager.register_parser(scene_parser);
    }
    resource_manager.register_parser<Resource::VideoParser>();
    resource_manager.register_parser<Resource::AudioParser>();

    // 3. 初始化所有系统
    auto* sys_mgr = kernel_->system_manager();
    if (!sys_mgr || !sys_mgr->initialize_all()) {
        CFW_LOG_CRITICAL("Failed to initialize systems");
        return false;
    }

    // 4. 装配系统 DAG：把五个重系统收进一条线程按依赖顺序执行
    //
    // 必须在 initialize_all() 之后：initialize() 是在 SystemManager 的锁内被调用的，
    // 此时按名字 get_system() 会重入同一把非递归锁。装配失败不阻断启动，回退到
    // "一个系统一条线程"的旧模式并打印原因 —— 编辑器起不来比跑得慢更糟。
    configure_systems_dag(sys_mgr, options);

    // 辅助任务线程池：显式在初始化末尾启动，线程数在日志里一眼可见。
    // 池承担几何/LOD 构建、LOD 落盘、拾取回读、网格运动完成、GPU 预热等任务，
    // 使引擎常驻线程保持为 main / SystemsThread / Script / Network + 池。
    {
        auto& pool = Corona::Concurrency::ThreadPool::instance();
        pool.start();
        const auto stats = pool.stats();
        CFW_LOG_NOTICE("Utility thread pool started: {} worker(s), {} realtime lane(s)",
                       stats.workers, stats.realtime_workers);
    }

    initialized_.store(true);
    // The UI stack (SDL/CEF) is bound to this thread; `pump_ui()` refuses any other caller.
    owner_thread_ = std::this_thread::get_id();

    CFW_LOG_NOTICE("====================================");
    CFW_LOG_NOTICE("CoronaEngine Initialized Successfully");
    CFW_LOG_NOTICE("====================================");

    return true;
}

void EngineRuntime::run() {
    if (!initialized_.load()) {
        CFW_LOG_CRITICAL("Cannot run engine: not initialized");
        return;
    }

    if (running_.load()) {
        CFW_LOG_WARNING("EngineRuntime is already running");
        return;
    }

    running_.store(true);
    exit_requested_.store(false);

    CFW_LOG_NOTICE("====================================");
    CFW_LOG_NOTICE("CoronaEngine Starting Main Loop");
    CFW_LOG_NOTICE("====================================");

    // Subscribe before workers start so a first-update failure cannot be lost.
    // Multiple failing workers must never block while the main thread exits.
    poll_exit_signals();

    // 启动所有系统线程
    auto* sys_mgr = kernel_->system_manager();
    if (sys_mgr) {
        sys_mgr->start_all();
    }

    // 主循环
    auto last_time = std::chrono::high_resolution_clock::now();
    constexpr auto target_frame_duration = std::chrono::microseconds(16666);  // 60 FPS

    while (!exit_requested_.load()) {
        // Systems and the UI surface ask for an exit through the same flag a host loop polls.
        poll_exit_signals();
        if (exit_requested_.load()) {
            break;
        }
        auto frame_start_time = std::chrono::high_resolution_clock::now();

        // 计算帧时间
        std::chrono::duration<float> delta_duration = frame_start_time - last_time;
        last_frame_time_ = delta_duration.count();
        last_time = frame_start_time;

        // 执行一帧：UI 泵与 DAG 步进分开，UI 只在初始化线程上泵。
        pump_ui();
        tick();

        // 帧号递增
        frame_number_++;

        // 帧率控制（120 FPS）
        auto frame_end_time = std::chrono::high_resolution_clock::now();
        auto frame_elapsed = frame_end_time - frame_start_time;

        // 计算剩余时间并 sleep
        if (frame_elapsed < target_frame_duration) {
            auto sleep_duration = target_frame_duration - frame_elapsed;
            std::this_thread::sleep_for(sleep_duration);
        }
    }

    CFW_LOG_NOTICE("====================================");
    CFW_LOG_NOTICE("CoronaEngine Main Loop Exited");
    CFW_LOG_NOTICE("====================================");

    running_.store(false);
}

void EngineRuntime::request_exit() {
    exit_requested_.store(true);

    CFW_LOG_NOTICE("EngineRuntime exit requested");
}

void EngineRuntime::shutdown() {
    if (!initialized_.load()) {
        return;
    }

    auto* sys_mgr = kernel_->system_manager();
    if (sys_mgr) {
#if CORONA_ENABLE_CEF
        // UI stop retires all windows and camera surfaces through Display/Optics.
        // Keep the DAG alive until those acknowledgements have completed.
        auto ui_system = sys_mgr->get_system("UI");
        if (auto* ui =
                dynamic_cast<Corona::Systems::UiSystem*>(ui_system ? ui_system.get() : nullptr)) {
            ui->stop();
        }
#endif

        // 结构命令通道：DAG 模式由 SystemsThread 的 stop 钩子结算；降级路径
        // （CORONA_SYSTEMS_DAG=0）没有钩子，这里兜底一次（幂等：停机后再调用
        // 只是把 stopped 再置一次，队列已空）。放在 stop_all() 之前 —— 入口一关，
        // 之后到达的创建请求立刻失败，不会悬空。
        Corona::Ecs::on_dag_thread_stopping();

        sys_mgr->stop_all();

        // 系统已停，池里不应再有引擎任务；排空并 join，避免 shutdown_all()
        // 析构系统时还有任务在访问它们的成员。
        Corona::Concurrency::ThreadPool::instance().stop();

        sys_mgr->shutdown_all();
    }

    CFW_LOG_NOTICE("====================================");
    CFW_LOG_NOTICE("CoronaEngine Shutting Down...");
    CFW_LOG_NOTICE("====================================");

    // 关闭内核（SystemManager 的析构函数会自动调用 shutdown_all() 和 stop_all()）
    // 注意：kernel_->shutdown() 会重置 logger，所以之后不能再使用 logger 指针
    kernel_->shutdown();

    // The subscription points into the kernel's stream, and the UI pointer into the system the
    // runtime just destroyed. Both go stale here: a later poll must not touch either.
    exit_requests_.reset();
#if CORONA_ENABLE_CEF
    g_ui_system_ = nullptr;
#endif

    initialized_.store(false);
    owner_thread_ = std::thread::id{};

    // 不要在 kernel_->shutdown() 之后使用 logger，因为它已经被释放
}

// ============================================================================
// 状态查询
// ============================================================================

bool EngineRuntime::is_initialized() const {
    return initialized_.load();
}

bool EngineRuntime::is_running() const {
    return running_.load();
}

bool EngineRuntime::exit_requested() const noexcept {
    return exit_requested_.load(std::memory_order_acquire);
}

// ============================================================================
// 系统访问
// ============================================================================

Kernel::KernelContext& EngineRuntime::kernel() {
    // Before initialize() the runtime has no kernel of its own; report the process-wide one.
    return kernel_ != nullptr ? *kernel_ : Kernel::KernelContext::instance();
}

Kernel::ISystemManager* EngineRuntime::system_manager() {
    return kernel_->system_manager();
}

Kernel::IEventBus* EngineRuntime::event_bus() {
    return kernel_->event_bus();
}

Kernel::IEventBusStream* EngineRuntime::event_stream() {
    return kernel_->event_stream();
}

// ============================================================================
// 内部方法
// ============================================================================

bool EngineRuntime::register_systems(std::uint32_t systems) {
    auto* sys_mgr = kernel_->system_manager();
    if (!sys_mgr) {
        CFW_LOG_CRITICAL("SystemManager is null, cannot register systems");
        return false;
    }

    // 注册核心系统（按优先级自动排序）
    // Geometry(85) > Mechanics(75)：八叉树在同帧物理前重建，query_pairs() 时序正确

    if ((systems & kEngineSystemDisplay) != 0) {
        // Display System - 最高优先级
        auto display_system = std::make_shared<Systems::DisplaySystem>();
        sys_mgr->register_system(display_system);
    }

    if ((systems & kEngineSystemOptics) != 0) {
        // Optics System (光学系统)
        auto optics_system = std::make_shared<Systems::OpticsSystem>();
        sys_mgr->register_system(optics_system);
    }

    if ((systems & kEngineSystemGeometry) != 0) {
        // Geometry System (几何 + 八叉树宿主，原 SceneSystem 职责已并入)
        auto geometry_system = std::make_shared<Systems::GeometrySystem>();
        sys_mgr->register_system(geometry_system);
    }

    if ((systems & kEngineSystemMechanics) != 0) {
        // Mechanics System (力学系统)
        sys_mgr->register_system(std::make_shared<Systems::MechanicsSystem>());
    }

    if ((systems & kEngineSystemAcoustics) != 0) {
        // Acoustics System (声学系统)
        sys_mgr->register_system(std::make_shared<Systems::AcousticsSystem>());
    }

    if ((systems & kEngineSystemScript) != 0) {
        sys_mgr->register_system(std::make_shared<Systems::ScriptSystem>());
    }

    if ((systems & kEngineSystemNetwork) != 0) {
        // Network System (ENet LAN collaborative editing)
        sys_mgr->register_system(std::make_shared<Systems::NetworkSystem>());
    }

#if CORONA_ENABLE_CEF
    if ((systems & kEngineSystemUi) != 0) {
        // UiSystem - 运行在主线程
        auto ui_system = std::make_shared<Systems::UiSystem>();
        g_ui_system_ = ui_system.get();  // 保存指针用于主循环
        sys_mgr->register_system(ui_system);
    }
#endif

    CFW_LOG_NOTICE("All core systems registered successfully");

    return true;
}

bool EngineRuntime::start() {
    if (!initialized_.load()) {
        CFW_LOG_CRITICAL("Cannot start engine: not initialized");
        return false;
    }
    if (running_.load()) {
        return true;
    }
    auto* sys_mgr = kernel_->system_manager();
    if (sys_mgr == nullptr) {
        CFW_LOG_CRITICAL("Cannot start engine: no system manager");
        return false;
    }
    running_.store(true);
    exit_requested_.store(false);
    sys_mgr->start_all();
    return true;
}

void EngineRuntime::step() {
    if (!initialized_.load() || !running_.load()) {
        return;
    }
    // A host that drives its own loop must see the same exit sources the embedded loop does.
    poll_exit_signals();
    tick();
}

void EngineRuntime::poll_exit_signals() {
    if (exit_requested_.load(std::memory_order_relaxed)) {
        return;
    }

    if (exit_requests_ == nullptr) {
        auto* stream = kernel_ != nullptr ? kernel_->event_stream() : nullptr;
        if (stream != nullptr) {
            exit_requests_ = std::make_unique<ExitRequests>();
            exit_requests_->shutdown =
                stream->get_stream<Events::EngineShutdownEvent>()
                    ->subscribe({.max_queue_size = 1,
                                 .policy = Kernel::BackpressurePolicy::DropOldest});
        }
    }

    if (exit_requests_ != nullptr && exit_requests_->shutdown.try_pop()) {
        CFW_LOG_WARNING("A system requested engine shutdown; leaving the main loop");
        request_exit();
        return;
    }
    // The UI surface is not polled here: it belongs to the UI thread and is folded into the exit
    // flag by `pump_ui()`, so a host may step on a different thread without touching SDL/CEF.
}

void EngineRuntime::tick() {
    // The UI system is pumped by pump_ui() on the owner thread. `tick` only advances the
    // engine's own frame state, which is why a host may run it on a different single thread.
    //
    // 系统通过 SystemBase 的 delta_time() 和 frame_number() 访问帧信息

    // 同步所有系统（可选）
    // 其他系统在各自的线程中运行，主循环可以在这里进行跨系统的同步

    // 收集性能统计
}

bool EngineRuntime::pump_ui() {
#if CORONA_ENABLE_CEF
    if (g_ui_system_ == nullptr || !running_.load()) {
        return false;
    }
    if (owner_thread_ != std::this_thread::get_id()) {
        // One line, not one per frame: a host that pumps from the wrong thread would otherwise
        // flood the log at frame rate.
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true)) {
            CFW_LOG_ERROR(
                "[Engine] pump_ui() called from a thread other than the one that initialized "
                "the runtime; the UI stack (SDL/CEF) must stay on that thread");
        }
        return false;
    }
    g_ui_system_->update();
    // Closing the window is a UI-thread event; fold it into the exit flag here so `tick()` never
    // has to read UI state from another thread.
    if (!g_ui_system_->is_ui_running()) {
        CFW_LOG_INFO("UI window closed, requesting exit...");
        request_exit();
    }
    return true;
#else
    return false;
#endif
}

}  // namespace Corona
