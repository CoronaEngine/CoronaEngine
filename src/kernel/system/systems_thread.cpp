/**
 * @file systems_thread.cpp
 * @brief 单线程 DAG 执行器实现
 */

#include <diagnostics/verbose_logging.h>
#include <kernel/system/systems_thread.h>
#include <future>

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

#include "horizon/core/logging.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace Corona::Kernel {
namespace {

using Clock = std::chrono::steady_clock;

thread_local DagObserver current_observer{};

/// 每这么多 tick 打一次逐节点统计：120Hz 下约 5s，与 WindowSystem 的 [UI/Frame] 节奏对齐
constexpr std::uint64_t kStatsReportTicks = 600;
/// 同一个节点连续失败多少 tick 后升级成 ERROR（120Hz 下约 2.5s）
constexpr std::uint64_t kNodeFailureEscalationTicks = 300;
/// 持续失败时重复喊话的周期（120Hz 下 5s，与统计同节奏）
constexpr std::uint64_t kNodeFailureReportTicks = 600;

/// 单次 tick 允许的最大 dt：暂停/断点/长阻塞之后不要让物理与动画一次性跳太远
constexpr double kMaxDeltaSeconds = 0.25;

/// 追赶上限：落后超过这么多 tick 就重新对齐 deadline，不做逐帧补跑
constexpr std::uint64_t kMaxCatchUpTicks = 4;

double to_ms(Clock::duration d) {
    return std::chrono::duration<double, std::milli>(d).count();
}

}  // namespace

SystemsThread::SystemsThread(SystemsThreadConfig config)
    : config_(std::move(config)),
      tick_rate_(config_.tick_rate) {
    systems_.reserve(config_.nodes.size());
#ifdef _WIN32
    tick_timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                         TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (tick_timer_) wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
#endif
}

SystemsThread::~SystemsThread() {
    stop();
#ifdef _WIN32
    if (wake_event_) CloseHandle(wake_event_);
    if (tick_timer_) CloseHandle(tick_timer_);
#endif
}

bool SystemsThread::prepare(std::string* error) {
    graph_ = FrameGraph{};
    systems_.clear();
    prepared_ = false;

    // 第一遍：登记节点，同时建立 "系统名 → 节点 id" 映射（依赖按名字给）
    for (const auto& spec : config_.nodes) {
        if (spec.system == nullptr) {
            if (error) *error = "systems thread: null system in node list";
            return false;
        }
        const std::string_view name = spec.system->get_name();
        FrameNodeDesc desc;
        desc.name = std::string{name};
        desc.period_ticks = std::max<std::uint32_t>(1, spec.period_ticks);
        desc.phase = desc.period_ticks > 0 ? spec.phase % desc.period_ticks : 0;
        ISystem* system = spec.system;
        desc.access = system->component_access();
        desc.body = [system](const FrameTick& tick) {
            if (current_observer) current_observer(DagActivity::Node, system->get_name(), 0);
            system->feed_frame_time(static_cast<float>(tick.delta_seconds), tick.tick);
            system->update();
            return FrameNodeStatus::ran;
        };
        try {
            systems_.push_back(system);
            graph_.add_node(std::move(desc));
        } catch (const std::invalid_argument& ex) {
            if (error) *error = std::string{"systems thread: "} + ex.what();
            return false;
        }
    }

    // 第二遍：把 "after 系统名" 解析成节点 id。这里允许构造出环，
    // 由 compile() 拒绝 —— 正是 set_dependencies() 存在的理由。
    for (std::size_t i = 0; i < config_.nodes.size(); ++i) {
        const auto& spec = config_.nodes[i];
        if (spec.after.empty()) continue;

        std::vector<FrameNodeId> deps;
        deps.reserve(spec.after.size());
        for (const std::string_view dep_name : spec.after) {
            bool found = false;
            for (std::size_t j = 0; j < config_.nodes.size(); ++j) {
                if (config_.nodes[j].system->get_name() == dep_name) {
                    deps.push_back(static_cast<FrameNodeId>(j));
                    found = true;
                    break;
                }
            }
            if (!found) {
                if (error) {
                    *error = "systems thread: node '" + std::string{spec.system->get_name()} +
                             "' depends on unknown system '" + std::string{dep_name} + "'";
                }
                return false;
            }
        }
        graph_.set_dependencies(static_cast<FrameNodeId>(i), std::move(deps));
    }

    if (!graph_.compile(error)) {
        return false;
    }

    prepared_ = true;
    return true;
}

bool SystemsThread::start() {
    if (is_running()) return true;
    if (!prepared_) {
        if (!prepare(nullptr)) return false;
    }
    if (tick_rate_.load(std::memory_order_relaxed) == 0) {
        // 不自动驱动：保留手动 run_once() 模式（例如编辑器里逐帧调试）
        return false;
    }

    {
        std::lock_guard lock{state_mutex_};
        paused_ = false;
        next_tick_ = 0;
    }
    std::promise<bool> ready;
    auto result = ready.get_future();
    std::promise<void> start_ticks;
    thread_ = std::jthread{[this, ready = std::move(ready), gate = start_ticks.get_future()]
                           (std::stop_token token) mutable {
        current_observer = config_.observer;
        if (current_observer) current_observer(DagActivity::ThreadStart, {}, 0);
        auto fail = [&](std::string message) {
            std::lock_guard lock(stats_mutex_);
            last_error_ = std::move(message);
            CFW_LOG_ERROR("[SystemsThread] {}", last_error_);
        };
        bool initialized = false;
        try {
            initialized = !config_.tail || config_.tail->dag_enter();
            if (!initialized) fail("DAG tail initialization failed");
        } catch (const std::exception& error) {
            fail(error.what());
        } catch (...) {
            fail("unknown DAG tail initialization failure");
        }
        ready.set_value(initialized);
        if (initialized) {
            // ECS ownership is published on the calling thread before tick 0.
            gate.wait();
            thread_loop(token);
        }
        if (config_.tail) {
            try {
                config_.tail->dag_leave();
            } catch (const std::exception& error) {
                fail(error.what());
            } catch (...) {
                fail("unknown DAG tail shutdown failure");
            }
        }
        if (current_observer) current_observer(DagActivity::ThreadStop, {}, 0);
        current_observer = nullptr;
    }};
    if (!result.get()) {
        thread_.join();
        return false;
    }

    // 启动钩子：在调用方线程上执行（此时 DAG 线程已经存在，下一 tick 会走到边界阶段）。
    if (start_hook_) {
        try {
            start_hook_();
        } catch (const std::exception& e) {
            CFW_LOG_ERROR("[SystemsThread] start hook failed: {}", e.what());
        } catch (...) {
            CFW_LOG_ERROR("[SystemsThread] start hook failed: unknown exception");
        }
    }
    start_ticks.set_value();
    return true;
}

void SystemsThread::pause() {
    {
        std::lock_guard lock{state_mutex_};
        paused_ = true;
    }
    notify_state_change();
}

void SystemsThread::resume() {
    {
        std::lock_guard lock{state_mutex_};
        paused_ = false;
        // 恢复后不要把暂停期间的时间一次性补回来
        next_tick_ = 0;
    }
    notify_state_change();
}

void SystemsThread::stop() {
    if (thread_.joinable()) {
        // 停止钩子：在请求停止之前执行，这样"正在停止"期间到达的请求会立刻被拒绝，
        // 队列里未消费的请求也会在这里被结算，而不是等调用方超时。
        if (stop_hook_) {
            try {
                stop_hook_();
            } catch (const std::exception& e) {
                CFW_LOG_ERROR("[SystemsThread] stop hook failed: {}", e.what());
            } catch (...) {
                CFW_LOG_ERROR("[SystemsThread] stop hook failed: unknown exception");
            }
        }
        thread_.request_stop();
        {
            std::lock_guard lock{state_mutex_};
            paused_ = false;
        }
        notify_state_change();
        thread_.join();
    }
}

bool SystemsThread::is_running() const {
    return thread_.joinable();
}

void SystemsThread::set_tick_rate(std::uint32_t hz) {
    {
        std::lock_guard lock{state_mutex_};
        tick_rate_.store(hz, std::memory_order_relaxed);
    }
    notify_state_change();
}

void SystemsThread::notify_state_change() {
#ifdef _WIN32
    if (wake_event_) SetEvent(wake_event_);
#endif
    wake_cv_.notify_all();
}

void SystemsThread::wait_until_tick(Clock::time_point deadline, std::uint32_t rate, bool paused,
                                    std::stop_token stop_token) {
    std::unique_lock lock{state_mutex_};
    const auto interrupted = [&] { return stop_token.stop_requested() || paused_ != paused || tick_rate() != rate; };
#ifdef _WIN32
    // MSVC rounds condition-variable timeouts up to whole milliseconds.
    // Use one interruptible, relative timer without changing the system timer period.
    if (wake_event_) {
        using TimerUnit = std::chrono::duration<std::int64_t, std::ratio<1, 10'000'000>>;
        const HANDLE handles[]{wake_event_, tick_timer_};
        while (!interrupted()) {
            const auto remaining = deadline - Clock::now();
            if (remaining <= Clock::duration::zero()) return;
            LARGE_INTEGER due{};
            due.QuadPart = -std::chrono::ceil<TimerUnit>(remaining).count();
            if (!SetWaitableTimer(tick_timer_, &due, 0, nullptr, nullptr, FALSE)) break;
            lock.unlock();
            const auto result = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
            lock.lock();
            if (result == WAIT_FAILED) break;
        }
    }
#endif
    wake_cv_.wait_until(lock, deadline, interrupted);
}

double SystemsThread::period_ms() const {
    const auto hz = tick_rate_.load(std::memory_order_relaxed);
    return hz == 0 ? 0.0 : 1000.0 / static_cast<double>(hz);
}

FrameTickReport SystemsThread::run_once(double delta_seconds) {
    if (config_.tail)
        throw std::logic_error("run_once cannot drive a thread-owned presentation stage");
    FrameTickReport report = tick_locked(delta_seconds);
    record(report);
    return report;
}

void SystemsThread::set_tick_boundary_hook(TickBoundaryHook hook) {
    boundary_hook_ = std::move(hook);
}

void SystemsThread::set_start_hook(LifecycleHook hook) {
    start_hook_ = std::move(hook);
}

void SystemsThread::set_stop_hook(LifecycleHook hook) {
    stop_hook_ = std::move(hook);
}

FrameTickReport SystemsThread::tick_locked(double delta_seconds) {
    const double dt = std::clamp(delta_seconds, 0.0, kMaxDeltaSeconds);
    const std::uint64_t tick = ticks_.load(std::memory_order_relaxed);
    FrameTickReport report;

    // ---- tick 边界阶段 ----
    // 结构变更与全局参数必须在任何节点开始遍历之前落地，否则节点看到的
    // 视图会在本 tick 内变化。异常策略与节点一致：中止本 tick，不死线程。
    double boundary_ms = 0.0;
    if (boundary_hook_) {
        const auto started = std::chrono::steady_clock::now();
        try {
            boundary_hook_();
        } catch (const std::exception& e) {
            last_boundary_ms_.store(0.0, std::memory_order_relaxed);
            report.completed = false;
            report.error = std::string("tick boundary: ") + e.what();
            CFW_LOG_ERROR("[SystemsThread/Boundary] tick={} 边界阶段异常：{} —— 本 tick 中止，"
                          "所有节点都不执行",
                          tick, e.what());
            return report;
        } catch (...) {
            last_boundary_ms_.store(0.0, std::memory_order_relaxed);
            report.completed = false;
            report.error = "tick boundary: unknown exception";
            CFW_LOG_ERROR("[SystemsThread/Boundary] tick={} 边界阶段抛出未知异常 —— 本 tick 中止",
                          tick);
            return report;
        }
        boundary_ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - started)
                          .count();
        last_boundary_ms_.store(boundary_ms, std::memory_order_relaxed);
    }

    if (prepared_) {
        report = graph_.run_tick(FrameTick{tick, dt});
    }
    report.total_ms += boundary_ms;
    // Publish once per successful tick, including ticks on which rate-gated
    // systems were idle. The boundary can still have applied external edits.
    if (report.completed && config_.publish_tick) {
        const auto started = Clock::now();
        try {
            config_.publish_tick();
        } catch (const std::exception& error) {
            report.completed = false;
            report.error = std::string("tick publication: ") + error.what();
        } catch (...) {
            report.completed = false;
            report.error = "tick publication: unknown exception";
        }
        if (!report.completed) CFW_LOG_ERROR("[SystemsThread] tick={} {}", tick, report.error);
        report.total_ms += to_ms(Clock::now() - started);
    }
    return report;
}

void SystemsThread::run_tail(FrameTickReport& report, bool paused) {
    if (!config_.tail) return;
    const auto name = config_.tail->get_name();
    if (current_observer) current_observer(DagActivity::Node, name, 0);
    const auto begin = Clock::now();
    auto& stats = tail_stats_;
    auto failed = [&](const char* reason) {
        ++stats.failures;
        ++stats.consecutive_failures;
        report.completed = false;
        if (!report.error.empty()) report.error += " | ";
        report.error += std::string(name) + ": " + reason;
        CFW_LOG_ERROR("[SystemsThread/Tail] {}: {}", name, reason);
    };
    try {
        config_.tail->dag_step(paused ? DagSceneState::Paused :
                               report.completed ? DagSceneState::Complete : DagSceneState::Failed);
        stats.consecutive_failures = 0;
    } catch (const std::exception& error) {
        failed(error.what());
    } catch (...) {
        failed("unknown exception");
    }
    stats.last_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    ++stats.invocations;
    stats.average_ms += (stats.last_ms - stats.average_ms) / static_cast<double>(stats.invocations);
    stats.max_ms = std::max(stats.max_ms, stats.last_ms);
    report.total_ms += stats.last_ms;
}

void SystemsThread::record(const FrameTickReport& report, bool paused) {
    const auto tick = cycles_.fetch_add(1, std::memory_order_relaxed);
    if (!paused) ticks_.fetch_add(1, std::memory_order_relaxed);
    last_tick_ms_.store(report.total_ms, std::memory_order_relaxed);
    if (!report.completed) {
        failures_.fetch_add(1, std::memory_order_relaxed);
        note_node_failure(report, tick);
    } else if (failing_node_ != kInvalidFrameNodeId) {
        CFW_LOG_INFO("[SystemsThread/NodeFail] system={} recovered after {} ticks ({} failures total)",
                     graph_.node_name(failing_node_), failing_ticks_, failing_total_);
        failing_node_ = kInvalidFrameNodeId;
        failing_ticks_ = 0;
        failing_total_ = 0;
        failing_escalated_ = false;
    }

    // 统计快照与最后一帧错误：运行期读取方（编辑器/诊断）随时可能来取
    FrameGraphStats snapshot = graph_.snapshot_stats();
    if (config_.tail)
        snapshot.nodes.push_back({kInvalidFrameNodeId, config_.tail->get_name(), tail_stats_});
    std::lock_guard lock{stats_mutex_};
    stats_snapshot_ = std::move(snapshot);
    if (!report.error.empty()) {
        last_error_ = report.error;
    }
}

void SystemsThread::note_node_failure(const FrameTickReport& report, std::uint64_t tick) {
    const FrameNodeId node =
        report.failed_node != kInvalidFrameNodeId ? report.failed_node : report.stopped_on;
    if (node == kInvalidFrameNodeId) {
        return;
    }

    if (node != failing_node_) {
        failing_node_ = node;
        failing_ticks_ = 1;
        failing_total_ = 1;
        failing_escalated_ = false;
        CFW_LOG_ERROR("[SystemsThread/NodeFail] system={} tick={} error={} —— 本帧在 {} 处中止，"
                      "它之后的节点本 tick 不执行",
                      graph_.node_name(node), tick, report.error, graph_.node_name(report.stopped_on));
        return;
    }

    ++failing_ticks_;
    ++failing_total_;

    // 同一个节点连续失败：先按周期喊一次，再在超过升级阈值时明确说"链路已经停了"。
    // 不在这里关引擎（那会把编辑器一起带走），但也不能默不作声——否则表现就是
    // "画面不动、进程还在、日志干净"，比直接崩掉更难查。
    if (!failing_escalated_ && failing_ticks_ >= kNodeFailureEscalationTicks) {
        failing_escalated_ = true;
        CFW_LOG_ERROR("[SystemsThread/NodeFail] system={} 已连续失败 {} tick（约 {:.1f}s），"
                      "依赖它的下游节点在此期间一次都没有执行；按这条链路的上游查起",
                      graph_.node_name(node), failing_ticks_,
                      static_cast<double>(failing_ticks_) * period_ms() / 1000.0);
        return;
    }
    if (failing_ticks_ % kNodeFailureReportTicks == 0) {
        CFW_LOG_WARNING("[SystemsThread/NodeFail] system={} still failing ({} ticks, last error={})",
                        graph_.node_name(node), failing_ticks_, report.error);
    }
}

void SystemsThread::thread_loop(std::stop_token stop_token) {
    using namespace std::chrono_literals;

    auto last = Clock::now();
    auto deadline = last;
    Clock::duration previous_period{};
    while (!stop_token.stop_requested()) {
        std::uint32_t rate;
        bool paused;
        {
            std::unique_lock lock{state_mutex_};
            if ((paused_ && !config_.tail) || tick_rate() == 0) {
                wake_cv_.wait(lock, [&] {
                    return stop_token.stop_requested() || ((!paused_ || config_.tail) && tick_rate() != 0);
                });
                last = Clock::now();
                previous_period = {};
            }
            if (stop_token.stop_requested()) break;
            rate = tick_rate();
            paused = paused_;
        }

        const auto period_ns = std::chrono::nanoseconds{1'000'000'000 / rate};
        if (period_ns.count() <= 0) {
            previous_period = {};
            std::this_thread::sleep_for(1ms);
            continue;
        }

        const auto now = Clock::now();
        const double dt = std::min(std::chrono::duration<double>(now - last).count(), kMaxDeltaSeconds);
        last = now;

        const auto begin = Clock::now();
        auto report = paused ? FrameTickReport{} : tick_locked(dt);
        run_tail(report, paused);
        record(report, paused);
        const auto cost = Clock::now() - begin;
        if (current_observer)
            current_observer(DagActivity::TickEnd, {}, std::chrono::duration_cast<std::chrono::nanoseconds>(cost).count());
        note_tick_cost(std::chrono::duration<double, std::milli>(cost).count(),
                       static_cast<double>(period_ns.count()) / 1e6);

        const std::uint64_t tick_index = cycles_.load(std::memory_order_relaxed);
        if (tick_index != 0 && tick_index % kStatsReportTicks == 0 &&
            Corona::Diagnostics::verbose_logging_enabled()) {
            log_stats(tick_index);
        }

        // 从上次目标时刻推进，避免每次唤醒的迟到量累积成帧间漂移。
        // Optics 重帧或调度延迟最多抵扣一个周期，暂停和变频后重新对齐。
        const Clock::duration period = period_ns;
        if (previous_period != period) deadline = begin;
        deadline = std::max(deadline + period, begin);
        previous_period = period;
        wait_until_tick(deadline, rate, paused, stop_token);
        if (stop_token.stop_requested()) break;

        // 落后太多（例如一次长阻塞）就重新对齐，不做逐帧补跑
        const auto behind = Clock::now() - deadline;
        if (behind > period_ns * static_cast<std::int64_t>(kMaxCatchUpTicks)) {
            last = Clock::now();
            previous_period = {};
        }
    }
}

FrameGraphStats SystemsThread::stats() const {
    std::lock_guard lock{stats_mutex_};
    return stats_snapshot_;
}

void SystemsThread::note_tick_cost(double cost_ms, double period_ms) {
    cost_ms_total_.fetch_add(cost_ms, std::memory_order_relaxed);
    if (cost_ms > max_tick_ms_.load(std::memory_order_relaxed)) {
        max_tick_ms_.store(cost_ms, std::memory_order_relaxed);
    }
    // 超预算的 tick 数才是"这条线能不能跟上 tick 频率"的直接证据：
    // 平均耗时好看但每 10 帧爆一次，体感就是周期性卡顿。
    if (period_ms > 0.0 && cost_ms > period_ms) {
        overruns_.fetch_add(1, std::memory_order_relaxed);
    }
}

void SystemsThread::log_stats(std::uint64_t tick_index) const {
    const FrameGraphStats snapshot = stats();
    const auto rate = tick_rate_.load(std::memory_order_relaxed);
    const double rate_d = static_cast<double>(rate == 0 ? 1 : rate);
    const double total_ms = last_tick_ms_.load(std::memory_order_relaxed);
    CFW_LOG_INFO("[SystemsThread/Frame] tick={} rate={}Hz last_tick={:.2f}ms avg_tick={:.2f}ms max_tick={:.2f}ms overruns={} failures={}",
                 tick_index, rate, total_ms,
                 static_cast<double>(tick_index) == 0.0
                     ? 0.0
                     : cost_ms_total_.load(std::memory_order_relaxed) / static_cast<double>(tick_index),
                 max_tick_ms_.load(std::memory_order_relaxed),
                 overruns_.load(std::memory_order_relaxed),
                 failures_.load(std::memory_order_relaxed));
    // 逐节点：invocations 折算成实际 update_hz，gated_out 说明被速率门控跳过了多少次。
    // 这两个数就是判断"这个系统是不是真的按目标频率在跑"的唯一依据。
    for (const auto& node : snapshot.nodes) {
        const auto& s = node.stats;
        const double hz = tick_index == 0
                              ? 0.0
                              : static_cast<double>(s.invocations) * rate_d / static_cast<double>(tick_index);
        CFW_LOG_INFO("[SystemsThread/Node] system={} avg={:.2f}ms max={:.2f}ms update_hz={:.1f} gated={} disabled={}",
                     node.name, s.average_ms, s.max_ms, hz, s.gated_out, s.disabled_out);
    }
}

std::string SystemsThread::dump() const {
    std::string text = graph_.dump();
    if (config_.tail) text += "\n# tail: " + std::string(config_.tail->get_name());
    text += "\n# systems_thread\n";
    text += "  tick_rate=" + std::to_string(tick_rate_.load(std::memory_order_relaxed)) + "Hz";
    text += "  ticks=" + std::to_string(ticks_.load(std::memory_order_relaxed));
    text += "  failures=" + std::to_string(failures_.load(std::memory_order_relaxed));
    text += "  last_tick_ms=" + std::to_string(last_tick_ms_.load(std::memory_order_relaxed));
    text += "\n";
    const std::string error = last_error();
    if (!error.empty()) {
        text += "  last_error=" + error + "\n";
    }
    return text;
}

std::string SystemsThread::last_error() const {
    std::lock_guard lock{stats_mutex_};
    return last_error_;
}

double SystemsThread::node_average_ms(std::string_view system_name) const {
    const FrameGraphStats snapshot = stats();
    for (const auto& node : snapshot.nodes) {
        if (node.name == system_name) {
            return node.stats.average_ms;
        }
    }
    return -1.0;
}

}  // namespace Corona::Kernel
