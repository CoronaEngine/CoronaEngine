#pragma once

/// 帧内 fork-join 执行器。
///
/// 它只负责把一次已经划分好的纯 CPU 工作切片并等待全部完成：
/// - 调用线程（DAG owner）也参与执行；
/// - worker 不拥有 tick、ECS 或 GPU 队列，提交与写回仍由调用线程完成；
/// - worker_threads == 0 时完全内联执行，保持原有串行语义；
/// - 在 worker 内或已处于其他 FrameParallel 批处理中再次调用时自动内联，避免嵌套等待；
/// - worker 线程常驻并复用，不在帧内创建/销毁线程。
///
/// 默认线程预算：总活跃线程（含调用线程）不超过 min(hardware_concurrency - 2, 12)，
/// 且至少保留 2 个硬件线程给主线程、呈现、音频、脚本和驱动。环境变量
/// CORONA_FRAME_WORKERS 可覆盖辅助线程数（0 表示关闭并行）。

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <exception>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace Corona::Kernel {

class FrameParallel {
   public:
    /// 默认配置下，包含调用线程在内的帧并行线程数上限
    static constexpr std::size_t kDefaultMaxActiveThreads = 12;

    /// worker_threads 只计算辅助线程；调用线程参与执行但不计入该参数。
    explicit FrameParallel(std::size_t worker_threads = 0);
    ~FrameParallel();

    FrameParallel(const FrameParallel&) = delete;
    FrameParallel& operator=(const FrameParallel&) = delete;

    /// 读取 CORONA_FRAME_WORKERS / 硬件线程数后的默认辅助线程数
    [[nodiscard]] static std::size_t default_worker_count();

    /// 提前创建常驻 worker，避免首帧第一次 fork 时才起线程；可重复调用。
    void start();

    [[nodiscard]] std::size_t worker_count() const noexcept { return worker_limit_; }
    [[nodiscard]] bool enabled() const noexcept { return worker_limit_ != 0; }
    /// 包含调用线程在内的最大同时执行线程数
    [[nodiscard]] std::size_t active_thread_limit() const noexcept { return worker_limit_ + 1; }

    /**
     * @brief 将 [0, count) 切成若干连续区间并执行 fn(begin, end)
     *
     * fn 可以写按 begin/end 划分的输出数组，但不能写共享对象（调用方负责保证不同区间
     * 写不同元素）。分块边界只由 count/min_chunk/线程预算决定，不随 worker 调度变化。
     * 任一分块抛异常时停止领取新分块，等待已在执行的分块返回后在同一调用线程重抛。
     */
    template <typename Fn>
    void parallel_for(std::size_t count, std::size_t min_chunk, Fn&& fn) {
        if (count == 0) return;
        using Callable = std::remove_reference_t<Fn>;
        static_assert(std::is_invocable_v<Callable&, std::size_t, std::size_t>,
                      "FrameParallel::parallel_for expects fn(begin, end)");

        if (count == 1 || worker_limit_ == 0 || min_chunk >= count ||
            tls_active_executor_ != nullptr) {
            fn(std::size_t{0}, count);
            return;
        }
        if (min_chunk == 0) min_chunk = 1;

        const std::size_t total_threads = worker_limit_ + 1;
        const std::size_t chunks_by_min = (count + min_chunk - 1) / min_chunk;
        const std::size_t target_chunks =
            std::min(count, total_threads * 4);  // 动态领取，降低长尾；上限避免调度开销
        const std::size_t chunks = std::max<std::size_t>(
            1, std::min(chunks_by_min, target_chunks));
        const std::size_t chunk_size = (count + chunks - 1) / chunks;
        const std::size_t chunk_count = (count + chunk_size - 1) / chunk_size;

        Job job;
        job.count = count;
        job.chunk_size = chunk_size;
        job.chunk_count = chunk_count;
        job.context = const_cast<void*>(static_cast<const void*>(std::addressof(fn)));
        job.invoke = [](void* context, std::size_t begin, std::size_t end) {
            (*static_cast<Callable*>(context))(begin, end);
        };
        run_job(job);
    }

    template <typename Fn>
    void parallel_for(std::size_t count, Fn&& fn) {
        parallel_for(count, std::size_t{1}, std::forward<Fn>(fn));
    }

   private:
    struct Job {
        std::size_t count{};
        std::size_t chunk_size{};
        std::size_t chunk_count{};
        std::atomic<std::size_t> next{0};
        std::atomic<bool> failed{false};
        std::mutex error_mutex;
        std::exception_ptr error;
        void* context{};
        void (*invoke)(void*, std::size_t, std::size_t){};
        std::size_t running_workers{};  ///< 由 mutex_ 保护
    };

    void run_job(Job& job);
    void drain(Job& job);
    void worker_main();
    void ensure_started_locked();
    void stop();

    inline static thread_local FrameParallel* tls_active_executor_ = nullptr;

    std::size_t worker_limit_{0};
    std::mutex submit_mutex_;  ///< 外部调用串行化；避免两个批次复用同一 job_
    std::mutex mutex_;
    std::condition_variable wake_cv_;
    std::condition_variable done_cv_;
    std::vector<std::thread> workers_;
    Job* job_{nullptr};
    std::size_t generation_{0};
    bool stopping_{false};
};

}  // namespace Corona::Kernel
