#pragma once

#include <systems/common/cpu_ui_frame.h>

#include <cstdint>
#include <string>
#include <variant>

namespace Corona::Panels {

using ViewId = UiViewId;

// Value payloads only. No borrowed text, device handles or provider-specific flags.
struct Modifiers {
    bool shift = false;
    bool control = false;
    bool alt = false;
    bool command = false;
    bool caps_lock = false;
    bool num_lock = false;
    bool left = false;
    bool right = false;
    bool middle = false;
    bool operator==(const Modifiers&) const = default;
};

struct Focus { bool focused; };
struct CaptureLost {};

// Pointer coordinates are in view-local logical pixels, including during a drag.
struct Mouse {
    int x;
    int y;
    Modifiers modifiers;
};
enum class MouseButton { Left, Right, Middle };
struct MouseMove { Mouse mouse; bool leave = false; };
struct MouseClick { Mouse mouse; MouseButton button; bool released; int count; };
struct MouseWheel { Mouse mouse; int dx; int dy; };

struct Key {
    int virtual_key;  // Windows virtual key convention on all platforms.
    int native_code;
    char16_t character;
    Modifiers modifiers;
    bool pressed;
    bool repeat = false;
};

struct Text { std::string utf8; };
struct Composition {
    std::string utf8;  // Empty cancels pre-edit.
    // Unicode code points by default. A negative start places the cursor at
    // the end and a negative length selects nothing. Native IMEs reporting
    // UTF-16 code units can opt out of a second conversion.
    int start;
    int length;
    bool utf16_offsets = false;
};

using Input = std::variant<Focus, CaptureLost, MouseMove, MouseClick, MouseWheel, Key, Text, Composition>;

// Only input is exposed to the router. A rejected gesture can be cancelled
// with CaptureLost and Focus{false}, even under queue pressure.
class InputSink {
   public:
    virtual ~InputSink() = default;
    virtual bool post_input(ViewId view, Input input) = 0;
};

}  // namespace Corona::Panels
