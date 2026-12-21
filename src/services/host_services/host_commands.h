#pragma once

#include <functional>

namespace Corona::Host {

/// Ask the host UI (when present) to show its main window. Without a registered
/// handler this is a no-op.
void request_show_window();

/// Install the handler the UI module uses to receive show-window requests.
/// An empty function removes the handler.
void set_show_window_handler(std::function<void()> handler);

}  // namespace Corona::Host
