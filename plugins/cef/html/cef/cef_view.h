#pragma once

#include "../html_service.h"
#include "popup_overlay.h"

#include <include/cef_browser.h>

namespace Corona::Html {

// Only touched on CEF's UI thread. The handler keeps this state alive until its
// last callback, independently of the native window or outstanding frame leases.
struct CefView {
    ViewId id;
    std::string url;
    bool transparent = false;
    std::vector<std::string> transparent_routes;
    int width = 800, height = 600;
    int screen_x = 0, screen_y = 0;
    float scale_x = 1, scale_y = 1;
    bool visible = true;
    Rect ime_caret{};
    bool composing = false;
    bool caret_dirty = false;
    WindowInput::Cursor cursor{};
    bool cursor_dirty = false;

    // An old paint can arrive after WasResized. Keep its actual extent.
    int paint_width = 0, paint_height = 0;
    std::vector<std::uint8_t> pixel_buffer;
    PopupOverlay popup;
    bool buffer_dirty = false;
};

// Internal entry points for the existing single-process JS bridge, CEF UI thread only.
std::vector<CefRefPtr<CefBrowser>> live_browsers();

}  // namespace Corona::Html
