#include "../common/shader_layouts.h"
#include "dsl/api/shader.h"
#include OCARINA_SHADER(shaders/composite.comp.glsl)
#include "presentation_surface.h"
#include <systems/display/display_frame_commands.h>
#include <kernel/engine_events.h>
#include <horizon/core/logging.h>
#include <kernel/event/i_event_stream.h>
#include <core/shared_data_hub.h>
#include <core/gpu_audit.h>
#include <diagnostics/ui_frame_trace.h>
#include <systems/display/display_system.h>
#include <systems/display/display_surface_commands.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <exception>
#include <ranges>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

namespace {
struct PixelExtent {
    uint32_t width = 0;
    uint32_t height = 0;

    [[nodiscard]] explicit operator bool() const noexcept {
        return width != 0 && height != 0;
    }
};


[[nodiscard]] bool is_vulkan_device_lost_message(std::string_view message) {
    return message.find("VK_ERROR_DEVICE_LOST") != std::string_view::npos ||
           message.find("VkResult=-4") != std::string_view::npos ||
           message.find("Vulkan device is lost") != std::string_view::npos ||
           message.find("Queue acquire skipped because the Vulkan device is lost") != std::string_view::npos ||
           message.find("vkGetSemaphoreCounterValue returned UINT64_MAX") != std::string_view::npos;
}
}  // namespace

namespace Corona::Systems {

Kernel::ComponentAccess DisplaySystem::component_access() const {
    Kernel::ComponentAccess access;
    access.read<ImageDevice>();
    return access;
}

DisplaySystem::DisplaySystem() {
    int fps = 120;
    if (const char* setting = std::getenv("CORONA_DISPLAY_MAX_FPS")) {
        const std::string_view text(setting);
        int parsed{};
        const auto result = std::from_chars(text.data(), text.data() + text.size(), parsed);
        if (result.ec == std::errc{} && result.ptr == text.data() + text.size())
            fps = std::clamp(parsed, 1, 240);
    }
    set_target_fps(fps);
}
DisplaySystem::~DisplaySystem() {
    stop();
    shutdown();
}

std::optional<Detail::CpuFrameReceipt> DisplaySystem::try_cpu_frame_receipt(void* surface) {
    std::unique_lock lock(frame_mutex_, std::try_to_lock);
    if (!lock) return std::nullopt;
    const auto it = cpu_inputs_.find(reinterpret_cast<uint64_t>(surface));
    return it != cpu_inputs_.end() ? it->second.receipt() : Detail::CpuFrameReceipt{};
}

void DisplaySystem::handle_surface_changed(
    const Corona::DisplaySurfaceCommand& command) {
    if (command.surface == nullptr) {
        if (!bindings_.native(command.window)) bindings_.retire(command.window);
        if (command.registration_ticket) {
            command.registration_ticket->fail(
                "Display surface registration failed: surface is null");
        }
        return;
    }

    const auto surface_id = reinterpret_cast<uint64_t>(command.surface);
    std::shared_ptr<Detail::SurfaceLifecycleAcks> acknowledgements;
    std::string rejection;
    bool cancelled = false;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (device_lost_.load(std::memory_order_acquire)) {
            rejection =
                "Display surface registration failed: Vulkan device is lost";
        } else if (!bindings_.can_register(command.window, command.surface)) {
            rejection = "Display surface registration cancelled: stale generation";
            cancelled = true;
        } else if (!surface_frame_coordinator_.activate(surface_id)) {
            rejection =
                "Display surface registration cancelled: removal is pending";
            cancelled = true;
        } else {
            const bool begins_new_lifetime =
                removed_surfaces_.erase(surface_id) != 0;
            auto& stored = surface_acknowledgements_[surface_id];
            if (begins_new_lifetime || !stored) {
                stored = std::make_shared<Detail::SurfaceLifecycleAcks>(
                    forward_completion_fence_);
            }
            acknowledgements = stored;
            surfaces_[surface_id] = command.surface;
            cpu_inputs_.try_emplace(surface_id);
            bindings_.registered(command.window, command.surface, [this](void* surface, auto binding) {
                apply_binding(surface, std::move(binding));
            });
            pending_surfaces_.push_back(command.surface);
        }
    }

    if (acknowledgements) {
        acknowledgements->add_registration(command.registration_ticket);
    } else {
        if (!bindings_.native(command.window)) bindings_.retire(command.window);
        if (!command.registration_ticket) return;
        if (cancelled) {
            command.registration_ticket->cancel(std::move(rejection));
        } else {
            command.registration_ticket->fail(std::move(rejection));
        }
    }
}

void DisplaySystem::handle_surface_removed(
    const Corona::DisplaySurfaceCommand& command) {
    if (command.surface == nullptr) {
        if (!bindings_.native(command.window)) bindings_.retire(command.window);
        Detail::SurfaceLifecycleAcks acknowledgements{
            forward_completion_fence_};
        acknowledgements.removal_requested(command.removal_ticket, command.done);
        acknowledgements.removal_succeeded();
        return;
    }

    const auto surface_id = reinterpret_cast<uint64_t>(command.surface);
    // A removal for an older incarnation has already been completed. Never
    // retire the new swapchain, or attach an old ticket to its lifecycle.
    const auto registered = bindings_.native(command.window);
    if (registered != command.surface) {
        if (!registered) bindings_.retire(command.window);
        Detail::SurfaceLifecycleAcks stale{forward_completion_fence_};
        stale.removal_requested(command.removal_ticket, command.done);
        stale.removal_succeeded();
        return;
    }
    bindings_.retire(command.window);
    auto retirement = surface_frame_coordinator_.retire(surface_id);
    std::shared_ptr<Detail::SurfaceLifecycleAcks> acknowledgements;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        auto& stored = surface_acknowledgements_[surface_id];
        if (!stored) {
            stored = std::make_shared<Detail::SurfaceLifecycleAcks>(
                forward_completion_fence_);
        }
        acknowledgements = stored;
        removed_surfaces_.insert(surface_id);
        if (auto state = surface_states_.find(surface_id); state != surface_states_.end() && state->second.cpu_first_present)
            state->second.cpu_first_present->cancel("Display surface removed");
        cpu_inputs_[surface_id].retire();
        surfaces_.erase(surface_id);
        surface_states_.erase(surface_id);
        pending_surfaces_.erase(
            std::remove_if(pending_surfaces_.begin(),
                           pending_surfaces_.end(),
                           [surface_id](void* surface) {
                               return reinterpret_cast<uint64_t>(surface) ==
                                      surface_id;
                           }),
            pending_surfaces_.end());
        pending_removals_.push_back(
            {command.surface, std::move(retirement), acknowledgements});
    }
    acknowledgements->removal_requested(command.removal_ticket, command.done);
}

void DisplaySystem::handle_optics_frame(
    const Corona::OpticsFrameCommand& command) {
    auto* surface = bindings_.native(command.window);
    if (!surface || command.image_handle == 0) return;
    const auto surface_id = reinterpret_cast<uint64_t>(surface);
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        if (removed_surfaces_.contains(surface_id)) return;
        auto& layer = surface_states_[surface_id].optics;
        if (command.frame_index < layer.frame_index) return;
        layer.image_handle = command.image_handle;
        layer.published_image = command.published_image;
        layer.frame_index = command.frame_index;
        layer.width = command.width;
        layer.height = command.height;
        layer.viewport_x = command.viewport_x;
        layer.viewport_y = command.viewport_y;
        layer.viewport_width = command.viewport_width;
        layer.viewport_height = command.viewport_height;
    }
    // Scene production owns the cadence. Polling at an unrelated 120 Hz added
    // an alternating 8 ms delay when a 60 Hz frame just missed the snapshot.
    request_update();
}

bool DisplaySystem::initialize(Kernel::ISystemContext*) {
    if (forward_completion_fence_) return false;
    device_lost_ = false;
    optics_system_ = nullptr;
    optics_system_queried_ = false;
    forward_completion_fence_ = std::make_shared<Detail::ForwardCompletionFence>();
    DisplaySurfaceCommandChannel::instance().open();
    return true;
}

bool DisplaySystem::dag_enter() {
    if (!forward_completion_fence_ || owner_ != std::thread::id{}) return false;
    owner_ = std::this_thread::get_id();
    Gpu::Audit::Scope audit{"Display", "initialize"};
    // No surface queries here. Startup must not require the SDL event pump.
    transparent_storage_ = HardwareImage(1, 1, HardwareImage::Format::RGBA16_FLOAT,
                                         HardwareImage::Usage::SampledStorageImage);
    if (!transparent_storage_) throw std::runtime_error("Display transparent image allocation failed");
    const std::array<std::uint16_t, 4> clear{};
    Gpu::Queue queue;
    const auto ready = queue.stream() << transparent_storage_.copyFrom(clear.data()) << Gpu::commit();
    queue.wait_completed(ready);
    composite_pipeline_.emplace(create_composite_pipeline());
    frame_submission_enabled_ = true;
    return true;
}

void DisplaySystem::dag_step(Kernel::DagSceneState scene) {
    scene_state_ = scene;
    update();
}

void DisplaySystem::dag_leave() {
    if (owner_ != std::this_thread::get_id()) return;
    Gpu::Audit::Scope audit{"Display", "shutdown"};
    // Final drain runs on the owner, even when startup failed or the last
    // tick aborted. It never creates a swapchain or submits another frame.
    release_display();
    owner_ = {};
    forward_completion_fence_.reset();
    DisplaySurfaceCommandChannel::instance().close();
}

void DisplaySystem::stop() {
    Kernel::SystemBase::stop();
    // No thread entered when initialization was cancelled before start().
    if (owner_ == std::thread::id{} && forward_completion_fence_) {
        forward_completion_fence_->close();
        forward_completion_fence_.reset();
        DisplaySurfaceCommandChannel::instance().close();
    }
}

void DisplaySystem::shutdown() {
    stop();
}

void DisplaySystem::release_composite(std::uint64_t id) {
    const auto it = composite_resources_.find(id);
    if (it == composite_resources_.end()) return;
    try {
        // Optics may retain a consumed_receipt. Retire
        // its command buffers and image references before acknowledging SDL.
        it->second.executor.drain();
    } catch (const std::exception& error) {
        // Horizon retains incomplete submissions if the device cannot wait.
        if (is_vulkan_device_lost_message(error.what())) device_lost(error.what());
        else CFW_LOG_ERROR("Display: failed to drain surface {}: {}", id, error.what());
    }
    composite_resources_.erase(it);
}

void DisplaySystem::retire_surfaces(std::vector<PendingRemoval>& removals) {
    if (removals.empty()) return;
    Gpu::Audit::Scope audit{"Display", "retire"};
    // Destroy displayers OUTSIDE the lock (displayers_ is touched only on this thread).
    // ~HardwareDisplayer → cleanUpDisplayManager() runs vkDeviceWaitIdle before destroying
    // the swapchain + VkSurfaceKHR, so no present is in flight and the surface is gone
    // before the main thread destroys the OS window. Fulfilling the promise unblocks the
    // main thread (the publisher of DisplaySurfaceRemovedEvent) to proceed with that.
    for (auto& r : removals) {
        const auto surface_id = reinterpret_cast<uint64_t>(r.surface);
        surface_frame_coordinator_.teardown(
            surface_id,
            r.retirement,
            [&]() { displayers_.erase(surface_id); },
            [&]() {
                release_composite(surface_id);
                scene_presented_.erase(surface_id);
                scene_hold_frames_.erase(surface_id);
            },
            [&]() {
                if (r.acknowledgements) {
                    r.acknowledgements->removal_succeeded();
                }
            });
    }
}

void DisplaySystem::apply_binding(void* surface, DisplaySurfaceCommand command) {
    const auto id = reinterpret_cast<uint64_t>(surface);
    auto& input = cpu_inputs_.at(id);
    auto& state = surface_states_[id];
    if (state.cpu_first_present) state.cpu_first_present->cancel("CPU view replaced");
    state.cpu_first_present.reset();
    input.retire();
    if (command.kind == DisplaySurfaceCommand::Kind::Unbind || device_lost_ ||
        !input.bind(std::move(command.cpu_reader))) {
        if (command.first_present_ticket) command.first_present_ticket->cancel("Unavailable CPU view");
        return;
    }
    state.cpu_first_present = command.first_present_ticket;
}

void DisplaySystem::apply_pending_surface_commands() {
    for (auto& command : DisplaySurfaceCommandChannel::instance().drain()) {
        if (command.kind == DisplaySurfaceCommand::Kind::Changed) {
            handle_surface_changed(command);
        } else if (command.kind == DisplaySurfaceCommand::Kind::Removed) {
            handle_surface_removed(command);
        } else {
            std::lock_guard lock(frame_mutex_);
            bindings_.update(std::move(command), [this](void* surface, auto binding) {
                apply_binding(surface, std::move(binding));
            });
        }
    }
}

void DisplaySystem::apply_pending_frame_commands() {
    auto optics_commands = OpticsFrameCommandChannel::instance().commands().drain();
    if (scene_state_ == Kernel::DagSceneState::Failed) {
        // Never sample a possibly half-written scene allocation. Optics
        // publishes another complete image after the scene recovers.
        for (auto& [id, state] : surface_states_) state.optics = {};
    } else if (scene_state_ == Kernel::DagSceneState::Complete) {
        for (auto& command : optics_commands) handle_optics_frame(command);
    }
}

void DisplaySystem::update() {
    if (owner_ != std::this_thread::get_id())
        throw std::logic_error("Display updates require the DAG owner");
    // 入站 surface 命令必须在任何早退之前处理：发布方在等回执，
    // 漏掉就会让主线程等到超时（5s）。
    apply_pending_surface_commands();
    // Only the scene is published through the GPU image command channel.
    apply_pending_frame_commands();
    if (!frame_submission_enabled_.load(std::memory_order_acquire)) {
        return;
    }
    // Query after initialize_all releases the system-manager lock. Registered
    // systems outlive the display thread; target FPS itself is an atomic read.
    if (!optics_system_queried_ && context()) {
        optics_system_ = context()->get_system("Optics");
        optics_system_queried_ = true;
    }
    // Snapshot shared state and process pending displayer creation under lock,
    // then release before GPU work. displayers_ is only modified here, so
    // iterating it after the lock is safe.
    std::unordered_map<uint64_t, SurfaceState> states_snapshot;
    std::unordered_map<uint64_t, void*> surfaces_snapshot;
    std::unordered_map<uint64_t, Detail::SurfaceFrameCoordinator::Snapshot>
        frame_gate_snapshot;
    std::vector<PendingRemoval> removals;
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);

        // Drain teardown requests first. Drop any matching state and any not-yet-created
        // surface so the creation loop below does not resurrect a surface being removed.
        removals.swap(pending_removals_);
        if (!removals.empty()) {
            for (const auto& r : removals) {
                const auto surface_id = reinterpret_cast<uint64_t>(r.surface);
                removed_surfaces_.insert(surface_id);
                cpu_inputs_[surface_id].retire();
                surfaces_.erase(surface_id);
                surface_states_.erase(surface_id);
            }
            pending_surfaces_.erase(
                std::remove_if(pending_surfaces_.begin(), pending_surfaces_.end(),
                               [&](void* s) {
                                   const auto sid = reinterpret_cast<uint64_t>(s);
                                   for (const auto& r : removals) {
                                       if (reinterpret_cast<uint64_t>(r.surface) == sid) {
                                           return true;
                                       }
                                   }
                                   return false;
                               }),
                pending_surfaces_.end());
        }

        for (auto* surface : pending_surfaces_) {
            const auto surface_id = reinterpret_cast<uint64_t>(surface);
            const auto acknowledgements_it =
                surface_acknowledgements_.find(surface_id);
            const auto acknowledgements =
                acknowledgements_it != surface_acknowledgements_.end()
                    ? acknowledgements_it->second
                    : nullptr;

            if (removed_surfaces_.contains(surface_id)) {
                if (acknowledgements) {
                    acknowledgements->cancel_forward(
                        "Display surface registration cancelled: surface is removed");
                }
                continue;
            }
            if (device_lost_.load(std::memory_order_acquire)) {
                if (acknowledgements) {
                    acknowledgements->registration_failed(
                        "Display surface registration failed: Vulkan device is lost");
                }
                continue;
            }

            surfaces_[surface_id] = surface;
            try {
                auto displayer_it = displayers_.find(surface_id);
                if (displayer_it == displayers_.end()) {
                    displayer_it =
                        displayers_.try_emplace(surface_id, DisplayDetail::horizon_native_window(surface)).first;
                }

                if (acknowledgements) {
                    acknowledgements->registration_succeeded();
                }
            } catch (const std::exception& error) {
                if (is_vulkan_device_lost_message(error.what())) device_lost(error.what());
                bindings_.failed(surface);
                removed_surfaces_.insert(surface_id);
                cpu_inputs_[surface_id].retire();
                surfaces_.erase(surface_id);
                if (auto& first = surface_states_[surface_id].cpu_first_present)
                    first->fail("Display surface creation failed");
                surface_states_.erase(surface_id);
                (void)surface_frame_coordinator_.retire(surface_id);
                if (acknowledgements) {
                    acknowledgements->registration_failed(
                        std::string("HardwareDisplayer construction failed: ") +
                        error.what());
                }
                CFW_LOG_ERROR(
                    "DisplaySystem: HardwareDisplayer construction failed "
                    "(surface={}): {}",
                    surface,
                    error.what());
            } catch (...) {
                bindings_.failed(surface);
                removed_surfaces_.insert(surface_id);
                cpu_inputs_[surface_id].retire();
                surfaces_.erase(surface_id);
                if (auto& first = surface_states_[surface_id].cpu_first_present)
                    first->fail("Display surface creation failed");
                surface_states_.erase(surface_id);
                (void)surface_frame_coordinator_.retire(surface_id);
                if (acknowledgements) {
                    acknowledgements->registration_failed(
                        "HardwareDisplayer construction failed: unknown exception");
                }
                CFW_LOG_ERROR(
                    "DisplaySystem: HardwareDisplayer construction failed with "
                    "unknown exception (surface={})",
                    surface);
            }
        }
        pending_surfaces_.clear();
        states_snapshot = surface_states_;
        surfaces_snapshot = surfaces_;
        for (const auto& [surface_id, state] : states_snapshot) {
            (void)state;
            frame_gate_snapshot.emplace(
                surface_id, surface_frame_coordinator_.capture(surface_id));
        }
    }

    retire_surfaces(removals);

    if (device_lost_.load(std::memory_order_acquire)) {
        return;
    }

    for (auto& [surface_id, displayer] : displayers_) {
        auto it = states_snapshot.find(surface_id);
        if (it == states_snapshot.end()) {
            continue;
        }

        const auto gate_it = frame_gate_snapshot.find(surface_id);
        if (gate_it == frame_gate_snapshot.end()) {
            continue;
        }
        auto& state = it->second;
        const bool has_optics = state.optics.image_handle != 0;
        const auto cpu_view = cpu_inputs_.at(surface_id).view();
        if (!cpu_view && state.cpu_first_present) state.cpu_first_present->cancel("CPU view closed");
        if (!has_optics && !cpu_view) {
            if (auto resources = composite_resources_.find(surface_id); resources != composite_resources_.end()) {
                resources->second.html = {};
                resources->second.content_valid = false;
            }
            continue;
        }

        // The coordinator owns the ordering boundary between the surface lease
        // and image access. It also owns the handles with the lease so an
        // acquisition exception destroys partial results before lease release.
        const bool profile_frame = [] {
            const char* value = std::getenv("CORONA_VISION_FRAME_PROFILE");
            return value && std::string_view(value) == "1";
        }();
        const auto input_start = profile_frame ? std::chrono::steady_clock::now()
                                               : std::chrono::steady_clock::time_point{};
        auto frame_access = surface_frame_coordinator_.begin_frame(
            gate_it->second,
            [&] { return state.optics.published_image.acquire_write(SharedDataHub::instance(), state.optics); });
        const auto input_end = profile_frame ? std::chrono::steady_clock::now() : input_start;
        if (!frame_access) {
            continue;
        }
        auto& optics_access = frame_access->images();
        auto* optics_frame = optics_access ? &*optics_access->images() : nullptr;
        if (optics_frame && !state.optics.frame_index) optics_frame = nullptr;
        if (!optics_frame) state.optics = {};

        // Resolve images: use producer image if available, transparent fallback otherwise.
        HardwareImage* optics_img_ptr = nullptr;
        const Gpu::Submission* optics_receipt_ptr = nullptr;
        if (has_optics && optics_frame) {
            optics_img_ptr = &optics_frame->image;
            optics_receipt_ptr = &optics_frame->submit_receipt;
        }

        void* surface = nullptr;
        if (auto surface_it = surfaces_snapshot.find(surface_id);
            surface_it != surfaces_snapshot.end()) {
            surface = surface_it->second;
        }

        bool use_optics_layer = optics_img_ptr && *optics_img_ptr;
        if (use_optics_layer && optics_receipt_ptr != nullptr && optics_receipt_ptr->serial == 0) {
            if (state.optics.frame_index <= 1 || state.optics.frame_index % 120 == 0) {
                CFW_LOG_WARNING(
                    "DisplaySystem: skipping optics layer with empty submit receipt "
                    "(surface={}, image_handle={}, frame={}, extent={}x{})",
                    surface,
                    state.optics.image_handle,
                    state.optics.frame_index,
                    state.optics.width,
                    state.optics.height);
            }
            use_optics_layer = false;
            optics_receipt_ptr = nullptr;
        }
        // 解耦显示节奏与场景节奏：这一帧没有新的场景图时先保持屏幕上的上一帧。
        // 但不能无限跳过——否则场景层长期缺席时整个窗口会冻结（UI 也不再更新）。
        // 最多连续跳过两帧，之后照常呈现，让 UI 保持响应。
        if (has_optics && !use_optics_layer && scene_presented_[surface_id] &&
            scene_hold_frames_[surface_id] < 2) {
            ++scene_hold_frames_[surface_id];
            continue;
        }
        scene_hold_frames_[surface_id] = 0;

        HardwareImage& bg_image = use_optics_layer ? *optics_img_ptr : transparent_storage_;
        if (!bg_image) {
            if (state.cpu_first_present) state.cpu_first_present->fail("Display background unavailable");
            continue;
        }

        auto& composite_resources = composite_resources_[surface_id];
        auto present_outcome = Detail::PresentOutcome::Skipped;
        // Preserve receipt metadata after releasing the producer image handles.
        // The surface generation lease stays alive through presentation.
        const Gpu::Submission optics_producer = use_optics_layer ? *optics_receipt_ptr : Gpu::Submission{};
        optics_receipt_ptr = use_optics_layer ? &optics_producer : nullptr;
        try {
            present_outcome = compose_and_present(
                displayer,
                surface,
                state,
                composite_resources,
                bg_image,
                use_optics_layer ? optics_receipt_ptr : nullptr,
                [&](const Gpu::Submission& consumed) {
                    // Allow Optics to reuse its image after the composite
                    // completes. Presentation does not need the producer lock.
                    if (consumed.serial && optics_frame) optics_frame->consumed_receipt = consumed;
                    optics_access.reset();
                    optics_frame = nullptr;
                });
            if (present_outcome == Detail::PresentOutcome::Presented && cpu_view &&
                composite_resources.html.uploaded.view == cpu_view) {
                const auto& info = composite_resources.html.uploaded;
                {
                    std::lock_guard lock(frame_mutex_);
                    cpu_inputs_.at(surface_id).presented(info.sequence);
                }
                if (state.cpu_first_present) state.cpu_first_present->succeed();
                Diagnostics::trace_ui_frame("present", info.view, info.sequence, info.width, info.height);
            }
            if (present_outcome == Detail::PresentOutcome::Presented && use_optics_layer) {
                scene_presented_[surface_id] = true;
            }
            if (profile_frame && present_outcome == Detail::PresentOutcome::Presented) {
                CFW_LOG_INFO("DisplayInputProfile frame={} receipt={} input_lock_ms={} total_ms={}",
                    state.optics.frame_index, optics_producer.serial,
                    std::chrono::duration<double, std::milli>(input_end - input_start).count(),
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - input_start).count());
            }
        } catch (const std::exception& error) {
            if (is_vulkan_device_lost_message(error.what())) {
                device_lost(error.what());
                break;
            }
            CFW_LOG_ERROR("Display: compose/present failed for surface {} frame {}: {}",
                          surface, state.optics.frame_index, error.what());
            continue;
        } catch (...) {
            CFW_LOG_ERROR("Display: unknown compose/present failure for surface {}", surface);
            continue;
        }
        if (present_outcome != Detail::PresentOutcome::Presented) {
            continue;
        }

        composite_resources.scene_cadence.presented(
            {use_optics_layer ? state.optics.image_handle : 0,
             optics_receipt_ptr ? optics_receipt_ptr->serial : 0},
            std::chrono::steady_clock::now());

        static const bool profile_scene_presents = [] {
            const char* value = std::getenv("CORONA_DISPLAY_PROFILE");
            return value && value[0] != '\0' && value[0] != '0';
        }();
        if (profile_scene_presents && use_optics_layer && optics_receipt_ptr) {
            const std::array<std::uint64_t, 2> key{state.optics.image_handle, optics_receipt_ptr->serial};
            auto& stats = composite_resources;
            if (stats.presented_optics_key != key) {
                const auto now = std::chrono::steady_clock::now();
                if (stats.previous_optics_present.time_since_epoch().count() != 0) {
                    const double ms = std::chrono::duration<double, std::milli>(now - stats.previous_optics_present).count();
                    stats.optics_present_intervals.push_back(ms);
                    stats.optics_present_elapsed_ms += ms;
                    if (stats.optics_present_elapsed_ms >= 1000.0) {
                        auto& samples = stats.optics_present_intervals;
                        std::sort(samples.begin(), samples.end());
                        CFW_LOG_INFO("DisplayScenePerf surface={} frames={} presented_fps={:.2f} p95_ms={:.2f} max_ms={:.2f} optics={}x{}",
                            surface, samples.size(), samples.size() * 1000.0 / stats.optics_present_elapsed_ms,
                            samples[static_cast<std::size_t>(0.95 * (samples.size() - 1))], samples.back(),
                            state.optics.width, state.optics.height);
                        samples.clear();
                        stats.optics_present_elapsed_ms = 0.0;
                    }
                }
                stats.previous_optics_present = now;
                stats.presented_optics_key = key;
            }
        }

    }
}

ComputePipeline<> DisplaySystem::create_composite_pipeline() {
    return ComputePipeline<>(Gpu::Stages::computeStage<Gpu::Stages::DisplayPush>(
        ocarina::shader_library::composite_comp_glsl));
}

bool DisplaySystem::ensure_composite_resources(CompositeResources& resources,
                                               uint32_t width,
                                               uint32_t height) {
    if (!composite_pipeline_) composite_pipeline_.emplace(create_composite_pipeline());

    if (resources.width != width || resources.height != height || !resources.output) {
        resources.content_valid = false;
        if (resources.last_receipt.serial != 0) {
            resources.executor.wait_idle(resources.last_receipt);
        }
        resources.output = HardwareImage(width, height, HardwareImage::Format::RGBA16_FLOAT, HardwareImage::Usage::SampledStorageImage);
        if (!resources.output) {
            CFW_LOG_ERROR("DisplaySystem: Failed to create composite output ({}x{})", width, height);
            return false;
        }
        resources.width = width;
        resources.height = height;
    }

    return true;
}

void DisplaySystem::upload_cpu_frame(std::uint64_t id, CompositeResources& resources) {
    auto& layer = resources.html;
    auto& input = cpu_inputs_.at(id);
    const auto view = input.view();
    if (layer.pending && layer.pending->view != view) layer.pending.reset();
    if (layer.uploaded.view != view && layer.uploaded.view) {
        // The queue retains each in-flight image until its work has finished.
        layer = {};
        resources.content_valid = false;
    }
    if (!view) return;
    if (input.has_frame()) {
        CpuFrameRef next;
        {
            std::lock_guard lock(frame_mutex_);
            next = input.take_latest();
        }
        if (next && next->view == view && next->sequence > layer.uploaded.sequence) {
            Diagnostics::trace_ui_frame("dag_receive", next->view, next->sequence, next->width, next->height);
            layer.pending = std::move(next);
        }
    }
    if (!layer.pending || layer.pending->view != view) return;
    const auto& frame = *layer.pending;
    Gpu::Audit::Scope audit{"Display", "html_upload"};
    // The CPU data is tightly packed for the actual paint size. The shader
    // scales that image to the drawable extent (logical vs physical pixels).
    const auto& old = layer.uploaded;
    HardwareImage texture = layer.texture;
    if (!texture || old.width != frame.width || old.height != frame.height) {
        texture = HardwareImage(frame.width, frame.height, HardwareImage::Format::RGBA8_UNORM,
                                HardwareImage::Usage::SampledImage);
        if (!texture) throw std::runtime_error("Display HTML texture allocation failed");
    } else {
        // A previous upload can have succeeded even if dispatch failed.
        // Serialize the next write against whichever operation ran last.
        resources.executor.wait(layer.last_read.serial ? layer.last_read : layer.upload);
    }
    // copyFrom stages the bytes synchronously. The submission owns the
    // staging allocation. Leave pending intact on failure for a later retry.
    const auto uploaded = resources.executor.stream() << texture.copyFrom(frame.bgra.data()) << Gpu::commit();
    layer.texture = std::move(texture);
    layer.upload = uploaded;
    layer.last_read = {};
    layer.uploaded = {view, frame.sequence, frame.width, frame.height};
    Gpu::Audit::record_upload(frame.bgra.size());
    Diagnostics::trace_ui_frame("dag_upload", view, frame.sequence, frame.width, frame.height);
    {
        std::lock_guard lock(frame_mutex_);
        input.uploaded(frame.sequence);
    }
    layer.pending.reset();
}

Detail::PresentOutcome DisplaySystem::compose_and_present(
    HardwareDisplayer& displayer,
    void* surface,
    SurfaceState& state,
    CompositeResources& resources,
    HardwareImage& optics_image,
    const Gpu::Submission* optics_receipt,
    const std::function<void(const Gpu::Submission&)>& release_inputs) {
    const bool profile_frame = [] {
        const char* value = std::getenv("CORONA_VISION_FRAME_PROFILE");
        return value && std::string_view(value) == "1";
    }();
    const auto profile_now = [&] {
        return profile_frame ? std::chrono::steady_clock::now()
                             : std::chrono::steady_clock::time_point{};
    };
    const auto profile_ms = [](auto begin, auto end) {
        return std::chrono::duration<double, std::milli>(end - begin).count();
    };
    const auto profile_start = profile_now();
    // These extents and viewport coordinates were refreshed from the acquired
    // ImageDevice under its write lock, so they describe the images used here.
    const PixelExtent optics_extent{state.optics.width, state.optics.height};
    const auto surface_id = reinterpret_cast<uint64_t>(surface);

    const auto presentation_surface = DisplayDetail::query_presentation_surface(surface, displayer);
    const PixelExtent output_extent{presentation_surface.extent.width, presentation_surface.extent.height};
    if (!output_extent) {
        // A hidden/minimized window may return at exactly the previous size.
        resources.content_valid = false;
        return Detail::PresentOutcome::Skipped;
    }

    const PixelExtent bg_extent = optics_extent;
    const uint32_t output_width = output_extent.width;
    const uint32_t output_height = output_extent.height;

    if (!ensure_composite_resources(resources, output_width, output_height)) {
        return Detail::PresentOutcome::Failed;
    }

    const auto presentation_format = presentation_surface.format.format;
    const bool swapchain_srgb = DisplayDetail::presentation_surface_encodes_srgb(presentation_format);
    const uint32_t encode_output_srgb = swapchain_srgb ? 0u : 1u;
    const auto displayer_id = reinterpret_cast<std::uintptr_t>(&displayer);
    const bool presentation_changed =
        resources.last_signature.format != static_cast<std::uint64_t>(presentation_format) ||
        resources.last_signature.displayer != displayer_id;
    if (!resources.content_valid || presentation_changed) {
        CFW_LOG_INFO("Display color transfer surface={} vk_format={} displayer={} swapchain_srgb={} shader_srgb_encode={}",
                     surface, static_cast<unsigned>(presentation_format), displayer_id,
                     swapchain_srgb, encode_output_srgb);
    }

    // A producer publishes a new receipt/frame whenever it writes its image.
    // Keep the existing composite when neither layer nor its placement changed;
    // do not spend full-screen bandwidth at Display's independent tick rate.
    const auto receipt_serial = [](const Gpu::Submission* receipt) {
        return receipt ? receipt->serial : 0;
    };
    const bool can_reuse = resources.content_valid && !presentation_changed && displayer.hasPresentedFrame();
    // Leave the newest CPU snapshot in its one-slot mailbox during a short
    // cadence deferral. No upload is needed for a frame that may be replaced.
    const auto& input = cpu_inputs_.at(surface_id);
    if (can_reuse && resources.html.uploaded.view == input.view() &&
        resources.last_signature.width == output_width && resources.last_signature.height == output_height &&
        resources.scene_cadence.defer_ui(
            {state.optics.image_handle, receipt_serial(optics_receipt)},
            std::chrono::steady_clock::now())) {
        release_inputs({});
        return Detail::PresentOutcome::Skipped;
    }

    upload_cpu_frame(surface_id, resources);
    auto& html = resources.html;
    const bool has_html = bool(html.texture);
    if (!has_html && !optics_receipt) return Detail::PresentOutcome::Skipped;
    const FrameSignature signature{
        static_cast<std::uint64_t>(presentation_format), displayer_id, output_width, output_height,
        state.optics.image_handle, state.optics.frame_index, receipt_serial(optics_receipt),
        optics_extent.width, optics_extent.height,
        state.optics.viewport_x, state.optics.viewport_y,
        state.optics.viewport_width, state.optics.viewport_height,
        html.uploaded.view, html.uploaded.sequence};

    // Display ticks more frequently than Optics. Re-submitting the same image
    // consumes a FIFO refresh slot and stalls the next scene's composition.
    // A replacement swapchain needs its own first frame even at the same size.
    if (can_reuse && resources.last_signature == signature) {
        release_inputs({});
        ++resources.skipped_frames;
        if (std::getenv("CORONA_DISPLAY_PROFILE") &&
            (resources.skipped_frames == 1 || resources.skipped_frames % 32 == 0))
            CFW_LOG_INFO("Display: skipped unchanged frame, skipped={} extent={}x{}",
                         resources.skipped_frames, output_width, output_height);
        return Detail::PresentOutcome::Skipped;
    }

    // A camera without a viewport rect publishes its own render extent as the
    // viewport, which is how a scene presents before the Web reports its bounds.
    // Treat that "no rect" state as "fill the surface": placing the archive-sized
    // render 1:1 at the origin would leave the rest of the window black. A real
    // rect equal to the render extent on a larger surface gets the same fill,
    // which matches how a configured viewport already scales its render.
    uint32_t bg_viewport_x = state.optics.viewport_x;
    uint32_t bg_viewport_y = state.optics.viewport_y;
    uint32_t bg_viewport_width = state.optics.viewport_width;
    uint32_t bg_viewport_height = state.optics.viewport_height;
    if (bg_viewport_width == 0 || bg_viewport_height == 0) {
        bg_viewport_x = 0;
        bg_viewport_y = 0;
        bg_viewport_width = output_width;
        bg_viewport_height = output_height;
    } else if (bg_viewport_x == 0 && bg_viewport_y == 0 &&
               bg_viewport_width == bg_extent.width && bg_viewport_height == bg_extent.height &&
               (bg_viewport_width != output_width || bg_viewport_height != output_height)) {
        bg_viewport_width = output_width;
        bg_viewport_height = output_height;
    }
    const Gpu::Stages::DisplayPush params{
        .width = output_width, .height = output_height,
        .bgWidth = std::max(bg_extent.width, 1u), .bgHeight = std::max(bg_extent.height, 1u),
        .fgWidth = static_cast<uint32_t>(html.uploaded.width),
        .fgHeight = static_cast<uint32_t>(html.uploaded.height),
        .viewportX = bg_viewport_x, .viewportY = bg_viewport_y,
        .viewportWidth = bg_viewport_width, .viewportHeight = bg_viewport_height,
        .encodeSrgb = encode_output_srgb};
    const auto bindings = Gpu::Stages::bindDisplay(
        optics_image, has_html ? html.texture : transparent_storage_, resources.output);

    if (optics_receipt) resources.executor.wait(*optics_receipt);
    if (has_html) resources.executor.wait(html.upload);
    const auto submit_start = profile_now();
    resources.content_valid = false;
    {
        Gpu::Audit::Scope audit{"Display", "composite"};
        resources.last_receipt = resources.executor.stream()
            << composite_pipeline_->dispatch(Gpu::Stages::groups8x8(output_width, output_height),
                                             Gpu::Stages::parameterBytes(params), bindings)
            << Gpu::commit();
    }
    if (has_html) html.last_read = resources.last_receipt;
    const auto submit_end = profile_now();
    release_inputs(resources.last_receipt);
    resources.executor.wait(resources.last_receipt);
    const auto pace_start = profile_now();
    const auto present_deadline = resources.scene_cadence.present_deadline(
        {state.optics.image_handle, receipt_serial(optics_receipt)},
        optics_system_ ? optics_system_->get_target_fps() : 0,
        std::chrono::steady_clock::now());
    // 节拍由调度器负责，这里默认不再自己睡：
    // 原实现在每次 present 前 sleep_until(cadence)，由于 period 取自 Optics 的
    // 60Hz，clamp 之后每个出图帧固定睡 ~8ms。在"五个系统同一条线程按 DAG 执行"
    // 之后，这 8ms 会把整条 DAG 卡在 Display 节点里（120Hz tick 的预算只有
    // 8.33ms），于是 Mechanics/Geometry 实际只能按 ~30Hz 被驱动。
    // 需要复现旧行为（例如做 A/B 或对照实验）时设 CORONA_DISPLAY_CADENCE_SLEEP=1。
    // No producer image locks are held here. Composition is already on the
    // GPU, and the surface lease protects the same output until present ends.
    // The bounded sleep also bounds shutdown latency; no busy spin is used.
    if (std::getenv("CORONA_DISPLAY_CADENCE_SLEEP") != nullptr) {
        std::this_thread::sleep_until(present_deadline);
    }
    const auto present_start = profile_now();
    {
        Gpu::Audit::Scope audit{"Display", "present"};
        resources.last_receipt = resources.executor.stream()
            << displayer(resources.output)
            << Gpu::commit();
    }
    if (!displayer.hasPresentedFrame()) return Detail::PresentOutcome::Skipped;
    if (profile_frame) {
        const auto end = profile_now();
        // Submission wall times include any existing backpressure; they are
        // not GPU timestamp queries and do not measure physical scan-out.
        CFW_LOG_INFO("DisplayFrameProfile frame={} receipt={} extent={}x{} setup_record_ms={} composite_submit_ms={} release_ms={} pace_ms={} present_submit_ms={} total_ms={}",
            state.optics.frame_index, receipt_serial(optics_receipt), output_width, output_height,
            profile_ms(profile_start, submit_start), profile_ms(submit_start, submit_end),
            profile_ms(submit_end, pace_start), profile_ms(pace_start, present_start),
            profile_ms(present_start, end), profile_ms(profile_start, end));
    }
    resources.last_signature = signature;
    resources.content_valid = true;
    return Detail::PresentOutcome::Presented;
}

void DisplaySystem::device_lost(const std::string& message) {
    if (device_lost_.exchange(true)) return;
    for (auto& [id, state] : surface_states_)
        if (state.cpu_first_present) state.cpu_first_present->fail(message);
    for (auto& [id, acks] : surface_acknowledgements_)
        if (acks) acks->fail_forward(message);
    CFW_LOG_CRITICAL("Display device lost: {}", message);
    if (context()) {
        if (auto* stream = context()->event_stream_registry())
            stream->get_stream<Events::EngineShutdownEvent>()->publish(Events::EngineShutdownEvent{});
    }
}

void DisplaySystem::release_display() {
    CFW_LOG_INFO("DisplaySystem: destroying display resources");
    // 关停时通道里可能还有 surface 命令：拆除命令必须兑现 promise，
    // 否则发布方会一直阻塞。处理完再走原有 teardown。
    apply_pending_surface_commands();
    apply_pending_frame_commands();
    const bool startup_failed = !frame_submission_enabled_;
    frame_submission_enabled_.store(false, std::memory_order_release);
    const auto forward_completion_fence = forward_completion_fence_;
    if (forward_completion_fence) {
        forward_completion_fence->close();
    }

    // The owner-independent gate rejects lifecycle completions that have not
    // started; completions already holding owner access are allowed to finish.
    // Never wait while holding frame_mutex_: active callbacks may need it.

    std::unordered_set<std::uint64_t> surface_ids;
    std::vector<std::shared_ptr<Detail::SurfaceLifecycleAcks>> acknowledgements;
    const auto remember_acknowledgements =
        [&acknowledgements](
            const std::shared_ptr<Detail::SurfaceLifecycleAcks>& pending) {
            if (pending &&
                std::find(acknowledgements.begin(),
                          acknowledgements.end(),
                          pending) == acknowledgements.end()) {
                acknowledgements.push_back(pending);
            }
        };
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        acknowledgements.reserve(surface_acknowledgements_.size() +
                                 pending_removals_.size());
        for (const auto& [surface_id, pending_acknowledgements] :
             surface_acknowledgements_) {
            surface_ids.insert(surface_id);
            remember_acknowledgements(pending_acknowledgements);
        }
        for (const auto& removal : pending_removals_) {
            surface_ids.insert(
                reinterpret_cast<std::uint64_t>(removal.surface));
            remember_acknowledgements(removal.acknowledgements);
        }
        for (const auto& [surface_id, surface] : surfaces_) {
            (void)surface;
            surface_ids.insert(surface_id);
        }
        for (const auto& [surface_id, state] : surface_states_) {
            (void)state;
            surface_ids.insert(surface_id);
        }
        for (const auto surface_id : removed_surfaces_) {
            surface_ids.insert(surface_id);
        }
        for (const auto* surface : pending_surfaces_) {
            surface_ids.insert(reinterpret_cast<std::uint64_t>(surface));
        }

        pending_surfaces_.clear();
        pending_removals_.clear();
    }

    for (const auto& [surface_id, displayer] : displayers_) {
        (void)displayer;
        surface_ids.insert(surface_id);
    }
    for (const auto& [surface_id, resources] : composite_resources_) {
        (void)resources;
        surface_ids.insert(surface_id);
    }

    std::vector<std::pair<
        std::uint64_t,
        Detail::SurfaceFrameCoordinator::Retirement>> retirements;
    retirements.reserve(surface_ids.size());
    for (const auto surface_id : surface_ids) {
        retirements.emplace_back(surface_id,
                                 surface_frame_coordinator_.retire(surface_id));
    }
    for (const auto& [surface_id, retirement] : retirements) {
        (void)surface_id;
        retirement.wait();
    }

    // Lifecycle completions below certify that every frame lease is quiescent
    // and every Display-owned resource has actually been destroyed.

    displayers_.clear();
    while (!composite_resources_.empty()) release_composite(composite_resources_.begin()->first);
    composite_pipeline_.reset();
    transparent_storage_ = HardwareImage();

    for (const auto& [surface_id, retirement] : retirements) {
        (void)retirement;
        surface_frame_coordinator_.forget(surface_id);
    }
    {
        std::lock_guard<std::mutex> lock(frame_mutex_);
        for (auto& [id, state] : surface_states_) {
            if (!state.cpu_first_present) continue;
            if (startup_failed) state.cpu_first_present->fail("Display startup failed");
            else state.cpu_first_present->cancel("Display stopped");
        }
        surface_states_.clear();
        scene_presented_.clear();
        scene_hold_frames_.clear();
        bindings_.clear();
        cpu_inputs_.clear();
        surfaces_.clear();
        removed_surfaces_.clear();
        surface_acknowledgements_.clear();
    }

    constexpr auto shutdown_message =
        "Display shutdown before surface lifecycle completed";
    for (const auto& pending_acknowledgements : acknowledgements) {
        if (startup_failed) pending_acknowledgements->fail_forward("Display startup failed");
        else pending_acknowledgements->cancel_forward(shutdown_message);
        pending_acknowledgements->removal_succeeded();
    }
    device_lost_.store(false, std::memory_order_release);

    CFW_LOG_INFO("DisplaySystem: display resources destroyed");
}

}  // namespace Corona::Systems
