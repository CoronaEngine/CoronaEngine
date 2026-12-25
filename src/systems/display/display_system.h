#pragma once

#include <kernel/entity_id.h>
#include <core/gpu.h>
#include "cpu_surface_input.h"
#include "window_bindings.h"
#include "systems/common/image/surface_frame_coordinator.h"
#include "systems/display/surface_lifecycle_acks.h"
#include "systems/display/scene_present_cadence.h"
#include "systems/display/display_frame_commands.h"
#include "systems/display/display_surface_commands.h"
#include <kernel/event/i_event_stream.h>
#include <kernel/system/system_base.h>
#include <kernel/system/dag_tail.h>

#include <atomic>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Corona::Systems {
/**
 * @brief Display system
 *
 * The DAG consumes native surface commands and CPU snapshots before composing
 * the existing GPU layers. SDL windows and OS input stay on the host thread.
 */
class DisplaySystem : public Kernel::SystemBase, public Kernel::IDagTail {
   public:
    DisplaySystem();

    ~DisplaySystem() override;

    // ========================================
    // ISystem interface
    // ========================================

    std::string_view get_name() const override {
        return "Display";
    }

    int get_priority() const override {
        return 100;
    }

    bool initialize(Kernel::ISystemContext* ctx) override;
    void update() override;
    bool dag_enter() override;
    void dag_step(Kernel::DagSceneState scene) override;
    void dag_leave() override;

    [[nodiscard]] Kernel::ComponentAccess component_access() const override;
    void stop() override;
    void shutdown() override;

    // Non-blocking diagnostics. Surface creation can need the host's OS message
    // pump while holding frame_mutex_. An empty optional means retry later.
    [[nodiscard]] std::optional<Detail::CpuFrameReceipt> try_cpu_frame_receipt(void* surface);

   private:
    friend struct DisplayPixelTest;
    struct PendingLayer : Detail::ImageFrameMetadata {
        EntityId image_handle = 0;
        Detail::PublishedImage published_image;
    };

    struct SurfaceState {
        PendingLayer optics;
        std::optional<Display::SurfaceCompletionTicket> cpu_first_present;
    };

    struct UiLayerState {
        CpuFrameRef pending;
        CpuFrameInfo uploaded{};
        HardwareImage texture;
        Gpu::Submission upload;
        Gpu::Submission last_read;
    };

    struct FrameSignature {
        std::uint64_t format{}, displayer{}, width{}, height{};
        std::uint64_t image{}, frame{}, receipt{}, scene_width{}, scene_height{};
        std::uint64_t x{}, y{}, viewport_width{}, viewport_height{};
        UiViewId view{};
        std::uint64_t sequence{};
        bool operator==(const FrameSignature&) const = default;
    };

    struct CompositeResources {
        UiLayerState html;
        Gpu::Queue executor;
        HardwareImage output;
        uint32_t width = 0;
        uint32_t height = 0;
        // Retain the final output submission through resource replacement.
        // Producer consumed_receipts instead receive the earlier composite
        // submission, so their images can be reused while presentation waits.
        Gpu::Submission last_receipt;
        FrameSignature last_signature{};
        bool content_valid = false;
        std::uint64_t skipped_frames = 0;
        Detail::ScenePresentCadence scene_cadence;
        // Opt-in diagnostics count distinct scene frames accepted by present,
        // excluding UI-only refreshes and repeated presentations of old optics.
        std::array<std::uint64_t, 2> presented_optics_key{};
        std::chrono::steady_clock::time_point previous_optics_present{};
        std::vector<double> optics_present_intervals;
        double optics_present_elapsed_ms = 0.0;
    };

    Detail::PresentOutcome compose_and_present(
        HardwareDisplayer& displayer,
        void* surface,
        SurfaceState& state,
        CompositeResources& resources,
        HardwareImage& optics_image,
        const Gpu::Submission* optics_receipt,
        const std::function<void(const Gpu::Submission&)>& release_inputs);
    void upload_cpu_frame(std::uint64_t id, CompositeResources& resources);
    void release_composite(std::uint64_t id);
    void release_display();
    void device_lost(const std::string& message);
    std::thread::id owner_{};
    Kernel::DagSceneState scene_state_ = Kernel::DagSceneState::Complete;
    [[nodiscard]] static ComputePipeline<> create_composite_pipeline();
    bool ensure_composite_resources(CompositeResources& resources,
                                    uint32_t width,
                                    uint32_t height);
    /// tick 开头应用入站 surface 命令（原先是发布线程同步回调）
    void apply_pending_surface_commands();
    /// tick 开头应用入站帧命令（Optics / UI 帧就绪）
    void apply_pending_frame_commands();
    void apply_binding(void* surface, DisplaySurfaceCommand command);
    void handle_surface_changed(const Corona::DisplaySurfaceCommand& command);
    void handle_surface_removed(const Corona::DisplaySurfaceCommand& command);
    void handle_optics_frame(const Corona::OpticsFrameCommand& command);

    std::shared_ptr<Detail::ForwardCompletionFence>
        forward_completion_fence_;

    // Only the DAG owner mutates surface state. Diagnostic readers use
    // this mutex to snapshot the CPU receipts without touching GPU objects.
    std::mutex frame_mutex_;

    std::unordered_map<uint64_t, HardwareDisplayer> displayers_;
    std::unordered_map<uint64_t, void*> surfaces_;
    Detail::WindowBindings bindings_;
    std::unordered_map<uint64_t, Detail::CpuSurfaceInput> cpu_inputs_;
    std::unordered_map<uint64_t, SurfaceState> surface_states_;
    /// 该 surface 是否已经呈现过至少一帧完整场景；用于在场景缺帧时保持上一帧而不是闪成透明。
    std::unordered_map<uint64_t, bool> scene_presented_;
    /// 连续保持了多久没呈现（帧数）；用于限制保持策略，避免场景层长期缺席时窗口冻结。
    std::unordered_map<uint64_t, int> scene_hold_frames_;
    std::unordered_map<uint64_t, CompositeResources> composite_resources_;
    std::unordered_map<uint64_t, std::shared_ptr<Detail::SurfaceLifecycleAcks>>
        surface_acknowledgements_;
    std::unordered_set<uint64_t> removed_surfaces_;
    std::vector<void*> pending_surfaces_;  ///< Surfaces awaiting displayer creation (deferred to update thread)

    // Surfaces awaiting teardown. The removal event
    // is published synchronously from the main thread; its handler only buffers the
    // request here (+ a promise) and returns, then update() on the Display thread
    // GPU-idles and destroys the displayer/state before fulfilling the promise so the
    // main thread can safely destroy the OS window. See DisplaySurfaceRemovedEvent.
    struct PendingRemoval {
        void* surface = nullptr;
        Detail::SurfaceFrameCoordinator::Retirement retirement;
        std::shared_ptr<Detail::SurfaceLifecycleAcks> acknowledgements;
    };
    void retire_surfaces(std::vector<PendingRemoval>& removals);
    std::vector<PendingRemoval> pending_removals_;
    Detail::SurfaceFrameCoordinator surface_frame_coordinator_;

    // Compositing resources
    std::optional<ComputePipeline<>> composite_pipeline_;
    HardwareImage transparent_storage_;  ///< Sampled and storage fallback for missing layers
    std::atomic<bool> device_lost_ = false;
    std::atomic<bool> frame_submission_enabled_ = false;
    Kernel::ISystem* optics_system_ = nullptr;
    bool optics_system_queried_ = false;
};
}  // namespace Corona::Systems
