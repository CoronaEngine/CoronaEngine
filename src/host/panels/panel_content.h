#pragma once

#include "panel_geometry.h"
#include "panel_input.h"
#include <systems/common/cpu_frame_mailbox.h>

#include <chrono>
#include <functional>
#include <vector>

namespace Corona::Panels {

struct PanelSpec {
    int width, height;
    std::uintptr_t parent_window;
};

using Rect = WindowInput::Rect;
struct Event {
    enum class Kind { Created, Closed, Failed, CaretChanged, CursorChanged };
    Kind kind;
    ViewId view{};
    Rect caret{};
    WindowInput::Cursor cursor{};
};

// Main-thread interface for a panel producer. No backend lifecycle or
// executable page configuration is exposed to the native presentation code.
class PanelContent : public InputSink {
   public:
    [[nodiscard]] virtual ViewId open(const PanelSpec& panel) = 0;
    virtual void close(ViewId view) = 0;
    virtual bool set_geometry(ViewId view, Geometry geometry) = 0;
    virtual bool set_visible(ViewId view, bool visible) = 0;

    // Arm a one-shot signal before waiting. The callback may run on any thread.
    virtual std::chrono::milliseconds prepare_wait(std::chrono::milliseconds limit,
                                                   std::function<void()> notify) = 0;
    // Poll after every input batch, including iterations without a presentation.
    virtual std::vector<Event> poll_events() = 0;
    [[nodiscard]] virtual ImageSource image_source(ViewId view) = 0;
    [[nodiscard]] virtual CpuFrameReader acquire_frame_reader(ViewId view) = 0;
};

}  // namespace Corona::Panels
