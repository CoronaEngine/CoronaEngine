#pragma once

#include <kernel/core/kernel_context.h>
#include <kernel/core/runtime_context.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <thread>

namespace Corona {

// Runtime system bits. Host modules can opt in to presentation independently of the native UI.
inline constexpr std::uint32_t kEngineSystemGeometry = 1u << 0;
inline constexpr std::uint32_t kEngineSystemMechanics = 1u << 1;
inline constexpr std::uint32_t kEngineSystemOptics = 1u << 2;
inline constexpr std::uint32_t kEngineSystemDisplay = 1u << 3;
inline constexpr std::uint32_t kEngineSystemAcoustics = 1u << 4;
inline constexpr std::uint32_t kEngineSystemScript = 1u << 5;
inline constexpr std::uint32_t kEngineSystemNetwork = 1u << 6;
inline constexpr std::uint32_t kEngineSystemUi = 1u << 7;
inline constexpr std::uint32_t kEngineSystemPresentation = 1u << 8;
inline constexpr std::uint32_t kEngineSystemExtension = 1u << 9;

/// The scene stack: everything the SDK needs to hold scene data and simulate it.
inline constexpr std::uint32_t kEngineSystemsScene =
    kEngineSystemGeometry | kEngineSystemMechanics | kEngineSystemOptics | kEngineSystemAcoustics;

// Preserve the default runtime assembly for hosts that only register UI and Script.
inline constexpr std::uint32_t kEngineSystemsDefault =
    kEngineSystemsScene | kEngineSystemDisplay | kEngineSystemScript | kEngineSystemNetwork |
    kEngineSystemUi;
inline constexpr std::uint32_t kEngineSystemsAll = kEngineSystemsDefault | kEngineSystemPresentation | kEngineSystemExtension;

struct EngineOptions {
    std::uint32_t systems{kEngineSystemsDefault};
    std::uint32_t tick_rate{120};
};

/// Main-thread presentation hooks contributed by the optional UI host module.
struct PresentationPump {
    std::function<void()> update;
    std::function<bool()> is_running;
    std::function<void()> stop;
};

/**
 * @brief CoronaEngine 主引擎类
 *
 * EngineRuntime 是 CoronaEngine 的核心管理类，负责：
 * - 初始化 CoronaFramework KernelContext
 * - 注册和管理核心系统（Animation, Audio, Display, Rendering）
 * - 管理主循环和引擎生命周期
 * - 提供系统访问接口
 *
 * 使用示例：
 * @code
 * Corona::EngineRuntime engine;
 * if (!engine.initialize()) {
 *     return -1;
 * }
 *
 * engine.run();  // 主循环
 * engine.shutdown();
 * @endcode
 */
class EngineRuntime {
   public:
    /**
     * @brief 构造函数
     */
    EngineRuntime();

    // The scene SDK links only the common runtime. The default constructor
    // opts the application into display, network and plugin providers.
    struct SceneOnly {};
    explicit EngineRuntime(SceneOnly);

    /**
     * @brief 析构函数
     *
     * 确保引擎正确关闭
     */
    ~EngineRuntime();

    // 禁止拷贝和移动
    EngineRuntime(const EngineRuntime&) = delete;
    EngineRuntime& operator=(const EngineRuntime&) = delete;
    EngineRuntime(EngineRuntime&&) = delete;
    EngineRuntime& operator=(EngineRuntime&&) = delete;

    // ========================================
    // 生命周期管理
    // ========================================

    /**
     * @brief 初始化引擎
     *
     * 初始化顺序：
     * 1. 初始化 KernelContext（日志、事件、VFS 等）
     * 2. 注册核心系统（Display -> Rendering -> Animation -> Audio）
     * 3. 初始化所有系统
     *
     * @return 初始化成功返回 true，失败返回 false
     */
    bool initialize();

    /// Only assemble a valid set of requested systems. Display can receive
    /// windows and images after startup.
    bool initialize(const EngineOptions& options);

    /**
     * @brief 运行主循环
     *
     * 启动所有系统并进入主循环。
     * 主循环负责：
     * - 更新帧时间
     * - 同步系统
     * - 处理引擎级事件
     *
     * 调用 request_exit() 可退出主循环
     */
    void run();

    /// Start the system threads without entering the blocking main loop (`run()` does both).
    /// Returns false when the engine is not initialized or the system manager is missing.
    bool start();

    /// Advance one frame: the same work the main loop body does. Callers that own their own
    /// loop (the scene SDK) step instead of run.
    void step();

    /// Pump the native UI once. The UI stack has thread affinity: only the thread that
    /// initialized this runtime may call it. On platforms using a host-driven presentation loop, this
    /// also services presentation when native UI is absent, returning false to retain headless pacing.
    /// A window close observed here is folded into the exit flag. `run()` pumps
    /// inside its own loop; a host that drives `step()` calls this from its UI thread once per
    /// frame. Returns true when a UI frame was pumped.
    bool pump_ui();

    /**
     * @brief 请求退出引擎
     *
     * 设置退出标志，主循环将在当前帧结束后退出
     */
    void request_exit();

    /**
     * @brief 关闭引擎
     *
     * 关闭顺序：
     * 1. 停止所有系统线程
     * 2. 关闭所有系统
     * 3. 关闭 KernelContext
     */
    void shutdown();

    // ========================================
    // 状态查询
    // ========================================

    /**
     * @brief 检查引擎是否已初始化
     * @return 已初始化返回 true
     */
    bool is_initialized() const;

    /**
     * @brief 检查引擎是否正在运行
     * @return 正在运行返回 true
     */
    bool is_running() const;

    /// True once an exit has been requested: by `request_exit()`, by a system publishing
    /// `EngineShutdownEvent`, or by the UI surface closing. Host loops that drive `step()` poll
    /// this instead of owning the signal plumbing themselves.
    [[nodiscard]] bool exit_requested() const noexcept;

    // ========================================
    // 系统访问
    // ========================================

    /**
     * @brief 获取 KernelContext
     * @return KernelContext 引用
     */
    Kernel::KernelContext& kernel();

    /**
     * @brief 获取系统管理器
     * @return 系统管理器指针，未初始化返回 nullptr
     */
    Kernel::ISystemManager* system_manager();

    /**
     * @brief 获取事件流
     * @return 事件流指针，未初始化返回 nullptr
     */
    Kernel::IEventStreamRegistry* event_stream_registry();

   private:
    // ========================================
    // 内部方法
    // ========================================

    /**
     * @brief 注册所有核心系统
     * @return 注册成功返回 true
     */
    bool register_systems(std::uint32_t systems);

    struct HostAssembly {
        std::shared_ptr<Kernel::ISystem> (*create_display)();
        bool (EngineRuntime::*register_optional)(std::uint32_t);
        void (*set_registration_open)(bool);
    };
    bool register_host_systems(std::uint32_t systems);
    const HostAssembly* host_ = nullptr;

    /**
     * @brief 主循环的单次迭代
     *
     * 更新帧时间、同步系统、处理事件。不碰 UI：UI 由 `pump_ui()` 在初始化线程上泵。
     */
    void tick();

    /// Fold the engine's exit sources into the exit flag: the shutdown event stream. Called by
    /// `run()` and `step()`, so a host loop that steps gets the same behaviour as the embedded
    /// main loop. The UI surface is folded in by `pump_ui()` instead, because it belongs to the
    /// UI thread; this function never touches SDL/CEF. Subscribes lazily on the first call.
    void poll_exit_signals();

    /// Owns the shutdown-event subscription; kept out of the header so the event types stay an
    /// implementation detail.
    struct ExitRequests;

    // ========================================
    // 成员变量
    // ========================================

    /// 拥有本运行时的服务实例（命令通道）。声明在最前，最后析构。
    std::unique_ptr<RuntimeContext> context_;
    Kernel::KernelContext* kernel_{nullptr};  ///< 本运行时拥有的 KernelContext
    std::atomic<bool> initialized_;     ///< 初始化标志
    std::atomic<bool> running_;         ///< 运行标志
    std::atomic<bool> exit_requested_;  ///< 退出请求标志
    std::unique_ptr<ExitRequests> exit_requests_;  ///< 退出信号（惰性订阅）
    PresentationPump presentation_pump_;            ///< 可选 UI 模块的呈现钩子
    std::shared_ptr<Kernel::ISystem> presentation_system_;    ///< Optional presentation provider, outside the scene DAG.

    uint64_t frame_number_;  ///< 当前帧号
    float last_frame_time_;  ///< 上一帧时间（秒）
    /// The thread that initialized the runtime: the only one allowed to pump the UI stack.
    std::thread::id owner_thread_{};
};

/// 已经完成的 DAG tick 边界次数（单调递增）。宿主用它确认"引擎又跑了一帧"。
[[nodiscard]] std::uint64_t tick_boundary_count() noexcept;

/// Optics requires Geometry. Geometry and Acoustics each require Mechanics.
/// Display, native windows and offscreen presentation can be enabled independently.
[[nodiscard]] bool engine_systems_valid(std::uint32_t systems) noexcept;

}  // namespace Corona
