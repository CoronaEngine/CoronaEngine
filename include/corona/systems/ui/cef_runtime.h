#pragma once

#include <optional>

namespace Corona::Systems::UI {

/**
 * True when this process was launched by Chromium as one of its child processes,
 * i.e. the command line carries a `--type=` switch.
 */
[[nodiscard]] bool is_cef_child_process(int argc, char* argv[]);

/**
 * Dispatch the current process to CEF when launched with a CEF process type.
 * Call this once at the very beginning of main(), before any engine subsystem.
 */
[[nodiscard]] std::optional<int> execute_cef_subprocess_if_needed(
    int argc,
    char* argv[]);

}  // namespace Corona::Systems::UI
