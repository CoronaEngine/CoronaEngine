#pragma once

#include "html_input.h"
#include <systems/common/cpu_frame_mailbox.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace Corona::Html {

using ViewId = UiViewId;
using Rect = WindowInput::Rect;
using Frame = CpuUiFrame;

struct Geometry {
    int width{}, height{};
    int screen_x{}, screen_y{};
    float scale_x{1}, scale_y{1};
    bool operator==(const Geometry&) const = default;
};

struct Event {
    enum class Kind { Created, Closed, Failed, CaretChanged, CursorChanged };
    Kind kind;
    ViewId view{};
    Rect caret{};
    WindowInput::Cursor cursor{};
};

struct ViewDesc {
    std::string url;  // Absolute local path or URL.
    std::string route;
    int width = 800;
    int height = 600;
    bool transparent = false;
    std::vector<std::string> transparent_routes;  // Empty applies to the entire view.
    std::uintptr_t parent_window = 0;            // Optional native OS handle.
};

struct Visibility { bool visible; };
struct Invalidate {};
using Command = std::variant<Geometry, Visibility, Invalidate, Input>;

class HtmlService {
   public:
    virtual ~HtmlService() = default;

    // Start and shutdown on the application main thread, once per process.
    // Shut down before releasing the last service reference or any parent window.
    virtual bool start() = 0;
    // Engine assembly has two phases. Prepare the runtime and accept view
    // commands, then release them once all providers have initialized. Simple
    // hosts without deferred browser creation can use the one-step start().
    virtual bool prepare() { return start(); }
    virtual void activate() {}
    // Native host thread. Arm a one-shot wakeup before waiting in the native loop.
    // notify may run on any thread and must only signal the host, never pump.
    virtual std::chrono::milliseconds prepare_wait(std::chrono::milliseconds limit,
                                                   std::function<void()> /*notify*/) { return limit; }
    // On Windows the HTML thread runs CEF autonomously. These host hooks
    // acknowledge notifications on Windows and drive CEF on other platforms.
    virtual void pump() = 0;
    virtual void dispatch_pending() = 0;
    virtual void shutdown() = 0;

    // Thread-safe mailbox. Closing retires the handle immediately. The Closed
    // event follows backend teardown, possibly after the slot has been reused.
    [[nodiscard]] virtual ViewId create_view(ViewDesc desc) = 0;
    // Per-view backpressure. post returns false for stale handles, invalid
    // geometry or a full queue. A bounded reserve accepts releases in order.
    // On rejected input, clear local input state and post Focus{false}. This
    // last reset is always admitted for a live view, even if the reserve is
    // exhausted. Close never competes with input for capacity.
    static constexpr std::size_t max_pending_commands = 4096;
    virtual bool post(ViewId view, Command command) = 0;
    bool post_input(ViewId view, Input input) { return post(view, std::move(input)); }
    virtual bool close_view(ViewId view) = 0;
    virtual std::vector<Event> drain_events() = 0;
    // A weak source never claims a view until a consumer opens its reader.
    [[nodiscard]] virtual ImageSource image_source(ViewId view) = 0;
    // A bound view can only be drained through its movable reader.
    // Standalone take_latest_frame calls return empty until it is released.
    [[nodiscard]] virtual CpuFrameReader acquire_frame_reader(ViewId view) = 0;
    // Single consumer. If three frames are leased, publication waits for a
    // release and resumes with the newest complete image.
    virtual std::shared_ptr<const Frame> take_latest_frame(ViewId view) = 0;
};

// Single process and CPU output for every host. Windows owns a dedicated CEF thread.
std::shared_ptr<HtmlService> create_html_service();

}  // namespace Corona::Html
