#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "i_system.h"

namespace Corona::Kernel {

/**
 * @brief DAG 中的一个系统节点
 */
struct SystemDagNode {
    std::string_view system;                  ///< 系统名（ISystem::get_name()）
    std::vector<std::string_view> after;      ///< 必须先执行的其他系统名
    std::uint32_t period_ticks{1};            ///< 速率门控周期，1 = 每 tick 都跑
    std::uint32_t phase{0};                   ///< 速率门控相位，必须 < period_ticks
};

/**
 * @brief DAG 装配参数
 *
 * 典型形态（引擎当前的五系统）：
 * @code
 * SystemDagConfig config;
 * config.tick_rate = 120;
 * config.nodes = {
 *     {"Mechanics", {},                       2, 0},
 *     {"Geometry",  {"Mechanics"},            2, 0},
 *     {"Acoustics", {"Mechanics"},            2, 0},
 *     {"Optics",    {"Geometry"},             2, 0},
 * };
 * config.tail = "Display";
 * @endcode
 */
struct SystemDagConfig {
    std::vector<SystemDagNode> nodes;
    std::uint32_t tick_rate{120};  ///< 本线程 tick 频率（Hz）
    std::string_view tail{};  ///< 注册的 IDagTail 系统名，不能重复加入 nodes。
    std::function<void()> publish_tick{};  ///< 成功完成 DAG 更新后、呈现之前发布只读状态。
    /// 节点内并行辅助线程数（不含 DAG owner 线程）；0 表示保持纯串行。
    std::uint32_t worker_threads{0};
};

/**
 * @brief 系统统计信息结构体
 *
 * 包含系统运行时的各项指标
 */
struct SystemStats {
    std::string_view name;             ///< 系统名称
    SystemState state;                 ///< 系统状态
    int target_fps;                    ///< 目标帧率
    float actual_fps;                  ///< 实际帧率
    float average_frame_time_ms;       ///< 平均帧时间（毫秒）
    float max_frame_time_ms;           ///< 最大帧时间（毫秒）
    std::uint64_t total_frames;        ///< 总帧数
    std::uint64_t total_update_calls;  ///< 总更新次数
};

/**
 * @brief 系统管理器接口
 *
 * ISystemManager 负责管理引擎中的所有子系统。
 *
 * 主要职责：
 * - 系统注册：注册和获取系统实例
 * - 生命周期管理：统一初始化、启动、停止、关闭所有系统
 * - 优先级排序：根据系统优先级控制初始化顺序
 * - 状态控制：批量控制系统的运行状态（暂停/恢复）
 * - 性能监控：收集和查询系统性能统计
 *
 * 典型使用流程：
 * @code
 * auto sys_mgr = KernelContext::instance().system_manager();
 *
 * // 1. 注册系统
 * sys_mgr->register_system(std::make_shared<RenderSystem>());
 * sys_mgr->register_system(std::make_shared<PhysicsSystem>());
 * sys_mgr->register_system(std::make_shared<AudioSystem>());
 *
 * // 2. 初始化所有系统（按优先级）
 * if (!sys_mgr->initialize_all()) {
 *     // 处理初始化失败
 * }
 *
 * // 3. 启动所有系统线程
 * if (!sys_mgr->start_all()) return false;
 *
 * // 主循环...
 * while (running) {
 *     // 可选：同步点
 *     sys_mgr->sync_all();
 *
 *     // 查看统计
 *     auto stats = sys_mgr->get_all_stats();
 * }
 *
 * // 4. 停止和关闭
 * sys_mgr->stop_all();
 * sys_mgr->shutdown_all();
 * @endcode
 */
class ISystemManager {
   public:
    virtual ~ISystemManager() = default;

    // ========================================
    // 系统注册与获取
    // ========================================

    /**
     * @brief 注册系统
     * @param system 系统实例的共享指针
     *
     * 将系统添加到管理器。
     * 应在初始化前完成所有系统的注册。
     */
    virtual void register_system(std::shared_ptr<ISystem> system) = 0;

    /**
     * @brief 根据名称获取系统
     * @param name 系统名称
     * @return 系统的共享指针，未找到返回 nullptr
     */
    virtual std::shared_ptr<ISystem> get_system(std::string_view name) = 0;

    /**
     * @brief 获取所有已注册的系统
     * @return 系统列表（按优先级排序）
     */
    virtual std::vector<std::shared_ptr<ISystem>> get_all_systems() = 0;

    // ========================================
    // 生命周期管理（批量操作）
    // ========================================

    /**
     * @brief 初始化所有系统
     * @return 所有系统初始化成功返回 true，任一失败返回 false
     *
     * 按优先级从高到低依次调用各系统的 initialize()。
     * 如果某个系统初始化失败，会停止后续系统的初始化。
     */
    virtual bool initialize_all() = 0;

    /**
     * @brief 启动所有系统线程
     *
     * 等待 DAG 线程完成初始化，再启动图外系统。启动失败返回 false。
     */
    virtual bool start_all() = 0;

    /**
     * @brief 暂停所有系统
     *
     * 暂停场景节点并通知图外系统。DAG 尾阶段继续处理窗口命令和呈现。
     */
    virtual void pause_all() = 0;

    /**
     * @brief 恢复所有系统
     *
     * 调用所有系统的 resume()，恢复 update() 循环。
     */
    virtual void resume_all() = 0;

    /**
     * @brief 停止所有系统线程
     *
     * 调用所有系统的 stop()，停止并销毁工作线程。
     */
    virtual void stop_all() = 0;

    /**
     * @brief 关闭所有系统
     *
     * 按优先级从低到高依次调用各系统的 shutdown()。
     * 顺序与初始化相反，确保依赖关系正确。
     */
    virtual void shutdown_all() = 0;

    // ========================================
    // 同步控制
    // ========================================

    /**
     * @brief 同步点：等待所有系统完成当前帧
     *
     * 调用所有系统的 sync() 方法。
     * 用于需要栅栏同步的场景（如帧结束时同步）。
     */
    virtual void sync_all() = 0;

    // ========================================
    // 性能统计
    // ========================================

    /**
     * @brief 获取单个系统的统计信息
     * @param name 系统名称
     * @return 系统统计信息
     */
    virtual SystemStats get_system_stats(std::string_view name) = 0;

    /**
     * @brief 获取所有系统的统计信息
     * @return 所有系统的统计信息列表
     */
    virtual std::vector<SystemStats> get_all_stats() = 0;

    // ========================================
    // DAG 模式（单线程驱动多个系统）
    // ========================================

    /**
     * @brief 装配 DAG：把列出的系统收进一条线程，按依赖顺序执行
     *
     * 必须先 initialize_all()，因为这里要按名字取系统实例；而 systems 之间
     * 的 initialize 存在顺序依赖（见 SystemManager::initialize_all 的注释），
     * 在 initialize 过程中取系统会重入同一把非递归锁。
     *
     * 装配之后 start_all() 对这些系统不再各自建线程，而是在一条新线程上跑
     * FrameGraph；未列出的系统（Network / Script 等）行为不变。
     *
     * @param config 节点依赖、速率门控与本线程 tick 频率
     * @param error 失败原因（可为 nullptr）
     * @return 成功返回 true
     */
    virtual bool configure_dag(const SystemDagConfig& config, std::string* error = nullptr) = 0;

    /**
     * @brief 是否已装配 DAG
     */
    [[nodiscard]] virtual bool dag_enabled() const = 0;

    /**
     * @brief DAG 的可读 dump（执行序、逐节点统计、最近异常）
     */
    [[nodiscard]] virtual std::string dag_dump() const = 0;

    /**
     * @brief 设置 tick 边界阶段（P4）
     *
     * 在所有 DAG 节点之前执行一次，用于落地结构变更与全局环境参数。
     * 必须在 configure_dag() 之后、start_all() 之前调用；DAG 不存在时为空操作。
     */
    virtual void set_tick_boundary_hook(std::function<void()> hook) = 0;

    /**
     * @brief 设置 DAG 线程的启停钩子（P1）
     *
     * on_start 在 DAG 线程建立之后、on_stop 在请求停止之前各调用一次。
     * 内核不知道引擎的类型，因此 ECS 结构命令通道的"结算未消费请求"由装配方
     * （engine.cpp）通过这两个钩子注入。必须在 start_all() 之前调用；
     * DAG 不存在时为空操作。
     */
    virtual void set_dag_lifecycle_hooks(std::function<void()> on_start,
                                         std::function<void()> on_stop) = 0;
};

/**
 * @brief 创建系统管理器实例
 * @return 系统管理器的唯一指针
 */
std::unique_ptr<ISystemManager> create_system_manager();

}  // namespace Corona::Kernel
