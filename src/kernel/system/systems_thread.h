/**
 * @file systems_thread.h
 * @brief 单条线程上按 DAG 顺序驱动多个 ISystem 的执行器
 *
 * 场景节点按 FrameGraph 的拓扑序运行。可选的 IDagTail 在同一条线程上
 * 初始化、执行和回收。场景暂停或中途失败时，尾阶段仍有一次执行机会。
 *
 * 与 FrameGraph 的分工：FrameGraph 只管拓扑序、门控、异常与统计；SystemsThread
 * 负责线程生命周期、tick 节拍（绝对 deadline，不累积漂移）、暂停/恢复，
 * 以及把 dt 喂给系统（ISystem::feed_frame_time）。
 */

#pragma once

#include <kernel/system/frame_graph.h>
#include <kernel/system/frame_parallel.h>
#include <kernel/system/dag_tail.h>
#include <kernel/system/i_system.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace Corona::Kernel {

/**
 * @brief 一个待纳入 DAG 的系统
 */
struct SystemsThreadNode {
    ISystem* system{nullptr};              ///< 目标系统（必须是已 initialize 的）
    std::vector<std::string_view> after;   ///< 必须先执行的其他系统名（可空）
    std::uint32_t period_ticks{1};         ///< 速率门控周期，1 = 每 tick 都跑
    std::uint32_t phase{0};                ///< 速率门控相位，必须 < period_ticks
};

/**
 * @brief SystemsThread 的装配参数
 */
struct SystemsThreadConfig {
    std::vector<SystemsThreadNode> nodes;
    std::uint32_t tick_rate{120};  ///< 本线程的 tick 频率（Hz）；0 表示不自动跑，只允许 run_once()
    IDagTail* tail{};
    std::function<void()> publish_tick{};
    /// 节点内并行辅助线程数（不含本线程）；0 表示完全内联执行。
    std::uint32_t worker_threads{0};
};

/**
 * @brief 单线程 DAG 执行器
 *
 * 线程模型：
 * - prepare() 必须在 start() 之前、在装配线程上调用一次；之后图不再变动
 * - start() 起一条线程，循环 run_tick()；stop() 之后才能析构
 * - 所有 FrameGraph 的写操作只在装配线程；运行期只有那条线程调用 run_tick()
 *   和 stats()，因此 FrameGraph 自身不加锁
 * - run_once() 供测试与"手动驱动"使用，要求线程未启动（或已暂停）
 *
 * 错误处理：
 * - 节点抛异常不会杀掉线程，也不会跨出 run_tick()：记录 failed_node/last_error
 *   并中止本 tick（等同一次掉帧），下一 tick 继续尝试
 * - 连续整理失败不在这里做熔断，交给上层：这里只把失败次数交出去
 */
class SystemsThread {
public:
    explicit SystemsThread(SystemsThreadConfig config);
    ~SystemsThread();

    SystemsThread(const SystemsThread&) = delete;
    SystemsThread& operator=(const SystemsThread&) = delete;

    /**
     * @brief 建图并编译（幂等：重复调用只会重新编译未变动的图）
     * @param error 失败原因（可为 nullptr）
     */
    bool prepare(std::string* error = nullptr);

    /**
     * @brief 启动执行线程；tick_rate == 0 时什么都不做（返回 false）
     */
    bool start();

    /**
     * @brief 暂停场景。已配置的呈现阶段仍按原频率工作。
     */
    void pause();

    /**
     * @brief 恢复循环
     */
    void resume();

    /**
     * @brief 停止线程并 join；可重复调用
     */
    void stop();

    /**
     * @brief 线程是否在跑（含暂停态）
     */
    [[nodiscard]] bool is_running() const;

    /**
     * @brief tick 边界阶段：在**所有节点之前**执行一次
     *
     * 它不是一个系统：没有数据依赖、不受 period_ticks 门控、必须先于所有节点。
     * 用来落地"结构变更"与"全局参数"这类**必须在遍历之前生效**的命令
     * （actor 创建/销毁、材质换绑、回调注册、Environment 标量）。
     *
     * 约定：
     * - 必须在 start() 之前设置（tick 线程只读该成员）
     * - 抛异常不会杀线程：本 tick 中止（等同掉帧），下一 tick 继续
     * - 耗时会累加进 FrameTickReport::total_ms
     */
    using TickBoundaryHook = std::function<void()>;
    void set_tick_boundary_hook(TickBoundaryHook hook);

    /**
     * @brief 线程启停钩子：start() 建好线程之后 / stop() 请求停止之前各调用一次
     *
     * 用来在**内核之外**收敛线程生命周期上的资源：例如 ECS 结构命令通道必须在
     * DAG 停止之前把仍在等待的请求以失败结算，否则调用方只能等到超时。
     * 内核不引用引擎的任何类型，钩子由装配方（engine.cpp）注入。
     *
     * 约定：
     * - 必须在 start() 之前设置（生命周期线程只读该成员）
     * - start/stop 钩子抛异常不会改变启停结果：记 ERROR 后继续
     * - stop 钩子只在真正 join 的那一次（线程还 joinable 时）调用
     */
    using LifecycleHook = std::function<void()>;
    void set_start_hook(LifecycleHook hook);
    void set_stop_hook(LifecycleHook hook);

    /// 最近一次边界阶段耗时（毫秒）
    [[nodiscard]] double last_boundary_ms() const {
        return last_boundary_ms_.load(std::memory_order_relaxed);
    }

    /**
     * @brief 手动跑一个 tick（测试/手动步进）
     *
     * 会推进帧号并记录统计，与线程循环里的行为一致。
     *
     * @param delta_seconds 本 tick 的时间步长（秒）
     */
    FrameTickReport run_once(double delta_seconds);

    /**
     * @brief 逐节点统计（快照，拷贝）
     *
     * 运行中调用也是安全的：内部加锁拷贝，不阻塞 tick。
     */
    [[nodiscard]] FrameGraphStats stats() const;

    /**
     * @brief 图的可读 dump（节点、顺序、统计、最近错误）
     */
    [[nodiscard]] std::string dump() const;

    [[nodiscard]] std::uint32_t tick_rate() const { return tick_rate_.load(std::memory_order_relaxed); }

    /// 运行期改 tick 频率（下一 tick 生效，不重启线程）
    void set_tick_rate(std::uint32_t hz);

    /// 已完成的 tick 数
    [[nodiscard]] std::uint64_t ticks() const { return ticks_.load(std::memory_order_relaxed); }

    [[nodiscard]] std::uint64_t cycles() const { return cycles_.load(std::memory_order_relaxed); }

    /// 最近一次节点异常文本；无异常时为空
    [[nodiscard]] std::string last_error() const;

    /// 节点异常累计次数（每次 failed tick 计一次）
    [[nodiscard]] std::uint64_t failures() const { return failures_.load(std::memory_order_relaxed); }

    /// 最近一次 tick 的墙钟总耗时（毫秒）
    [[nodiscard]] double last_tick_ms() const { return last_tick_ms_.load(std::memory_order_relaxed); }

    /// 历史最大 tick 墙钟耗时（毫秒）
    [[nodiscard]] double max_tick_ms() const { return max_tick_ms_.load(std::memory_order_relaxed); }

    /// 超过一个 tick 周期的次数：这条线能不能跟上 tick 频率的直接证据
    [[nodiscard]] std::uint64_t tick_overruns() const { return overruns_.load(std::memory_order_relaxed); }

    /// 节点平均耗时（毫秒），按系统名查询；不存在返回 -1
    [[nodiscard]] double node_average_ms(std::string_view system_name) const;

    /// 提供给测试/上层：图本身（只读）
    [[nodiscard]] const FrameGraph& graph() const { return graph_; }

    /// 当前 DAG 运行时拥有的帧内并行执行器（生命周期与 SystemsThread 相同）
    [[nodiscard]] FrameParallel* parallel() noexcept { return &parallel_; }
    [[nodiscard]] const FrameParallel* parallel() const noexcept { return &parallel_; }

private:
    void thread_loop(std::stop_token stop_token);
    void notify_state_change();
    void wait_until_tick(std::chrono::steady_clock::time_point deadline,
                         std::uint32_t rate, bool paused, std::stop_token stop_token);
    FrameTickReport tick_locked(double delta_seconds);
    void run_tail(FrameTickReport& report, bool paused);
    void record(const FrameTickReport& report, bool paused = false);
    /// 同一节点连续失败的上报与升级（不关引擎，但必须喊出来）
    void note_node_failure(const FrameTickReport& report, std::uint64_t tick);
    /// 记录单 tick 墙钟成本，用于预算超支统计
    void note_tick_cost(double cost_ms, double period_ms);
    /// 周期性把逐节点统计打到日志（节奏见 kStatsReportTicks）
    void log_stats(std::uint64_t tick_index) const;
    [[nodiscard]] double period_ms() const;

    SystemsThreadConfig config_;
    FrameParallel parallel_;
    FrameGraph graph_;
    /// 与 graph_ 节点一一对应的系统，下标即 FrameNodeId
    std::vector<ISystem*> systems_;
    std::atomic<std::uint32_t> tick_rate_;
    bool prepared_{false};
    TickBoundaryHook boundary_hook_;                  ///< 装配期设置，tick 线程只读
    LifecycleHook start_hook_;                        ///< 装配期设置，启停线程只读
    LifecycleHook stop_hook_;                         ///< 装配期设置，启停线程只读
    std::atomic<double> last_boundary_ms_{0.0};

    std::jthread thread_;
    mutable std::mutex state_mutex_;
    std::condition_variable_any wake_cv_;
    bool paused_{false};

    std::uint64_t next_tick_{0};
    std::atomic<std::uint64_t> ticks_{0};
    std::atomic<std::uint64_t> cycles_{0};
    FrameNodeStats tail_stats_{};
    std::atomic<std::uint64_t> failures_{0};
    std::atomic<double> last_tick_ms_{0.0};
    std::atomic<double> max_tick_ms_{0.0};
    std::atomic<double> cost_ms_total_{0.0};
    std::atomic<std::uint64_t> overruns_{0};
    std::atomic<std::uint64_t> last_delta_ns_{0};

    mutable std::mutex stats_mutex_;
    FrameGraphStats stats_snapshot_{};
    std::string last_error_;

    // 卡在同一个节点时的现场（只在 tick 线程写）
    FrameNodeId failing_node_{kInvalidFrameNodeId};
    std::uint64_t failing_ticks_{0};
    std::uint64_t failing_total_{0};
    bool failing_escalated_{false};

#ifdef _WIN32
    void* tick_timer_{};
    void* wake_event_{};
#endif
};

}  // namespace Corona::Kernel
