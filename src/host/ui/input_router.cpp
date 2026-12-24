#include "input_router.h"

#include "sdl/sdl_utils.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Corona::Systems::UI {

const InputRegion* InputRouter::region(Panels::ViewId view) const {
    if (view) {
        for (const auto& item : regions_)
            if (item.view == view) return &item;
        if (workspace_ && workspace_->view == view) return &*workspace_;
    }
    return nullptr;
}

const InputRegion* InputRouter::focused_region() const {
    return region(focused_);
}

Panels::ViewId InputRouter::hit_test(SDL_WindowID window, SDL_FPoint position) const {
    const auto* item = hit(window, position);
    return item ? item->view : Panels::ViewId{};
}

const InputRegion* InputRouter::hit(SDL_WindowID window, SDL_FPoint position) const {
    // Half-open bounds keep the first pixel of an adjacent view unambiguous.
    auto contains = [position](const SDL_FRect& rect) {
        return position.x >= rect.x && position.x < rect.x + rect.w &&
               position.y >= rect.y && position.y < rect.y + rect.h;
    };
    for (const auto& item : regions_) {
        if (item.window == window && contains(item.content) && !contains(item.passthrough))
            return item.view ? &item : nullptr;
    }
    if (workspace_ && workspace_->window == window && contains(workspace_->content))
        return &*workspace_;
    return nullptr;
}

bool InputRouter::send(Panels::ViewId view, Panels::Input input) {
    if (sink_->post_input(view, std::move(input))) return true;
    // A retired or saturated view cannot own a partially delivered gesture.
    // The mailbox reserves a focus reset even when ordinary input is full.
    if (view == captured_) sink_->post_input(view, Panels::CaptureLost{});
    sink_->post_input(view, Panels::Focus{false});
    if (focused_ == view) focused_ = {};
    if (hovered_ == view) hovered_ = {};
    if (captured_ == view) {
        captured_ = {};
        buttons_ = 0;
    }
    return false;
}

void InputRouter::leave() {
    if (hovered_) send(std::exchange(hovered_, {}), Panels::MouseMove{last_mouse_, true});
}

void InputRouter::cancel_capture() {
    buttons_ = 0;
    if (captured_) send(std::exchange(captured_, {}), Panels::CaptureLost{});
}

void InputRouter::focus(Panels::ViewId view) {
    if (!enabled_ || !sink_ || focused_ == view || (view && !region(view))) return;
    if (captured_ && captured_ != view) cancel_capture();
    if (focused_) send(std::exchange(focused_, {}), Panels::Focus{false});
    if (view && send(view, Panels::Focus{true})) focused_ = view;
}

void InputRouter::set_workspace(std::optional<InputRegion> next) {
    if (workspace_ && (!next || next->view != workspace_->view || next->window != workspace_->window)) {
        if (hovered_ == workspace_->view) leave();
        if (captured_ == workspace_->view) cancel_capture();
        if (focused_ == workspace_->view) focus({});
    }
    workspace_ = next;
}

void InputRouter::set_layout(std::vector<InputRegion> regions) {
    // Do not transfer a gesture or an IME composition to a reused slot, a
    // different platform window, or the next tab in a dock.
    auto retired = [&](Panels::ViewId view) {
        if (workspace_ && workspace_->view == view) return false;
        const auto* old = region(view);
        return old && std::none_of(regions.begin(), regions.end(), [&](const auto& item) {
            return item.view == view && item.window == old->window;
        });
    };
    if (retired(hovered_)) leave();
    if (retired(captured_)) cancel_capture();
    if (retired(focused_)) focus({});
    regions_ = std::move(regions);
}

void InputRouter::reset() {
    cancel_capture();
    leave();
    focus({});
    modifiers_.clear();
    regions_.clear();
    workspace_.reset();
}

void InputRouter::set_enabled(bool enabled) {
    if (enabled_ && !enabled) {
        cancel_capture();
        leave();
        focus({});
        modifiers_.clear();
    }
    enabled_ = enabled;
}

void InputRouter::pointer(const SDL_Event& event, SDL_WindowID window, SDL_FPoint position) {
    // A drag that started on a title bar or splitter stays with the native UI.
    if (event.type == SDL_EVENT_MOUSE_MOTION && !captured_ && event.motion.state) {
        leave();
        return;
    }
    const bool down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
    const bool up = event.type == SDL_EVENT_MOUSE_BUTTON_UP;
    Panels::MouseButton button{};
    SDL_MouseButtonFlags mask = 0;
    if (down || up) {
        switch (event.button.button) {
            case SDL_BUTTON_LEFT: button = Panels::MouseButton::Left; break;
            case SDL_BUTTON_RIGHT: button = Panels::MouseButton::Right; break;
            case SDL_BUTTON_MIDDLE: button = Panels::MouseButton::Middle; break;
            default: return;
        }
        mask = SDL_BUTTON_MASK(event.button.button);
        if (up && !(buttons_ & mask)) return;  // A press on native chrome.
    }

    const auto* under_cursor = hit(window, position);
    const auto* target = captured_ ? region(captured_) : under_cursor;
    const auto view = target ? target->view : Panels::ViewId{};
    if (hovered_ != view) leave();
    if (down && !captured_) focus(view);
    if (!target || (down && focused_ != view)) return;

    if (window != target->window) {
        // An SDL capture may cross a detached window or a negative screen origin.
        const auto overlay = std::find_if(regions_.begin(), regions_.end(),
                                          [&](const auto& item) { return item.window == window; });
        const auto* source = workspace_ && workspace_->window == window ? &*workspace_ :
                             (overlay != regions_.end() ? &*overlay : nullptr);
        if (!source) {
            if (up) cancel_capture();
            return;
        }
        position.x += source->window_origin.x - target->window_origin.x;
        position.y += source->window_origin.y - target->window_origin.y;
    }

    if (down) {
        captured_ = view;
        buttons_ |= mask;
    }
    if (up) buttons_ &= ~mask;
    const auto keys = modifiers_.find(target->window);
    last_mouse_ = {static_cast<int>(std::floor(position.x - target->content.x)),
                   static_cast<int>(std::floor(position.y - target->content.y)),
                   translate_modifiers(keys == modifiers_.end() ? SDL_KMOD_NONE : keys->second, buttons_)};
    if (hovered_ != view || event.type == SDL_EVENT_MOUSE_MOTION) {
        if (!send(view, Panels::MouseMove{last_mouse_})) return;
        hovered_ = view;
    }
    if (down || up) {
        send(view, Panels::MouseClick{last_mouse_, button, up, std::max(1, int(event.button.clicks))});
        if (up && !buttons_) {
            captured_ = {};
            if (under_cursor != target) leave();
        }
    } else if (event.type == SDL_EVENT_MOUSE_WHEEL) {
        const float step = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -120.0f : 120.0f;
        send(view, Panels::MouseWheel{last_mouse_,
                                      static_cast<int>(std::lround(step * event.wheel.x)),
                                      static_cast<int>(std::lround(step * event.wheel.y))});
    }
}

void InputRouter::route(const SDL_Event& event) {
    if (!enabled_ || !sink_) return;
    switch (event.type) {
        case SDL_EVENT_MOUSE_MOTION:
            pointer(event, event.motion.windowID, {event.motion.x, event.motion.y});
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            pointer(event, event.button.windowID, {event.button.x, event.button.y});
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            pointer(event, event.wheel.windowID, {event.wheel.mouse_x, event.wheel.mouse_y});
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            // Preserve the order of modifier transitions within this poll batch.
            // SDL_GetModState() can already describe a later key event.
            modifiers_[event.key.windowID] = event.key.mod;
            [[fallthrough]];
        case SDL_EVENT_TEXT_INPUT:
        case SDL_EVENT_TEXT_EDITING:
            if (const auto* owner = focused_region()) {
                if (auto input = translate_sdl_input(event, owner->window)) send(focused_, std::move(*input));
            }
            break;
        case SDL_EVENT_WINDOW_MOVED:
            if (workspace_ && workspace_->window == event.window.windowID)
                workspace_->window_origin = {float(event.window.data1), float(event.window.data2)};
            for (auto& item : regions_) {
                if (item.window == event.window.windowID)
                    item.window_origin = {float(event.window.data1), float(event.window.data2)};
            }
            break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
            if (!captured_) {
                if (const auto* item = region(hovered_); item && item->window == event.window.windowID) leave();
            }
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_WINDOW_HIDDEN:
        case SDL_EVENT_WINDOW_MINIMIZED:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        case SDL_EVENT_WINDOW_DESTROYED: {
            const auto window = event.window.windowID;
            if (const auto* item = region(captured_); item && item->window == window) cancel_capture();
            if (const auto* item = region(hovered_); item && item->window == window) leave();
            if (const auto* item = focused_region(); item && item->window == window) focus({});
            modifiers_.erase(window);
            if (event.type != SDL_EVENT_WINDOW_FOCUS_LOST) {
                if (workspace_ && workspace_->window == window) workspace_.reset();
                std::erase_if(regions_, [window](const auto& item) { return item.window == window; });
            }
            break;
        }
    }
}

}  // namespace Corona::Systems::UI
