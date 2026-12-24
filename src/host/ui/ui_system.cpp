#include <diagnostics/thread_phase.h>
#include <kernel/core/kernel_context.h>
#include <kernel/system/i_system_manager.h>
#include <horizon/core/logging.h>
#include <core/shared_data_hub.h>
#include <host/ui/camera_viewport_manager.h>
#include <host/ui/display_config.h>
#include <host/ui/sdl/sdl_window_manager.h>
#include <host/ui/ui_commands.h>
#include <host/ui/ui_system.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

namespace Corona::Systems {

bool UiSystem::initialize(Kernel::ISystemContext* ctx) {
    CFW_LOG_NOTICE("UiSystem: Initializing...");

    CFW_LOG_NOTICE("UiSystem: Initializing SDL and UI backend in main thread...");
    if (!UI::initialize_sdl_ui(window_, vulkan_backend_)) {
        CFW_LOG_ERROR("SDL/UI initialization failed.");
        panels_.shutdown();
        return false;
    }

    sdl_initialized_ = true;
    running_ = true;

    SDL_ShowWindow(window_);
    int width = 0, height = 0;
    if (!SDL_GetWindowSize(window_, &width, &height) || width <= 0 || height <= 0) {
        const auto fallback = UI::read_display_settings(0, 0);
        width = fallback.width;
        height = fallback.height;
    }
    panels_.create_main(width, height,
        reinterpret_cast<std::uintptr_t>(UI::native_surface_from_sdl_window(window_)));

    CFW_LOG_NOTICE("UiSystem: Initialized successfully (main thread mode)");
    state_ = Kernel::SystemState::running;
    return true;
}

void UiSystem::start() {
    // The host calls pump_ui() on the main thread.
    state_ = Kernel::SystemState::running;
}

void UiSystem::stop() {
    if (state_ == Kernel::SystemState::stopped) return;
    CFW_LOG_INFO("UiSystem: Stop called (main thread mode)");
    running_ = false;

    // Submit all removals before waiting on any one of them. If the scene is
    // stalled, Display::stop() retires outstanding surfaces after the DAG joins.
    // shutdown_sdl_ui checks the same tickets before releasing native windows.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    auto& manager = UI::SdlWindowManager::instance();
    std::vector<void*> surfaces;
    manager.for_each_window([&](const UI::ManagedWindow& managed) {
        if (managed.surface) surfaces.push_back(managed.surface);
    });
    for (void* surface : surfaces)
        manager.request_remove_surface(surface, std::chrono::milliseconds(0));
    for (void* surface : surfaces) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (!manager.request_remove_surface(surface, remaining))
            CFW_LOG_WARNING("UiSystem: surface {} retirement deferred until Display stop", surface);
    }

    std::vector<std::uintptr_t> camera_handles;
    for (const auto& [tab_id, panel] : panels_.panels()) {
        if (panel.camera_view) {
            if (auto record = UI::CameraViewportManager::instance().find_by_tab(tab_id)) {
                camera_handles.push_back(record->camera_handle);
            }
        }
    }
    panels_.shutdown();

    while (!camera_handles.empty() && std::chrono::steady_clock::now() < deadline) {
        std::erase_if(camera_handles, [](const EntityId camera_handle) {
            auto camera =
                Corona::find_camera(camera_handle);
            return !camera || camera->surface == nullptr;
        });
        if (!camera_handles.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    if (!camera_handles.empty()) {
        CFW_LOG_ERROR("UiSystem: camera shutdown deadline expired; remaining handles={}",
                      camera_handles.size());
    }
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
    const bool present = frame_start >= next_frame_;
    if (present) {
        const auto interval = duration_cast<Clock::duration>(seconds(1)) / get_target_fps();
        // Carry sub-millisecond overshoot forward without rendering a burst
        // of catch-up frames when a GPU submission or window move ran late.
        if (next_frame_ == Clock::time_point{} || frame_start - next_frame_ >= interval)
            next_frame_ = frame_start;
        next_frame_ += interval;
        Corona::Diagnostics::report_stuck_thread_phases();
    }

    UI::UiFrameContext context{window_, vulkan_backend_.get(), &running_, &panels_};
    frame_runner_.run_frame(context, present);
    if (!present || !running_) return;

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

    // Periodic per-system frame times. The engine already samples these (SystemBase::get_average_frame_time
    // / get_max_frame_time -> SystemStats) but nothing ever consumed them, so a report like "the editor
    // feels laggy" had no way to be attributed to a layer. One line per system per 600 frames (~10 s at
    // 60 fps) is cheap and answers "which system is eating the frame?" without a profiler.
    if (frame_count_.load(std::memory_order_relaxed) % 600 == 0) {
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

    // 清理 SDL 和 UI 后端 (必须在主线程)
    if (sdl_initialized_) {
        CFW_LOG_INFO("UiSystem: Shutting down SDL and UI backend...");
        UI::shutdown_sdl_ui(window_, vulkan_backend_);
        sdl_initialized_ = false;
    }

    CFW_LOG_INFO("UiSystem: Shutdown complete");
}

}  // namespace Corona::Systems
