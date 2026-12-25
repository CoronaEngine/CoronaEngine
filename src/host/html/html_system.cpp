#include "html_system.h"

#include <core/engine_extensions.h>
#include <host/html/html_service.h>
#include <systems/common/image/presentation_events.h>
#include <horizon/core/logging.h>

#include <algorithm>
#include <utility>

namespace Corona::Html {

using Kernel::SystemState;

HtmlSystem::HtmlSystem(std::shared_ptr<HtmlService> service, std::string entry)
    : entry_(std::move(entry)), service_(std::move(service)) {}

HtmlSystem::~HtmlSystem() { stop(); }

bool HtmlSystem::initialize(Kernel::ISystemContext*) {
    if (get_state() != SystemState::idle || !service_ || !service_->prepare()) return false;
    state_ = SystemState::running;
    subscribe_windows();
    return true;
}

void HtmlSystem::start() {
    // Page scripts must not run until every provider and the DAG are ready.
    if (get_state() == SystemState::running) service_->activate();
}

void HtmlSystem::update() {
    // Standalone HTML hosts own their own ViewIds and event drain.
    if (get_state() == SystemState::running) service_->pump();
}

void HtmlSystem::stop() {
    if (get_state() != SystemState::running) return;
    state_ = SystemState::stopping;
    unsubscribe_windows();
    for (auto& [key, page] : pages_) detach_page(key);
    pages_.clear();
    service_->shutdown();
    // Also covers rollback between prepare() and activate(). No browser can
    // outlive the parent after the backend has joined its UI thread.
    for (auto& [id, pending] : closing_) if (pending.ticket) pending.ticket->succeed();
    closing_.clear();
    state_ = SystemState::stopped;
}

UiViewId HtmlSystem::view_for(WindowKey key) const {
    const auto it = pages_.find(key);
    return it != pages_.end() ? it->second.view : UiViewId{};
}

void HtmlSystem::window_opened(const WindowInfo& window) {
    if (entry_.empty()) return;
    auto [it, added] = pages_.try_emplace(window.key, Page{window});
    if (added && !attach_page(window.key)) it->second.failed = true;
}

bool HtmlSystem::attach_page(WindowKey key) {
    const auto it = pages_.find(key);
    if (it == pages_.end() || entry_.empty()) return false;
    auto& page = it->second;
    if (page.view) return true;
    const auto& g = page.window.geometry;
    ViewDesc desc;
    desc.url = entry_;
    desc.route = "/MainPage";
    desc.transparent = true;
    desc.transparent_routes = {"/", "/MainPage"};
    desc.parent_window = reinterpret_cast<std::uintptr_t>(page.window.native);
    desc.width = std::max(1, g.width);
    desc.height = std::max(1, g.height);
    page.view = service_->create_view(std::move(desc));
    if (!page.view) return false;
    page.failed = false;
    page.visible = true;
    page.sent = {};
    (void)sync_geometry(page);
    LayerBindingChanged binding{key, LayerId::Second, ++page.revision, service_->image_source(page.view), 1};
    if (!binding.source) {
        detach_page(key);
        return false;
    }
    page.first_present = binding.first_present_ticket.emplace();
    // No subscriber in a window-only host. The service still owns a normal
    // mailbox and a standalone client can read it without a GPU dependency.
    if (!PresentationEvents::instance().submit(std::move(binding))) page.first_present.reset();
    return true;
}

void HtmlSystem::detach_page(WindowKey key) {
    const auto it = pages_.find(key);
    if (it == pages_.end() || !it->second.view) return;
    auto& page = it->second;
    const auto id = std::exchange(page.view, {});
    page.first_present.reset();
    (void)PresentationEvents::instance().submit(LayerBindingChanged{key, LayerId::Second, ++page.revision, {}});
    closing_.emplace(id, Closing{key});
    service_->close_view(id);
}

void HtmlSystem::window_closing(WindowKey key, WindowClose& close) {
    if (!pages_.contains(key)) return;
    detach_page(key);
    pages_.erase(key);
    // A replaced page can still be closing under the same native parent.
    for (auto& [id, pending] : closing_)
        if (pending.key == key && !pending.ticket) pending.ticket = close.participate();
}

bool HtmlSystem::sync_geometry(Page& page) {
    const auto& g = page.window.geometry;
    if (!page.view) return false;
    if (page.visible != g.drawable()) {
        if (!service_->post(page.view, Visibility{g.drawable()})) return false;
        page.visible = g.drawable();
    }
    if (!page.visible) return false;
    if (page.sent == g) return true;
    Geometry geometry{g.width, g.height, g.screen_x, g.screen_y,
                      static_cast<float>(g.pixel_width) / g.width,
                      static_cast<float>(g.pixel_height) / g.height};
    if (!service_->post(page.view, geometry)) return false;
    page.sent = g;
    return true;
}

void HtmlSystem::window_changed(const WindowInfo& window) {
    if (auto it = pages_.find(window.key); it != pages_.end()) {
        it->second.window = window;
        (void)sync_geometry(it->second);
    }
}

bool HtmlSystem::window_input(WindowKey key, const WindowInput::Input& input) {
    const auto it = pages_.find(key);
    if (it == pages_.end() || !it->second.view) return true;
    const bool resetting = std::holds_alternative<CaptureLost>(input) ||
        (std::holds_alternative<Focus>(input) && !std::get<Focus>(input).focused);
    if (!resetting && !sync_geometry(it->second)) return false;
    return service_->post_input(it->second.view, input);
}

std::chrono::milliseconds HtmlSystem::prepare_window_wait(std::chrono::milliseconds limit,
                                                           const std::function<void()>& wake) {
    service_->dispatch_pending();
    return service_->prepare_wait(limit, wake);
}

void HtmlSystem::pump_windows(std::vector<WindowFeedback>& feedback) {
    // Acknowledge the wake before draining to avoid a race with the next paint.
    // On Windows the host does not run CEF. Elsewhere this is its single pump.
    service_->pump();
    if (pages_.empty() && closing_.empty()) return;
    for (const auto& event : service_->drain_events()) {
        const auto terminal = event.kind == Event::Kind::Closed || event.kind == Event::Kind::Failed;
        if (auto retiring = closing_.find(event.view); retiring != closing_.end()) {
            if (terminal) {
                if (retiring->second.ticket) retiring->second.ticket->succeed();
                closing_.erase(retiring);
            }
            continue;
        }
        auto it = std::find_if(pages_.begin(), pages_.end(), [&](const auto& pair) {
            return pair.second.view == event.view;
        });
        if (it == pages_.end()) continue;
        auto& [key, page] = *it;
        if (terminal) {
            page.view = {};
            page.failed = true;
            page.first_present.reset();
        } else if (event.kind == Event::Kind::CaretChanged) {
            feedback.push_back({.window = key, .caret = event.caret});
        } else if (event.kind == Event::Kind::CursorChanged) {
            feedback.push_back({.window = key, .cursor = event.cursor});
        }
    }
    for (auto& [key, page] : pages_) {
        if (page.first_present) {
            if (const auto result = page.first_present->result()) {
                page.first_present.reset();
                if (result->status != WindowResult::Status::Succeeded) {
                    CFW_LOG_ERROR("First present failed for window {}: {}", key.id, result->message);
                    page.failed = true;
                }
            }
        }
        if (std::exchange(page.failed, false)) feedback.push_back({.window = key, .close = true});
        else if (page.view && page.sent != page.window.geometry) (void)sync_geometry(page);
    }
}

bool register_engine_module(std::shared_ptr<HtmlService> service, std::string entry) {
    if (!service) return false;
    return register_engine_system_provider({
        .bit = kEngineSystemHtml,
        .name = "HTML",
        .create = [service = std::move(service), entry = std::move(entry)] {
            return std::make_shared<HtmlSystem>(service, entry);
        },
    });
}

}  // namespace Corona::Html
