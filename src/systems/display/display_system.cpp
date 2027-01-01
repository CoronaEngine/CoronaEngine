#include <concurrency/dispatch.h>
#include "display_system.h"
#include "../common/shader_layouts.h"
#include "dsl/api/shader.h"
#include OCARINA_SHADER(shaders/composite.comp.glsl)
#include "presentation_surface.h"

#include <horizon/core/logging.h>
#include <kernel/engine_events.h>
#include <kernel/event/i_event_stream.h>

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
[[nodiscard]] bool is_vulkan_device_lost_message(std::string_view message) {
    return message.find("VK_ERROR_DEVICE_LOST") != std::string_view::npos ||
           message.find("VkResult=-4") != std::string_view::npos ||
           message.find("Vulkan device is lost") != std::string_view::npos ||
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

DisplaySystem::~DisplaySystem() { stop(); }

std::optional<ImageReceipt> DisplaySystem::try_layer_receipt(WindowKey window, LayerId layer) {
    const auto index = static_cast<unsigned>(layer);
    std::unique_lock lock(diagnostics_mutex_, std::try_to_lock);
    if (!lock || index >= layer_count) return {};
    const auto it = receipts_.find(window);
    return it != receipts_.end() ? it->second[index] : ImageReceipt{};
}

bool DisplaySystem::initialize(Kernel::ISystemContext*) {
    if (initialized_) return false;
    initialized_ = true;
    device_lost_ = false;
    PresentationEvents::instance().open();
    subscribe_windows();
    return true;
}

bool DisplaySystem::dag_enter() {
    if (!initialized_ || owner_ != std::thread::id{}) return false;
    owner_ = std::this_thread::get_id();
    // Startup must not require the native event pump.
    transparent_storage_ = HardwareImage(1, 1, HardwareImage::Format::RGBA16_FLOAT,
                                         HardwareImage::Usage::SampledStorageImage);
    if (!transparent_storage_) throw std::runtime_error("Display transparent image allocation failed");
    const std::array<std::uint16_t, 4> clear{};
    Gpu::Queue queue;
    const auto ready = queue.stream() << transparent_storage_.copyFrom(clear.data()) << Gpu::commit();
    queue.wait_completed(ready);
    composite_pipeline_.emplace(create_composite_pipeline());
    return true;
}

void DisplaySystem::dag_step(Kernel::DagSceneState scene) {
    scene_state_ = scene;
    update();
}

void DisplaySystem::dag_leave() {
    if (owner_ != std::this_thread::get_id()) return;
    while (!windows_.empty()) retire(windows_.begin()->first);
    bindings_.clear();
    composite_pipeline_.reset();
    transparent_storage_ = {};
    // Only now can the final drain acknowledge removals without touching WSI.
    PresentationEvents::instance().close();
    owner_ = {};
    initialized_ = false;
}

void DisplaySystem::stop() {
    Kernel::SystemBase::stop();
    // Initialization can be cancelled without ever starting the DAG.
    if (initialized_ && owner_ == std::thread::id{}) {
        PresentationEvents::instance().close();
        initialized_ = false;
    }
}

void DisplaySystem::shutdown() {
    unsubscribe_windows();
    opening_.clear();
    stop();
}

void DisplaySystem::window_opened(const WindowInfo& window) {
    auto& ticket = opening_[window.key];
    (void)PresentationEvents::instance().submit(PresentationOpened{window.key, window.native, ticket});
}

void DisplaySystem::window_closing(WindowKey key, WindowClose& close) {
    opening_.erase(key);
    (void)PresentationEvents::instance().submit(PresentationClosed{key, close.participate()});
}

void DisplaySystem::pump_windows(std::vector<WindowFeedback>& feedback) {
    for (auto it = opening_.begin(); it != opening_.end();) {
        const auto result = it->second.result();
        if (!result) { ++it; continue; }
        if (result->status != WindowResult::Status::Succeeded)
            feedback.push_back({.window = it->first, .close = true});
        it = opening_.erase(it);
    }
}

void DisplaySystem::Layer::cancel() {
    if (binding.first_present_ticket) binding.first_present_ticket->cancel("Layer retired");
    binding = {};
    reader = {};
    last_change = {};
}

void DisplaySystem::apply(PresentationOpened event) {
    if (device_lost_ || !bindings_.can_register(event.window, event.surface)) {
        if (event.registration_ticket) event.registration_ticket->fail("Invalid presentation surface");
        if (!bindings_.native(event.window)) bindings_.retire(event.window);
        return;
    }
    auto& window = windows_[event.window];
    window.native = event.surface;
    if (event.registration_ticket) {
        if (window.displayer) event.registration_ticket->succeed();
        else window.registrations.push_back(*event.registration_ticket);
    }
    bindings_.registered(event.window, event.surface,
                         [this](auto binding) { bind(std::move(binding)); });
}

void DisplaySystem::apply(PresentationClosed event) {
    retire(event.window);
    event.removal_ticket.succeed();
}

void DisplaySystem::apply(LayerBindingChanged event) {
    if (device_lost_) {
        if (event.first_present_ticket) event.first_present_ticket->fail("Device lost");
        return;
    }
    bindings_.update(std::move(event), [this](auto binding) { bind(std::move(binding)); });
}

void DisplaySystem::bind(LayerBindingChanged event) {
    auto& window = windows_.at(event.window);
    auto& layer = window.layers[static_cast<unsigned>(event.layer)];
    window.cache_valid = false;
    if (layer.binding.first_present_ticket) layer.binding.first_present_ticket->cancel("Layer replaced");
    if (!event.source) {
        layer.cancel();
        if (event.first_present_ticket) event.first_present_ticket->cancel("Layer unbound");
        return;
    }
    if (!event.source.same_source(layer.binding.source)) {
        layer.cancel();
        layer.reader = ImageReader(event.source);
    }
    if (layer.reader.closed()) {
        if (event.first_present_ticket) event.first_present_ticket->fail("Image source unavailable");
        layer.cancel();
        return;
    }
    layer.binding = std::move(event);
    layer.last_change = {};
}

void DisplaySystem::register_pending() {
    // Defer native calls until the entire batch has run. A close in that
    // batch cancels creation, even when a binding arrived before the open.
    for (auto it = windows_.begin(); it != windows_.end();) {
        auto& [key, window] = *it++;
        if (window.displayer) continue;
        try {
            if (device_lost_) throw std::runtime_error("Device lost");
            window.displayer.emplace(DisplayDetail::horizon_native_window(window.native));
            for (const auto& ticket : window.registrations) ticket.succeed();
            window.registrations.clear();
        } catch (const std::exception& error) {
            if (is_vulkan_device_lost_message(error.what())) device_lost(error.what());
            for (const auto& ticket : window.registrations) ticket.fail(error.what());
            for (auto& layer : window.layers)
                if (layer.binding.first_present_ticket) layer.binding.first_present_ticket->fail(error.what());
            CFW_LOG_ERROR("Display registration failed for window {}: {}", key.id, error.what());
            retire(key);
        }
    }
}

void DisplaySystem::retire(WindowKey key) {
    bindings_.retire(key);
    if (auto it = windows_.find(key); it != windows_.end()) {
        auto& window = it->second;
        for (const auto& ticket : window.registrations) ticket.cancel("Window retired");
        for (auto& layer : window.layers) layer.cancel();
        try {
            window.queue.drain();
        } catch (const std::exception& error) {
            device_lost(error.what());
        }
        windows_.erase(it);
        std::lock_guard lock(diagnostics_mutex_);
        receipts_.erase(key);
    }
}

void DisplaySystem::update() {
    if (owner_ != std::this_thread::get_id())
        throw std::logic_error("Display updates require the DAG owner");
    for (auto& event : PresentationEvents::instance().drain())
        std::visit([this](auto&& payload) { apply(std::move(payload)); }, std::move(event));
    register_pending();
    for (auto& [key, window] : windows_) {
        if (device_lost_) break;
        try {
            compose_and_present(window);
        } catch (const std::exception& error) {
            window.cache_valid = false;
            if (is_vulkan_device_lost_message(error.what())) device_lost(error.what());
            else CFW_LOG_ERROR("Display retry for window {}: {}", key.id, error.what());
        }
        std::lock_guard lock(diagnostics_mutex_);
        auto& receipts = receipts_[key];
        for (unsigned i = 0; i < layer_count; ++i) {
            receipts[i] = window.layers[i].reader.receipt();
            receipts[i].binding_revision = window.layers[i].binding.revision;
        }
    }
}

ComputePipeline<> DisplaySystem::create_composite_pipeline() {
    return ComputePipeline<>(Gpu::Stages::computeStage<Gpu::Stages::DisplayPush>(
        ocarina::shader_library::composite_comp_glsl));
}

void DisplaySystem::submit_composite(Window& window, Inputs& inputs, std::uint32_t width,
                                     std::uint32_t height, bool encode_srgb) {
    const auto describe = [&](unsigned i) -> Gpu::Stages::LayerPush {
        if (!inputs[i]) return {};
        const auto& meta = inputs[i]->metadata();
        const bool rect = window.layers[i].binding.placement == ImagePlacement::FrameViewport;
        return {0, meta.description.sample_flags(), meta.width, meta.height,
                rect ? meta.viewport_x : 0, rect ? meta.viewport_y : 0,
                rect ? meta.viewport_width : width, rect ? meta.viewport_height : height};
    };
    const auto image = [&](unsigned i) -> const HardwareImage& {
        return inputs[i] ? inputs[i]->image() : transparent_storage_;
    };
    const unsigned lower = window.layers[0].binding.order <= window.layers[1].binding.order ? 0 : 1;
    const unsigned upper = 1 - lower;
    const Gpu::Stages::DisplayPush params{describe(lower), describe(upper), 0, width, height, encode_srgb ? 1u : 0u};
    const auto descriptors = Gpu::Stages::bindDisplay(image(lower), image(upper), window.output);

    for (const auto& input : inputs) if (input) window.queue.wait(input->ready());
    window.last_receipt = window.queue.stream()
        << composite_pipeline_->dispatch(Gpu::Stages::groups8x8(width, height),
                                         Gpu::Stages::parameterBytes(params), descriptors)
        << Gpu::commit();
    // The compositor is the final reader of each source. The swapchain only
    // reads the window-owned output, so release inputs before presentation.
    for (auto& input : inputs) if (input) input->consumed(window.last_receipt);
}

void DisplaySystem::compose_and_present(Window& window) {
    bool bound = false;
    for (auto& layer : window.layers) {
        if (!layer.binding.source) continue;
        if (layer.reader.closed()) {
            layer.cancel();
            window.cache_valid = false;
            continue;
        }
        bound = true;
        // An interrupted step may have overwritten the old allocation. Drop
        // this publication even while minimized, until a new receipt arrives.
        if (layer.binding.requires_successful_step && scene_state_ == Kernel::DagSceneState::Failed)
            layer.reader.invalidate();
    }
    if (!bound && !window.has_content) return;
    auto& displayer = *window.displayer;
    const auto surface = DisplayDetail::query_presentation_surface(window.native, displayer);
    const auto [width, height] = surface.extent;
    if (!width || !height) {
        window.cache_valid = false;
        return;
    }

    FrameSignature signature{width, height, static_cast<std::uint32_t>(surface.format.format)};
    const auto& previous = window.last_signature;
    const bool reusable = window.cache_valid && displayer.hasPresentedFrame() &&
                          width == previous.width && height == previous.height &&
                          signature.format == previous.format;
    const auto start = Clock::now();
    Inputs inputs;
    bool has_content = false;
    // Sample a pacing layer first. When unchanged, leave a faster producer's
    // pending snapshot untouched. Never hold a lease across a sleep or tick.
    const auto paced = [&](unsigned i) {
        const auto& binding = window.layers[i].binding;
        return binding.target_fps > 0 && binding.coalesce_budget.count() > 0;
    };
    const unsigned first = !paced(0) && paced(1) ? 1 : 0;
    for (unsigned n = 0; n < layer_count; ++n) {
        const unsigned i = (first + n) % layer_count;
        auto& layer = window.layers[i];
        if (!layer.binding.source) continue;
        if (layer.binding.requires_successful_step && scene_state_ == Kernel::DagSceneState::Failed) continue;
        if (auto input = layer.reader.acquire(window.queue)) {
            auto& stamp = signature.layers[i];
            stamp = {layer.binding.revision, input->ready().serial, input->metadata()};
            if (n == 0 && paced(i) && reusable && stamp == previous.layers[i] &&
                !window.layers[1 - i].binding.first_present_ticket &&
                scene_state_ == Kernel::DagSceneState::Complete) {
                const auto elapsed = start - layer.last_change;
                if (elapsed < layer.binding.coalesce_budget &&
                    elapsed < std::chrono::duration<double>(1.25 / layer.binding.target_fps)) return;
            }
            has_content = true;
            inputs[i].emplace(std::move(*input));
        }
    }
    if (!has_content && !window.has_content) return;
    if (reusable && signature == previous) {
        ++window.skipped_frames;
        return;
    }

    if (width != previous.width || height != previous.height || !window.output) {
        window.queue.wait_idle(window.last_receipt);
        window.output = HardwareImage(width, height, HardwareImage::Format::RGBA16_FLOAT,
                                      HardwareImage::Usage::SampledStorageImage);
        if (!window.output) throw std::runtime_error("Display output allocation failed");
    }

    window.cache_valid = false;
    const auto submit = Clock::now();
    submit_composite(window, inputs, width, height,
                     !DisplayDetail::presentation_surface_encodes_srgb(surface.format.format));
    const auto present = Clock::now();
    window.last_receipt = window.queue.stream() << displayer(window.output) << Gpu::commit();
    if (!displayer.hasPresentedFrame()) return;
    const auto end = Clock::now();
    for (unsigned i = 0; i < layer_count; ++i) {
        if (!inputs[i]) continue;
        auto& layer = window.layers[i];
        if (signature.layers[i] != previous.layers[i]) layer.last_change = end;
        layer.reader.presented(signature.layers[i].frame.frame_index);
        if (signature.layers[i].revision != previous.layers[i].revision &&
            std::getenv("CORONA_DISPLAY_FIRST_FRAME")) {
            CFW_LOG_INFO("Display first present layer={} revision={} frame={} extent={}x{}",
                         i, signature.layers[i].revision, signature.layers[i].frame.frame_index, width, height);
        }
        if (auto first_present = std::exchange(layer.binding.first_present_ticket, {}))
            first_present->succeed();
    }
    window.last_signature = signature;
    window.cache_valid = true;
    window.has_content = has_content;
    if (std::getenv("CORONA_DISPLAY_PROFILE")) {
        const auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
        CFW_LOG_INFO("DisplayFrameProfile extent={}x{} skipped={} setup_ms={} composite_submit_ms={} present_submit_ms={} total_ms={}",
                     width, height, window.skipped_frames, ms(start, submit), ms(submit, present), ms(present, end), ms(start, end));
    }
}

void DisplaySystem::device_lost(const std::string& message) {
    if (std::exchange(device_lost_, true)) return;
    for (auto& [key, window] : windows_) {
        for (const auto& ticket : window.registrations) ticket.fail(message);
        for (auto& layer : window.layers)
            if (layer.binding.first_present_ticket) layer.binding.first_present_ticket->fail(message);
    }
    bindings_.clear();
    CFW_LOG_CRITICAL("Display device lost: {}", message);
    if (context()) {
        if (auto* stream = context()->event_stream_registry())
            Corona::Dispatch::publish(*stream->get_stream<Events::EngineShutdownEvent>(), Events::EngineShutdownEvent{});
    }
}

}  // namespace Corona::Systems
