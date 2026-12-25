#pragma once

#include <SDL3/SDL.h>
#include <kernel/event/i_event_stream.h>
#include <kernel/system/i_system.h>
#include <host/ui/window_input.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>

namespace Corona::Systems {

// SDL and native input are confined to the application's owner thread.
// Keep the existing system name for SDK and provider lookup compatibility.
class WindowSystem final : public Kernel::ISystem {
   public:
    [[nodiscard]] WindowKey create_window(const char* title, int width, int height);
    bool close_window(WindowKey key);

    // ========================================
    // ISystem 接口实现
    // ========================================

    [[nodiscard]] std::string_view get_name() const override { return "UI"; }
    [[nodiscard]] int get_priority() const override { return 40; }

    bool initialize(Kernel::ISystemContext* ctx) override;
    void update() override;
    void shutdown() override;

    // stop() drains UI surfaces while the DAG consumers are still running.
    // Engine calls it before SystemManager::stop_all(); repeated calls are safe.
    void start() override;
    void stop() override;

    void pause() override {}
    void resume() override {}

    // 状态和帧率
    [[nodiscard]] Kernel::SystemState get_state() const override { return state_; }
    [[nodiscard]] int get_target_fps() const override { return 60; }

    // 性能统计：WindowSystem 运行在主线程，没有 SystemBase 的线程循环为它计时，所以这里
    // 如实测量 update() 自身的耗时（与 SystemBase::thread_loop 的口径一致：帧时间 =
    // 一次 update() 的墙钟耗时，fps = 帧数 / 帧耗时之和）。
    // 原先这三个 getter 硬编码返回 0，会让 [UI/Frame] 诊断里的 UI 行读起来像"UI 不耗时"，
    // 而它其实是"未测量"——两者必须区分开。
    [[nodiscard]] float get_actual_fps() const override;
    [[nodiscard]] float get_average_frame_time() const override;
    [[nodiscard]] float get_max_frame_time() const override;
    [[nodiscard]] std::uint64_t get_total_frames() const override;
    void reset_stats() override;

    /**
     * @brief 检查 UI 系统是否仍在运行
     * @return 如果用户关闭了窗口返回 false
     */
    [[nodiscard]] bool is_running() const { return running_; }

   private:
    Kernel::SystemState state_ = Kernel::SystemState::idle;

    UI::WindowInputRouter input_;
    std::chrono::steady_clock::time_point next_frame_{};
    std::chrono::steady_clock::time_point next_stats_report_{};
    bool running_ = false;
    SDL_Window* window_ = nullptr;

    bool sdl_initialized_ = false;

    // 帧统计（由 update() 在 UI 主线程写入，可能被其它线程读取，故用原子量）。
    std::atomic<std::uint64_t> frame_count_{0};
    std::atomic<double> total_frame_ms_{0.0};  ///< update() 耗时累加（毫秒）
    std::atomic<float> max_frame_ms_{0.0f};    ///< 单次 update() 最大耗时（毫秒）
};

}  // namespace Corona::Systems
