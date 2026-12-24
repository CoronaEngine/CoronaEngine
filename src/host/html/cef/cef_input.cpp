#include "cef_input.h"

#include <algorithm>
#include <cstdint>
#include <string_view>

namespace Corona::Html {
namespace {

uint32_t event_flags(const Modifiers& m) {
    uint32_t flags = 0;
    if (m.shift) flags |= EVENTFLAG_SHIFT_DOWN;
    if (m.control) flags |= EVENTFLAG_CONTROL_DOWN;
    if (m.alt) flags |= EVENTFLAG_ALT_DOWN;
    if (m.command) flags |= EVENTFLAG_COMMAND_DOWN;
    if (m.caps_lock) flags |= EVENTFLAG_CAPS_LOCK_ON;
    if (m.num_lock) flags |= EVENTFLAG_NUM_LOCK_ON;
    if (m.left) flags |= EVENTFLAG_LEFT_MOUSE_BUTTON;
    if (m.right) flags |= EVENTFLAG_RIGHT_MOUSE_BUTTON;
    if (m.middle) flags |= EVENTFLAG_MIDDLE_MOUSE_BUTTON;
    return flags;
}

CefMouseEvent pointer(const Mouse& mouse) {
    CefMouseEvent result{};
    result.x = mouse.x;
    result.y = mouse.y;
    result.modifiers = event_flags(mouse.modifiers);
    return result;
}

CefBrowserHost::MouseButtonType mouse_button(MouseButton button) {
    switch (button) {
        case MouseButton::Right: return MBT_RIGHT;
        case MouseButton::Middle: return MBT_MIDDLE;
        default: return MBT_LEFT;
    }
}

// CEF selects UTF-16 units. Count a surrogate pair once for character-indexed
// events, including when the selected range itself contains a non-BMP glyph.
constexpr std::size_t utf16_prefix(std::u16string_view text, std::size_t count, bool utf16_offsets) {
    if (utf16_offsets) return std::min(text.size(), count);
    std::size_t offset = 0;
    while (count && offset < text.size()) {
        --count;
        const auto c = text[offset++];
        if (0xd800 <= c && c <= 0xdbff && offset < text.size() &&
            0xdc00 <= text[offset] && text[offset] <= 0xdfff) ++offset;
    }
    return offset;
}
static_assert(utf16_prefix(u"\U0001f600ab", 2, false) == 3);
static_assert(utf16_prefix(u"\U0001f600ab", 2, true) == 2);

struct Dispatch {
    CefRefPtr<CefBrowserHost> host;
    bool& composing;

    void operator()(Focus event) const {
        if (!event.focused && composing) {
            host->ImeCancelComposition();
            composing = false;
        }
        host->SetFocus(event.focused);
    }
    void operator()(CaptureLost) const { host->SendCaptureLostEvent(); }
    void operator()(const MouseMove& event) const {
        host->SendMouseMoveEvent(pointer(event.mouse), event.leave);
    }
    void operator()(const MouseClick& event) const {
        host->SendMouseClickEvent(pointer(event.mouse), mouse_button(event.button), event.released, event.count);
    }
    void operator()(const MouseWheel& event) const {
        host->SendMouseWheelEvent(pointer(event.mouse), event.dx, event.dy);
    }

    void operator()(const Key& key) const {
        CefKeyEvent event{};
        event.type = key.pressed ? KEYEVENT_RAWKEYDOWN : KEYEVENT_KEYUP;
        event.windows_key_code = key.virtual_key;
        event.native_key_code = key.native_code;
        event.character = event.unmodified_character = key.character;
        event.modifiers = event_flags(key.modifiers);
        if (key.repeat) event.modifiers |= EVENTFLAG_IS_REPEAT;
        event.is_system_key = key.modifiers.alt;
        host->SendKeyEvent(event);
        if (!key.pressed) return;

        // Printable characters arrive separately via Text. Enter and editing
        // shortcuts also need the character event used by the browser host.
        if (key.virtual_key == '\r') {
            event.character = event.unmodified_character = '\r';
        } else if (!key.modifiers.control || (key.virtual_key != 'A' && key.virtual_key != 'C' &&
                   key.virtual_key != 'V' && key.virtual_key != 'X' && key.virtual_key != 'Y' &&
                   key.virtual_key != 'Z')) {
            return;
        }
        event.type = KEYEVENT_CHAR;
        host->SendKeyEvent(event);
    }

    void operator()(const Text& text) const {
        if (text.utf8.empty() || text.utf8.find_first_of("\b\t\n\r") != std::string::npos) return;
        // A candidate can be ASCII. Replace the whole pre-edit in that case too.
        if (composing || std::any_of(text.utf8.begin(), text.utf8.end(), [](unsigned char c) { return c >= 128; })) {
            host->ImeCommitText(CefString(text.utf8), CefRange::InvalidRange(), 0);
            composing = false;
            return;
        }
        for (unsigned char c : text.utf8) {
            if (c < 32 || c == 127) continue;
            CefKeyEvent event{};
            event.type = KEYEVENT_CHAR;
            event.windows_key_code = event.native_key_code = c;
            event.character = event.unmodified_character = c;
            host->SendKeyEvent(event);
        }
    }

    void operator()(const Composition& composition) const {
        composing = !composition.utf8.empty();
        if (!composing) {
            host->ImeCancelComposition();
            return;
        }
        const CefString text(composition.utf8);
        const std::u16string_view units(text.c_str(), text.length());
        const auto start = composition.start < 0 ? units.size()
            : utf16_prefix(units, composition.start, composition.utf16_offsets);
        const auto length = utf16_prefix(units.substr(start), std::max(0, composition.length), composition.utf16_offsets);
        host->ImeSetComposition(text, {}, CefRange::InvalidRange(),
                                CefRange(static_cast<uint32_t>(start), static_cast<uint32_t>(start + length)));
    }
};

}  // namespace

void dispatch_input(CefRefPtr<CefBrowser> browser, const Input& input, bool& composing) {
    if (!browser) return;
    if (auto host = browser->GetHost()) std::visit(Dispatch{host, composing}, input);
}

}  // namespace Corona::Html
