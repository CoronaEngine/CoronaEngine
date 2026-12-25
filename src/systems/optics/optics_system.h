#pragma once

#include <core/gpu.h>
#include <kernel/event/i_event_stream.h>
#include <kernel/system/system_base.h>
#include <core/shared_data_hub.h>
#include <systems/common/image/published_image.h>
#include <systems/common/image/presentation_events.h>
#include <systems/common/window/window_events.h>
#include <systems/optics/vision_pipeline_key.h>
#include <systems/optics/vision_scene_resource.h>

#include <chrono>
#include <cstdint>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// 前向声明 Hardware 结构体
struct Hardware;

namespace ocarina {
class Device;
}

namespace Corona::Systems {

class GeometrySystem;  // 前向声明，用于 LOD 查询

namespace Vision {
struct VisionBuildResult;  // 定义见 vision/vision_geometry_adapter.h
class VisionZeroCopyBridge;  // 定义见 vision/vision_zero_copy_bridge.h
}  // namespace Vision

/**
 * @brief 光学系统 (Optics System)
 *
 * 负责场景光学渲染、光线追踪、GPU 资源管理和渲染管线控制。
 * 运行在独立线程，以 120 FPS 渲染场景。
 */

class OpticsSystem : public Kernel::SystemBase, private WindowObserver {
   public:
    OpticsSystem();
    ~OpticsSystem() override;

    // ========================================
    // ISystem 接口实现
    // ========================================

    std::string_view get_name() const override {
        return "Optics";
    }

    int get_priority() const override {
        return 90;  // 高优先级，在显示系统之后初始化
    }

    /**
     * @brief 初始化光学系统
     * @param ctx 系统上下文
     * @return 初始化成功返回 true
     */
    bool initialize(Kernel::ISystemContext* ctx) override;

    /**
     * @brief 每帧渲染
     *
     * 在独立线程中调用，执行场景光学渲染
     */
    void update() override;

    // Queue an explicit camera target. An empty key detaches the camera.
    // Native handles never enter the camera command queue.
    [[nodiscard]] bool set_camera_window(EntityId camera, WindowKey window);

    [[nodiscard]] Kernel::ComponentAccess component_access() const override;

    /**
     * @brief 关闭光学系统
     *
     * 清理所有 GPU 资源和渲染管线
     */
    void shutdown() override;

   private:
    void window_opened(const WindowInfo& window) override;
    void window_changed(const WindowInfo& window) override;
    void window_closing(WindowKey key, WindowClose&) override;
    void retire_closed_windows();
    std::mutex window_mutex_;
    std::map<WindowKey, WindowGeometry> active_windows_;
    friend struct VisionEngineSceneTest;
    friend struct VisionDeviceLifetimeTest;
    /// Apply a frame's camera/transform commands and publish committed camera state.
    void apply_camera_and_transform_updates();
    bool initialize_hardware_resources();
    bool initialize_render_pipelines();
    /// Allocate visibility and depth targets for camera-follow UI meshes.
    void ensure_ui_view_resources(EntityId camera_handle,
                                  uint32_t width,
                                  uint32_t height,
                                  uint64_t frame_index);
    void evict_idle_ui_view_resources(uint64_t frame_index);
    struct RenderView {
        EntityId scene_handle{};
        EntityId camera_handle{};
        CameraVisionRenderMode vision_mode{CameraVisionRenderMode::PathTracing};
        bool participating_media{false};
    };
    struct LockedRenderView {
        const SceneDevice* scene{nullptr};
        // Camera settings are small value data. Never hold their storage lock
        // across shader compilation, GPU execution or presentation waits.
        CameraDevice camera;
    };
    struct RenderFramePlan {
        std::vector<RenderView> views;
        bool has_cameras{false};
    };
    [[nodiscard]] RenderFramePlan build_render_frame_plan();
    [[nodiscard]] std::optional<LockedRenderView> lock_render_view(
        const RenderView& view);
    void optics_pipeline(uint64_t frame_index);
    void process_pending_screenshots(EntityId camera_handle, HardwareImage& render_target,
                                     uint32_t width, uint32_t height);



    // Vision 相关私有方法
    bool init_vision_lazy();  ///< 首次渲染时初始化 Vision
    void run_vision_frame(uint64_t frame_index,
                         const std::vector<RenderView>& views);

    using VisionPipelineKey = Vision::VisionPipelineKey;
    using VisionPipelineKeyHash = Vision::VisionPipelineKeyHash;
    using VisionSceneResource = Vision::VisionSceneResource;
    struct VisionPipelineRuntime;

    VisionPipelineRuntime& get_or_create_runtime(const VisionPipelineKey& key);
    VisionPipelineRuntime& active_vision_runtime();
    struct VisionCameraFeedback {
        std::optional<nlohmann::json> restir_effective, restir_applied;
        std::optional<nlohmann::json> pt_effective, reblur_effective, relax_effective;
        std::optional<nlohmann::json> reblur_contexts;
    };
    void publish_vision_camera_feedback(EntityId camera_handle,
                                       const VisionCameraFeedback& feedback);
    bool prepare_vision_camera_view(VisionPipelineRuntime& runtime,
                                   EntityId camera_handle,
                                   uint32_t width, uint32_t height,
                                   bool denoise, bool accumulation, bool stable_planes = true,
                                   CameraVisionDenoiser denoiser = CameraVisionDenoiser::Scene,
                                   const nlohmann::json& reblur_settings = nlohmann::json::object(),
                                   const nlohmann::json& relax_settings = nlohmann::json::object(),
                                   const nlohmann::json& pt_settings = nlohmann::json::object(),
                                   const nlohmann::json& restir_settings = nlohmann::json::object(),
                                   VisionCameraFeedback* deferred_feedback = nullptr,
                                   std::size_t imported_media_count = 0);
    VisionPipelineKey make_vision_pipeline_key(Corona::CameraVisionRenderMode mode) const;
    std::shared_ptr<VisionSceneResource> get_or_create_vision_scene_resource();
    void release_unused_vision_scene_resources();
    void evict_idle_vision_runtimes(uint64_t frame_index);
    void activate_single_vision_runtime_key(const VisionPipelineKey& key);
    void clear_vision_runtimes();
    void shutdown_vision_backend();

    void apply_vision_render_mode(Corona::CameraVisionRenderMode mode);
    bool load_engine_built_vision_scene(Corona::CameraVisionRenderMode mode);
    bool initialize_engine_built_vision_runtime(VisionPipelineRuntime& runtime,
                                                const VisionPipelineKey& key);

    /// 计算当前 SharedDataHub 场景的轻量签名，用于检测动态变化
    /// （几何拓扑 / transform / 材质参数 / materialColor / visible）。
    // A caller holding a scene lock must pass that scene to avoid locking it again.
    std::size_t compute_vision_scene_signature(const SceneDevice* locked_scene = nullptr,
                                               const VisionPipelineRuntime* runtime = nullptr,
                                               bool use_bound_materials = false) const;

    /// 同步场景并刷新各视图的着色数据和光源。
    /// 仅静态材质参数变化时复用几何和加速结构，其余情况重新准备几何。
    /// 返回本次重建的统计结果，供去抖/重试逻辑区分"空场景"与"数据未就绪"。
    Vision::VisionBuildResult rebuild_vision_scene(VisionPipelineRuntime& runtime);

    /// 去抖检测：若签名变化则触发（延迟）重建，覆盖导入/导出/参数调整等动态操作。
    void sync_vision_scene_topology(VisionPipelineRuntime& runtime);
    void sync_vision_dynamic_scene(VisionPipelineRuntime& runtime);
    bool sync_engine_vision_lighting(VisionPipelineRuntime& runtime, const EnvironmentDevice& environment);

    Corona::CameraVisionRenderMode current_vision_render_mode_{
        Corona::CameraVisionRenderMode::PathTracing};
    std::size_t last_vision_mode_conflict_signature_{0};
    std::optional<VisionPipelineKey> active_vision_runtime_key_;
    // Declared before the dependents so they are also destroyed first during
    // ordinary C++ destruction. Normal engine shutdown releases this explicitly.
    std::unique_ptr<ocarina::Device> vision_device_;
    std::unordered_map<VisionPipelineKey,
                       std::unique_ptr<VisionPipelineRuntime>,
                       VisionPipelineKeyHash>
        vision_runtimes_;
    std::shared_ptr<VisionSceneResource> vision_scene_resource_;


    // ========================================================================
    // Per-surface optics render output
    // ========================================================================
    // Each surface has its own final image and shared-storage handle so rendering
    // cameras to different surfaces does not overwrite their outputs. DisplaySystem
    // composites each surface independently.
    struct SurfaceRenderTarget {
        Detail::PublishedImage published_image;
        WindowKey bound_window{};
        int bound_fps{};
        ImagePlacement placement{};
        HardwareImage final_output;        ///< RGBA16F final output owned by this surface.
        HardwareImage ui_overlay;          ///< Pass 2 camera-follow actor overlay
        HardwareImage ui_warped_overlay;   ///< LFD-warped UI overlay for Stereo3D mode
        EntityId image_handle = 0;   ///< ImageStorage handle owned by this surface.
        uint32_t width = 0;                ///< Current output image width in pixels.
        uint32_t height = 0;
        uint64_t last_used_frame = 0;      ///< Last Optics update that acquired this target; used for idle eviction.
    };

    /// Acquire, create, or resize a surface target and refresh last_used_frame.
    /// width/height specify the current camera resolution; surface must not be null.
    SurfaceRenderTarget& acquire_surface_target(WindowKey window, uint32_t width,
                                                uint32_t height, uint64_t frame_index);
    SurfaceRenderTarget& acquire_offscreen_screenshot_target(EntityId camera_handle,
                                                             uint32_t width,
                                                             uint32_t height,
                                                             uint64_t frame_index);

    /// Release GPU images and storage handles for targets unused by any camera
    /// beyond the idle threshold, reclaiming resources as viewports come and go.
    void evict_idle_surface_targets(uint64_t frame_index);
    void release_surface_target(SurfaceRenderTarget& target);
    void evict_idle_offscreen_screenshot_targets(uint64_t frame_index);

    /// 在 target.final_output 上就地合成跟随相机的 UI，返回是否记录了绘制命令。
    /// 调用方负责等待背景图像就绪、提交命令和发布结果。
    bool compose_surface_ui_overlay(Gpu::Stream& stream,
                                    EntityId camera_handle,
                                    const CameraDevice& camera,
                                    const SceneDevice& scene,
                                    SurfaceRenderTarget& target,
                                    const ViewportUiState& ui_state,
                                    uint64_t frame_index);

    std::map<WindowKey, SurfaceRenderTarget> surface_targets_;
    std::uint64_t binding_revision_{};
    std::unordered_map<std::uintptr_t, SurfaceRenderTarget> offscreen_screenshot_targets_;
    /// 空闲多少帧后回收一个 surface 目标（约 2s @120fps）。
    static constexpr uint64_t kSurfaceTargetIdleEvictFrames = 240;

    struct UiPassLogState {
        bool has_state = false;
        bool has_follow_camera_instances = false;
        bool stereo_ui = false;
        std::uint32_t instance_count = 0;
        std::uint32_t width = 0;
        std::uint32_t height = 0;
    };
    std::unordered_map<std::uintptr_t, UiPassLogState> ui_pass_log_states_;

    struct UiViewResources;
    std::unordered_map<std::uintptr_t, std::unique_ptr<UiViewResources>>
        ui_view_resources_;
    static constexpr uint64_t kUiViewIdleEvictFrames = 240;

    std::unique_ptr<Hardware> hardware_;
    std::chrono::steady_clock::duration explicit_render_interval_{};
    std::chrono::steady_clock::time_point next_render_update_{};

    // LOD 系统引用（渲染时查询 LOD 缓冲）
    GeometrySystem* geometry_system_ = nullptr;
    bool geometry_system_queried_ = false;  // 避免每帧重试失败的获取

    // Vision 后端状态
    bool vision_initialized_{false};
    std::chrono::steady_clock::time_point next_vision_init_attempt_{};

    // ---- Vision 动态场景同步（脏标记 + 去抖全量重建）----
    static constexpr uint32_t kVisionRebuildDebounceFrames = 3;  ///< 稳定该帧数后才重建

    // Incomplete builds never advance the applied signature. Repeated failures
    // back off to a five-second retry while preserving the last complete scene.
    static constexpr uint32_t kVisionRebuildMaxRetries = 30;  ///< 重试上限（约 0.5s @60fps）

    // ---- Vision 外部场景加载（跨线程：事件写请求，渲染线程消费）----

    struct PendingScreenshot {
        EntityId camera_handle = 0;
        std::string file_path;
        std::shared_ptr<std::promise<bool>> completion_promise;
        std::chrono::steady_clock::time_point expires_at{};
        unsigned render_frames{};
        unsigned warmup_frames{};
        std::string timings_path;
    };
    // Only requests promoted before draining camera commands may use this frame.
    std::vector<PendingScreenshot> incoming_screenshots_;
    std::vector<PendingScreenshot> pending_screenshots_;
    std::mutex screenshot_mutex_;
    void drain_screenshot_commands();
    void begin_screenshot_frame();
    bool has_pending_screenshot(EntityId camera_handle);
    // A zero camera handle cancels every request during shutdown.
    void fail_pending_screenshots(EntityId camera_handle);
    void fail_expired_pending_screenshots();
    void fail_unrenderable_pending_screenshots();
};

}  // namespace Corona::Systems
