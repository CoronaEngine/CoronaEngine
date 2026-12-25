#pragma once

#include <systems/common/cpu_ui_frame.h>

#include <systems/common/window/input.h>

namespace Corona::Panels {

using ViewId = UiViewId;
using WindowInput::Modifiers;
using WindowInput::Focus;
using WindowInput::CaptureLost;
using WindowInput::Mouse;
using WindowInput::MouseButton;
using WindowInput::MouseMove;
using WindowInput::MouseClick;
using WindowInput::MouseWheel;
using WindowInput::Key;
using WindowInput::Text;
using WindowInput::Composition;
using WindowInput::Input;

// Only input is exposed to the router. A rejected gesture can be cancelled
// with CaptureLost and Focus{false}, even under queue pressure.
class InputSink {
   public:
    virtual ~InputSink() = default;
    virtual bool post_input(ViewId view, Input input) = 0;
};

}  // namespace Corona::Panels
