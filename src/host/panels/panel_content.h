#pragma once

#include "panel_input.h"

#include <chrono>
#include <functional>
#include <memory>
#include <vector>

namespace Corona::Panels {

struct PanelSpec {
    std::string kind;  // Empty selects the main workspace.
    int width, height;
    std::uintptr_t parent_window;
};

struct Geometry {
    int width, height;  // Logical pixels, as used by input and frame dimensions.
    int screen_x, screen_y;
    float scale_x, scale_y;
    bool operator==(const Geometry&) const = default;
};

struct Rect { int x, y, width, height; };
struct Event {
    enum class Kind { Created, Closed, Failed, CaretChanged, OpenPanel };
    Kind kind;
    ViewId view{};
    Rect caret{};
    std::string panel_kind;
};

// A complete, tightly packed premultiplied BGRA image including popup composition.
// The lease is immutable and remains valid across resize, close and shutdown.
struct Frame {
    ViewId view;
    std::uint64_t sequence;
    int width, height;
    std::vector<std::uint8_t> bgra;
};

// Main-thread interface for a panel producer. No backend lifecycle or
// executable page configuration is exposed to the native presentation code.
class PanelContent : public InputSink {
   public:
    [[nodiscard]] virtual ViewId open(const PanelSpec& panel) = 0;
    virtual void close(ViewId view) = 0;
    virtual bool set_geometry(ViewId view, Geometry geometry) = 0;
    virtual bool set_visible(ViewId view, bool visible) = 0;
    virtual void request_redraw(ViewId view) = 0;

    // Arm a one-shot signal before waiting. The callback may run on any thread.
    virtual std::chrono::milliseconds prepare_wait(std::chrono::milliseconds limit,
                                                   std::function<void()> notify) = 0;
    // Poll after every input batch, including iterations without a presentation.
    virtual std::vector<Event> poll_events() = 0;
    virtual std::shared_ptr<const Frame> take_latest_frame(ViewId view) = 0;
};

}  // namespace Corona::Panels
