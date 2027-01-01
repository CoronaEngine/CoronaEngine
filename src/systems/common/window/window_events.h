#pragma once

#include <shared/presentation/window_input.h>
#include "window_key.h"
#include "window_ticket.h"
#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
#include <utility>
#include <vector>

namespace Corona {

struct WindowGeometry {
    int width{}, height{}, pixel_width{}, pixel_height{};
    int screen_x{}, screen_y{};
    bool visible{};
    bool operator==(const WindowGeometry&) const = default;
    [[nodiscard]] float scale_x() const { return width > 0 ? static_cast<float>(pixel_width) / width : 0.f; }
    [[nodiscard]] float scale_y() const { return height > 0 ? static_cast<float>(pixel_height) / height : 0.f; }
    [[nodiscard]] bool drawable() const {
        return visible && width > 0 && height > 0 && pixel_width > 0 && pixel_height > 0;
    }
};

struct WindowInfo {
    WindowKey key;
    void* native{};
    bool primary{};
    WindowGeometry geometry;
};

struct WindowClose {
    std::vector<WindowTicket> pending;
    [[nodiscard]] WindowTicket participate() { return pending.emplace_back(); }
    [[nodiscard]] bool complete() const {
        return std::all_of(pending.begin(), pending.end(), [](const auto& ticket) {
            const auto result = ticket.result();
            return result && result->status == WindowResult::Status::Succeeded;
        });
    }
};

struct WindowFeedback {
    WindowKey window;
    std::optional<WindowInput::Rect> caret;
    std::optional<WindowInput::Cursor> cursor;
    bool close{};
    bool reset_input{};
};

// Observers are connected during system initialization, before the first
// window. All callbacks and disconnects run on the native owner thread.
// Downstream queues implement their own thread handoff. In particular input
// never waits for a bounded queue that only this same pump can drain.
class WindowObserver {
   public:
    WindowObserver() = default;
    WindowObserver(const WindowObserver&) = delete;
    WindowObserver& operator=(const WindowObserver&) = delete;
    virtual ~WindowObserver();

   protected:
    void subscribe_windows();
    void unsubscribe_windows();

   private:
    friend class WindowEvents;
    virtual void window_opened(const WindowInfo&) {}
    virtual void window_changed(const WindowInfo&) {}
    virtual bool window_input(WindowKey, const WindowInput::Input&) { return true; }
    virtual void window_closing(WindowKey, WindowClose&) {}
    virtual void pump_windows(std::vector<WindowFeedback>&) {}
    virtual std::chrono::milliseconds prepare_window_wait(std::chrono::milliseconds limit,
                                                          const std::function<void()>&) { return limit; }
    bool subscribed_{};
};

class WindowEvents {
   public:
    static WindowEvents& instance() {
        static WindowEvents events;
        return events;
    }
    void opened(const WindowInfo& window) {
        for (auto* observer : observers_) observer->window_opened(window);
    }
    void changed(const WindowInfo& window) {
        for (auto* observer : observers_) observer->window_changed(window);
    }
    bool input(WindowKey key, const WindowInput::Input& input) {
        bool delivered = true;
        for (auto* observer : observers_) delivered &= observer->window_input(key, input);
        return delivered;
    }
    void closing(WindowKey key, WindowClose& close) {
        for (auto* observer : observers_) observer->window_closing(key, close);
    }
    std::chrono::milliseconds prepare_wait(std::chrono::milliseconds limit,
                                            const std::function<void()>& wake) {
        for (auto* observer : observers_) limit = std::min(limit, observer->prepare_window_wait(limit, wake));
        return limit;
    }
    // During a synchronous close keep processing acknowledgements. Preserve
    // unrelated replies for the next native update, including cursor changes.
    void progress() {
        for (auto* observer : observers_) observer->pump_windows(feedback_);
    }
    // A client can release capture, focus and IME state without closing its
    // native window. Process this before routing the next batch of input.
    void reset_input(WindowKey window) {
        feedback_.push_back({.window = window, .reset_input = true});
    }
    [[nodiscard]] std::vector<WindowFeedback> drain_feedback() {
        return std::exchange(feedback_, {});
    }

   private:
    friend class WindowObserver;
    std::vector<WindowObserver*> observers_;
    std::vector<WindowFeedback> feedback_;
};

inline WindowObserver::~WindowObserver() { unsubscribe_windows(); }
inline void WindowObserver::subscribe_windows() {
    if (!subscribed_) WindowEvents::instance().observers_.push_back(this);
    subscribed_ = true;
}
inline void WindowObserver::unsubscribe_windows() {
    if (subscribed_) {
        auto& events = WindowEvents::instance();
        std::erase(events.observers_, this);
        if (events.observers_.empty()) events.feedback_.clear();
    }
    subscribed_ = false;
}

}  // namespace Corona
