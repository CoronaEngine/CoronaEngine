#include <diagnostics/thread_phase.h>
#include <diagnostics/verbose_logging.h>
#include <kernel/core/kernel_context.h>
#include <kernel/system/i_system_manager.h>
#include <horizon/core/logging.h>
#include <host/ui/display_config.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/ui_commands.h>
#include <host/ui/window_system.h>

#include <algorithm>
#include <atomic>
#include <chrono>

namespace Corona::Systems {

bool WindowSystem::initialize(Kernel::ISystemContext*) {
    auto& windows = UI::SdlWindowManager::instance();
    window_ = windows.create_main_window();
    if (!window_) return false;
    if (!SDL_ShowWindow(window_) || !windows.adopt_main_window(window_)) {
        windows.destroy_main_window(window_);
        return false;
    }
    sdl_initialized_ = true;
    return true;
}

WindowKey WindowSystem::create_window(const char* title, int width, int height) {
    if (!running_) return {};
    return UI::SdlWindowManager::instance().create_secondary_window(title, width, height);
}

bool WindowSystem::close_window(WindowKey key) {
    auto& manager = UI::SdlWindowManager::instance();
    const auto* window = manager.find(key);
    if (!window) return false;
    input_.release(key);
    if (window->is_main) running_ = false;
    manager.request_remove_surface(window->surface, std::chrono::milliseconds::zero());
    return true;
}

void WindowSystem::start() {
    // The DAG owner has acknowledged initialization. The host calls
    // pump_ui() on the main thread only after this point.
    running_ = true;
    state_ = Kernel::SystemState::running;
}

void WindowSystem::stop() {
    if (state_ == Kernel::SystemState::stopped) return;
    CFW_LOG_INFO("WindowSystem: Stop called (main thread mode)");
    running_ = false;

    input_.reset();
    // On cancelled startup some subscribers cannot progress until their
    // shutdown hooks run. Preserve the original tickets for shutdown().
    const auto timeout = std::chrono::seconds(state_ == Kernel::SystemState::running ? 10 : 0);
    if (!UI::SdlWindowManager::instance().close_all(timeout) && timeout.count())
        CFW_LOG_WARNING("Native window retirement deferred until shutdown");
    state_ = Kernel::SystemState::stopped;
}

void WindowSystem::update() {
    if (!running_ || !sdl_initialized_) {
        return;
    }

    using Clock = std::chrono::steady_clock;
    using namespace std::chrono;
    const auto now = Clock::now();
    if (next_frame_ > now) {
        static const auto wake = SDL_RegisterEvents(1);
        const auto wait = WindowEvents::instance().prepare_wait(ceil<milliseconds>(next_frame_ - now), [] {
            if (!wake) return;
            SDL_Event event{};
            event.type = wake;
            SDL_PushEvent(&event);
        });
        if (wait.count() > 0) SDL_WaitEventTimeout(nullptr, static_cast<int>(wait.count()));
    }

    if (!Corona::UiCommandChannel::instance().commands().drain().empty()) {
        SDL_ShowWindow(window_);
    }

    const auto frame_start = Clock::now();
    if (frame_start >= next_frame_) {
        const auto interval = duration_cast<Clock::duration>(seconds(1)) / get_target_fps();
        // Keep diagnostics responsive even with no native input.
        if (next_frame_ == Clock::time_point{} || frame_start - next_frame_ >= interval)
            next_frame_ = frame_start;
        next_frame_ += interval;
        Corona::Diagnostics::report_stuck_thread_phases();
    }

    auto& windows = UI::SdlWindowManager::instance();
    auto& events = WindowEvents::instance();
    const auto handle_feedback = [&] {
        for (const auto& reply : events.drain_feedback()) {
            auto* window = windows.find(reply.window);
            if (!window || window->removal) continue;
            if (reply.close) {
                close_window(reply.window);
                continue;
            }
            if (reply.reset_input) {
                window->caret = {};
                window->cursor = WindowInput::Cursor::Default;
                input_.release(reply.window);
            }
            if (reply.caret) window->caret = *reply.caret;
            if (reply.cursor) window->cursor = *reply.cursor;
        }
    };
    handle_feedback();
    if (!running_) return;
    windows.refresh_windows();
    input_.begin_batch(window_);
    SDL_Event event;
    // A busy input queue cannot starve close acknowledgements or the host pump.
    for (unsigned n = 0; n < 256 && SDL_PollEvent(&event); ++n) {
        if (event.type == SDL_EVENT_QUIT) {
            running_ = false;
            break;
        }
        auto* window = windows.find(UI::event_window_id(event));
        if (!window || window->removal ||
            (event.common.timestamp && event.common.timestamp < window->adopted_ns)) continue;
        if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            close_window(window->key());
            if (!running_) break;
            continue;
        }
        if (event.type >= SDL_EVENT_WINDOW_FIRST && event.type <= SDL_EVENT_WINDOW_LAST)
            windows.refresh_geometry(*window);
        input_.route(*window, event);
    }
    events.progress();
    handle_feedback();
    input_.sync_platform();
    windows.collect_closed();
    if (!running_) return;

    // Frame accounting. WindowSystem runs on the main thread, so SystemBase's thread loop never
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

float WindowSystem::get_actual_fps() const {
    const double total_ms = total_frame_ms_.load(std::memory_order_relaxed);
    const std::uint64_t frames = frame_count_.load(std::memory_order_relaxed);
    if (frames == 0 || total_ms <= 0.0) {
        return 0.0f;
    }
    return static_cast<float>(static_cast<double>(frames) * 1000.0 / total_ms);
}

float WindowSystem::get_average_frame_time() const {
    const std::uint64_t frames = frame_count_.load(std::memory_order_relaxed);
    if (frames == 0) {
        return 0.0f;
    }
    return static_cast<float>(total_frame_ms_.load(std::memory_order_relaxed) /
                              static_cast<double>(frames));
}

float WindowSystem::get_max_frame_time() const {
    return max_frame_ms_.load(std::memory_order_relaxed);
}

std::uint64_t WindowSystem::get_total_frames() const {
    return frame_count_.load(std::memory_order_relaxed);
}

void WindowSystem::reset_stats() {
    frame_count_.store(0, std::memory_order_relaxed);
    total_frame_ms_.store(0.0, std::memory_order_relaxed);
    max_frame_ms_.store(0.0f, std::memory_order_relaxed);
}

void WindowSystem::shutdown() {
    CFW_LOG_NOTICE("WindowSystem: Shutting down...");
    running_ = false;

    if (sdl_initialized_) {
        auto& manager = UI::SdlWindowManager::instance();
        input_.reset();
        if (!manager.close_all(std::chrono::seconds(5))) {
            CFW_LOG_ERROR("Retaining native windows while clients are still closing");
            return;
        }
        manager.destroy_main_window(window_);
        sdl_initialized_ = false;
    }
    CFW_LOG_INFO("WindowSystem: Shutdown complete");
}

}  // namespace Corona::Systems
