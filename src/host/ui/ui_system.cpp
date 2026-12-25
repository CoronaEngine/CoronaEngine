#include <diagnostics/thread_phase.h>
#include <diagnostics/verbose_logging.h>
#include <kernel/core/kernel_context.h>
#include <kernel/system/i_system_manager.h>
#include <horizon/core/logging.h>
#include <host/ui/display_config.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/ui_commands.h>
#include <host/ui/ui_system.h>

#include <algorithm>
#include <atomic>
#include <chrono>

namespace Corona::Systems {

bool UiSystem::initialize(Kernel::ISystemContext* ctx) {
    CFW_LOG_NOTICE("UiSystem: Initializing...");

    CFW_LOG_NOTICE("UiSystem: Initializing SDL on the main thread...");
    if (!UI::initialize_sdl_ui(window_)) {
        CFW_LOG_ERROR("SDL/UI initialization failed.");
        panels_.shutdown();
        return false;
    }

    sdl_initialized_ = true;

    SDL_ShowWindow(window_);
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window_, &width, &height) || width <= 0 || height <= 0) {
        const auto fallback = UI::read_display_settings(0, 0);
        width = fallback.width;
        height = fallback.height;
    }
    if (!panels_.create_main(width, height, UI::SdlWindowManager::instance().main_surface())) {
        CFW_LOG_ERROR("Cannot bind the HTML workspace to Display");
        UI::SdlWindowManager::instance().cancel_startup(window_);
        sdl_initialized_ = false;
        return false;
    }

    CFW_LOG_NOTICE("UiSystem: Initialized successfully (main thread mode)");
    return true;
}

void UiSystem::start() {
    // The DAG owner has acknowledged initialization. The host calls
    // pump_ui() on the main thread only after this point.
    running_ = true;
    state_ = Kernel::SystemState::running;
}

void UiSystem::stop() {
    if (state_ == Kernel::SystemState::stopped) return;
    CFW_LOG_INFO("UiSystem: Stop called (main thread mode)");
    running_ = false;

    // Before startup there is no DAG owner to wait for. The final SDL
    // shutdown checks the same ticket after Display closes the channel.
    auto& manager = UI::SdlWindowManager::instance();
    if (auto* surface = manager.main_surface()) {
        const auto timeout = std::chrono::seconds(state_ == Kernel::SystemState::running ? 10 : 0);
        if (!manager.request_remove_surface(surface, timeout) && timeout.count())
            CFW_LOG_WARNING("Surface retirement deferred to DAG shutdown");
    }
    panels_.shutdown();
    state_ = Kernel::SystemState::stopped;
}

void UiSystem::update() {
    if (!running_ || !sdl_initialized_) {
        return;
    }

    using Clock = std::chrono::steady_clock;
    using namespace std::chrono;
    const auto now = Clock::now();
    if (next_frame_ > now) panels_.wait_for_work(ceil<milliseconds>(next_frame_ - now));

    if (!Corona::UiCommandChannel::instance().commands().drain().empty()) {
        SDL_ShowWindow(window_);
    }

    const auto frame_start = Clock::now();
    if (frame_start >= next_frame_) {
        const auto interval = duration_cast<Clock::duration>(seconds(1)) / get_target_fps();
        // Keep the host responsive even when the page emits no events.
        if (next_frame_ == Clock::time_point{} || frame_start - next_frame_ >= interval)
            next_frame_ = frame_start;
        next_frame_ += interval;
        Corona::Diagnostics::report_stuck_thread_phases();
    }

    UI::UiFrameContext context{window_, &running_, &panels_};
    frame_runner_.run_frame(context);
    if (!running_) return;

    // Frame accounting. UiSystem runs on the main thread, so SystemBase's thread loop never
    // times it; without this the UI row of the [UI/Frame] diagnostics reads avg=0.00ms, which
    // looks like "the UI layer is free" when it actually means "the UI layer was never measured".
    const double frame_ms = std::chrono::duration<double, std::milli>(
                                std::chrono::steady_clock::now() - frame_start)
                                .count();
    frame_count_.fetch_add(1, std::memory_order_relaxed);
    total_frame_ms_.store(total_frame_ms_.load(std::memory_order_relaxed) + frame_ms,
                          std::memory_order_relaxed);
    float previous_max = max_frame_ms_.load(std::memory_order_relaxed);
    while (static_cast<float>(frame_ms) > previous_max &&
           !max_frame_ms_.compare_exchange_weak(previous_max, static_cast<float>(frame_ms),
                                                std::memory_order_relaxed)) {
    }

    // Host poll frequency varies with input, so bound reports by wall time.
    if (Corona::Diagnostics::verbose_logging_enabled() && frame_start >= next_stats_report_) {
        next_stats_report_ = frame_start + seconds(5);
        if (auto* manager = Kernel::KernelContext::instance().system_manager()) {
            for (const auto& stats : manager->get_all_stats()) {
                CFW_LOG_INFO("[UI/Frame] system={} avg={:.2f}ms max={:.2f}ms target_fps={} update_hz={:.1f}",
                             stats.name,
                             stats.average_frame_time_ms,
                             stats.max_frame_time_ms,
                             stats.target_fps,
                             stats.actual_fps);
            }
        }
    }
}

float UiSystem::get_actual_fps() const {
    const double total_ms = total_frame_ms_.load(std::memory_order_relaxed);
    const std::uint64_t frames = frame_count_.load(std::memory_order_relaxed);
    if (frames == 0 || total_ms <= 0.0) {
        return 0.0f;
    }
    return static_cast<float>(static_cast<double>(frames) * 1000.0 / total_ms);
}

float UiSystem::get_average_frame_time() const {
    const std::uint64_t frames = frame_count_.load(std::memory_order_relaxed);
    if (frames == 0) {
        return 0.0f;
    }
    return static_cast<float>(total_frame_ms_.load(std::memory_order_relaxed) /
                              static_cast<double>(frames));
}

float UiSystem::get_max_frame_time() const {
    return max_frame_ms_.load(std::memory_order_relaxed);
}

std::uint64_t UiSystem::get_total_frames() const {
    return frame_count_.load(std::memory_order_relaxed);
}

void UiSystem::reset_stats() {
    frame_count_.store(0, std::memory_order_relaxed);
    total_frame_ms_.store(0.0, std::memory_order_relaxed);
    max_frame_ms_.store(0.0f, std::memory_order_relaxed);
}

void UiSystem::shutdown() {
    CFW_LOG_NOTICE("UiSystem: Shutting down...");
    running_ = false;

    panels_.shutdown();

    // 在主线程销毁已完成回收的 SDL 窗口。
    if (sdl_initialized_) {
        CFW_LOG_INFO("UiSystem: Shutting down SDL...");
        UI::shutdown_sdl_ui(window_);
        sdl_initialized_ = false;
    }

    CFW_LOG_INFO("UiSystem: Shutdown complete");
}

}  // namespace Corona::Systems
