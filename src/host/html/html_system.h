#pragma once

#include <kernel/system/i_system.h>

#include <atomic>
#include <memory>

namespace Corona::Html {

class HtmlService;

// The engine owns the service lifetime. The browser has its own message loop,
// independent of both the scene DAG and the native presentation pump.
class HtmlSystem final : public Kernel::ISystem {
   public:
    explicit HtmlSystem(std::shared_ptr<HtmlService> service);
    ~HtmlSystem() override;

    std::string_view get_name() const override { return "HTML"; }
    // UI (40) can open its first view during initialize().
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

   private:
    std::shared_ptr<HtmlService> service_;
    std::atomic<Kernel::SystemState> state_{Kernel::SystemState::idle};
};

// Supply the same service to any view consumers before engine.initialize().
[[nodiscard]] bool register_engine_module(std::shared_ptr<HtmlService> service);

}  // namespace Corona::Html
