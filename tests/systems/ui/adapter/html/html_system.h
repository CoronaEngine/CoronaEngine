#pragma once

#include <kernel/system/i_system.h>
#include <systems/common/window/window_events.h>
#include <shared/presentation/cpu_ui_frame.h>
#include <map>
#include <string>

#include <atomic>
#include <memory>

namespace Corona::Html {

class HtmlService;

// The engine owns the service lifetime. The browser has its own message loop,
// independent of both the scene DAG and the native presentation pump.
class HtmlSystem final : public Kernel::ISystem, private WindowObserver {
   public:
    explicit HtmlSystem(std::shared_ptr<HtmlService> service, std::string entry = {});
    ~HtmlSystem() override;

    std::string_view get_name() const override { return "HTML"; }
    // Subscribe before the native window provider (40) reserves the first window.
    int get_priority() const override { return 41; }
    Kernel::SystemState get_state() const override { return state_.load(); }

    bool initialize(Kernel::ISystemContext*) override;
    void start() override;
    void update() override;
    void stop() override;
    void shutdown() override { stop(); }

    // Pausing simulation must leave browser input, timers and close events live.
    void pause() override {}
    void resume() override {}

    // An event-driven service has no engine ticks or single per-view frame rate.
    int get_target_fps() const override { return 0; }
    float get_actual_fps() const override { return 0; }
    float get_average_frame_time() const override { return 0; }
    float get_max_frame_time() const override { return 0; }
    std::uint64_t get_total_frames() const override { return 0; }
    void reset_stats() override {}

    // Owner thread only. All windows use the same configured application
    // document and permission policy. A window may remain without a page.
    [[nodiscard]] UiViewId view_for(WindowKey key) const;
    bool attach_page(WindowKey key);
    void detach_page(WindowKey key);

   private:
    struct Page {
        WindowInfo window;
        UiViewId view;
        std::uint64_t revision{};
        std::optional<WindowTicket> first_present;
        WindowGeometry sent{};
        bool visible = true;
        bool failed{};
    };
    struct Closing {
        WindowKey key;
        std::optional<WindowTicket> ticket;
    };
    void window_opened(const WindowInfo&) override;
    void window_changed(const WindowInfo&) override;
    void window_closing(WindowKey, WindowClose&) override;
    bool window_input(WindowKey, const WindowInput::Input&) override;
    void pump_windows(std::vector<WindowFeedback>&) override;
    std::chrono::milliseconds prepare_window_wait(std::chrono::milliseconds,
                                                  const std::function<void()>&) override;
    bool sync_geometry(Page& page);
    std::map<WindowKey, Page> pages_;
    std::map<UiViewId, Closing> closing_;
    std::string entry_;
    std::shared_ptr<HtmlService> service_;
    std::atomic<Kernel::SystemState> state_{Kernel::SystemState::idle};
};

// Supply the same service to any view consumers before engine.initialize().
[[nodiscard]] bool register_engine_module(std::shared_ptr<HtmlService> service, std::string entry = {});

}  // namespace Corona::Html
