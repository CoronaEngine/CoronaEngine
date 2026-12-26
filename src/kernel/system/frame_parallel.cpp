#include <kernel/system/frame_parallel.h>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace Corona::Kernel {

std::size_t FrameParallel::default_worker_count() {
    if (const char* configured = std::getenv("CORONA_FRAME_WORKERS");
        configured != nullptr && *configured != '\0') {
        std::size_t value{};
        const auto* end = configured + std::strlen(configured);
        const auto result = std::from_chars(configured, end, value);
        if (result.ec == std::errc{} && result.ptr == end) {
            return std::min<std::size_t>(value, 32);
        }
    }

    const std::size_t hardware = std::thread::hardware_concurrency();
    if (hardware <= 2) return 0;
    // active_thread_limit = helpers + caller。默认不占满硬件线程：给主线程/呈现/
    // 音频/脚本/GPU 驱动留出余量，并且总活跃线程不超过 12。
    const std::size_t active =
        std::min<std::size_t>(hardware - 2, kDefaultMaxActiveThreads);
    return active > 1 ? active - 1 : 0;
}

FrameParallel::FrameParallel(std::size_t worker_threads)
    : worker_limit_(worker_threads) {}

FrameParallel::~FrameParallel() { stop(); }

void FrameParallel::start() {
    if (worker_limit_ == 0) return;
    std::lock_guard lock{mutex_};
    if (stopping_) return;
    ensure_started_locked();
}

void FrameParallel::stop() {
    {
        std::lock_guard lock{mutex_};
        if (stopping_) return;
        stopping_ = true;
    }
    wake_cv_.notify_all();
    for (auto& worker : workers_) {
        if (worker.joinable()) worker.join();
    }
    workers_.clear();
}

void FrameParallel::ensure_started_locked() {
    if (workers_.size() >= worker_limit_) return;
    workers_.reserve(worker_limit_);
    for (std::size_t index = workers_.size(); index < worker_limit_; ++index) {
        workers_.emplace_back([this] { worker_main(); });
    }
}

void FrameParallel::worker_main() {
    tls_active_executor_ = this;
    std::size_t observed_generation = 0;
    for (;;) {
        Job* job = nullptr;
        {
            std::unique_lock lock{mutex_};
            wake_cv_.wait(lock, [&] {
                return stopping_ || generation_ != observed_generation;
            });
            if (stopping_) break;
            observed_generation = generation_;
            job = job_;
            if (job == nullptr) continue;
            ++job->running_workers;
        }

        drain(*job);

        bool notify_done = false;
        {
            std::lock_guard lock{mutex_};
            --job->running_workers;
            notify_done = job->running_workers == 0;
        }
        if (notify_done) done_cv_.notify_all();
    }
    tls_active_executor_ = nullptr;
}

void FrameParallel::drain(Job& job) {
    for (;;) {
        if (job.failed.load(std::memory_order_acquire)) return;
        const std::size_t chunk = job.next.fetch_add(1, std::memory_order_relaxed);
        if (chunk >= job.chunk_count) return;
        const std::size_t begin = chunk * job.chunk_size;
        const std::size_t end = std::min(job.count, begin + job.chunk_size);
        try {
            job.invoke(job.context, begin, end);
        } catch (...) {
            bool expected = false;
            if (job.failed.compare_exchange_strong(expected, true,
                                                   std::memory_order_acq_rel)) {
                std::lock_guard lock{job.error_mutex};
                job.error = std::current_exception();
            }
            return;
        }
    }
}

void FrameParallel::run_job(Job& job) {
    // 只有 DAG owner 会进入这里；串行化并发的外部调用者，避免共享 job_/generation_。
    std::lock_guard submit_lock{submit_mutex_};
    {
        std::lock_guard lock{mutex_};
        ensure_started_locked();
        job_ = &job;
        ++generation_;
    }
    wake_cv_.notify_all();

    FrameParallel* previous = tls_active_executor_;
    tls_active_executor_ = this;
    drain(job);
    {
        std::unique_lock lock{mutex_};
        done_cv_.wait(lock, [&] { return job.running_workers == 0; });
        job_ = nullptr;
    }
    tls_active_executor_ = previous;

    if (job.failed.load(std::memory_order_acquire)) {
        std::exception_ptr error;
        {
            std::lock_guard lock{job.error_mutex};
            error = job.error;
        }
        std::rethrow_exception(error);
    }
}

}  // namespace Corona::Kernel
