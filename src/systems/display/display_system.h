#pragma once

#include "window_bindings.h"
#include <systems/common/window/window_events.h>
#include <systems/common/image/image_reader.h>
#include <kernel/system/system_base.h>
#include <kernel/system/dag_tail.h>

#include <array>
#include <chrono>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace Corona::Systems {

// All presentation and GPU resources live on the DAG thread. Window events
// and binding revisions can arrive in either order, including during startup.
class DisplaySystem : public Kernel::SystemBase, public Kernel::IDagTail, private WindowObserver {
   public:
    DisplaySystem();
    ~DisplaySystem() override;
    std::string_view get_name() const override { return "Display"; }
    int get_priority() const override { return 100; }
    bool initialize(Kernel::ISystemContext*) override;
    void update() override;
    bool dag_enter() override;
    void dag_step(Kernel::DagSceneState scene) override;
    void dag_leave() override;
    [[nodiscard]] Kernel::ComponentAccess component_access() const override;
    void stop() override;
    void shutdown() override;
    [[nodiscard]] std::optional<ImageReceipt> try_layer_receipt(WindowKey window, LayerId layer);

   private:
    friend struct DisplayPixelTest;
    using Clock = std::chrono::steady_clock;
    using Ticket = Display::SurfaceCompletionTicket;

    struct LayerSignature {
        std::uint64_t revision{}, receipt{};
        Detail::ImageFrameMetadata frame{};
        bool operator==(const LayerSignature&) const = default;
    };
    struct FrameSignature {
        std::uint32_t width{}, height{}, format{};
        std::array<LayerSignature, layer_count> layers{};
        bool operator==(const FrameSignature&) const = default;
    };
    struct Layer {
        LayerBindingChanged binding{};
        ImageReader reader;
        Clock::time_point last_change{};
        void cancel();
    };
    struct Window {
        void* native{};
        std::optional<HardwareDisplayer> displayer;
        std::vector<Ticket> registrations;
        std::array<Layer, layer_count> layers;
        Gpu::Queue queue;
        HardwareImage output;
        Gpu::Submission last_receipt;
        FrameSignature last_signature{};
        bool cache_valid{}, has_content{};
        std::uint64_t skipped_frames{};
    };

    void window_opened(const WindowInfo& window) override;
    void window_closing(WindowKey key, WindowClose& close) override;
    void pump_windows(std::vector<WindowFeedback>& feedback) override;
    // Native owner thread only. No presentation resources cross this map.
    std::map<WindowKey, Ticket> opening_;
    void apply(PresentationOpened event);
    void apply(PresentationClosed event);
    void apply(LayerBindingChanged event);
    void bind(LayerBindingChanged event);
    void register_pending();
    void retire(WindowKey key);
    using Inputs = std::array<std::optional<ImageLease>, layer_count>;
    void submit_composite(Window& window, Inputs& inputs, std::uint32_t width,
                          std::uint32_t height, bool encode_srgb);
    void compose_and_present(Window& window);
    void device_lost(const std::string& message);
    [[nodiscard]] static ComputePipeline<> create_composite_pipeline();

    std::thread::id owner_{};
    bool initialized_{}, device_lost_{};
    Kernel::DagSceneState scene_state_ = Kernel::DagSceneState::Complete;
    std::optional<ComputePipeline<>> composite_pipeline_;
    HardwareImage transparent_storage_;
    Detail::WindowBindings bindings_;
    std::map<WindowKey, Window> windows_;
    // Snapshots only. Never hold this lock across a GPU or platform call.
    std::mutex diagnostics_mutex_;
    std::map<WindowKey, std::array<ImageReceipt, layer_count>> receipts_;
};

}  // namespace Corona::Systems
