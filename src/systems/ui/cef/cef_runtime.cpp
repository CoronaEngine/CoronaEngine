#include <corona/systems/ui/cef_runtime.h>

#include <atomic>

#include "cef_process.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace Corona::Systems::UI {

namespace {

std::atomic_bool process_dispatch_completed{false};

// POSIX builds cannot recover main()'s arguments later, so the dispatch entry point
// keeps them for the browser-process initialization that follows.
int cef_argument_count = 0;
char** cef_argument_values = nullptr;

}  // namespace

void remember_cef_command_line(int argc, char* argv[]) {
    cef_argument_count = argc;
    cef_argument_values = argv;
}

CefMainArgs cef_main_args() {
#ifdef _WIN32
    return CefMainArgs(GetModuleHandleW(nullptr));
#else
    return CefMainArgs(cef_argument_count, cef_argument_values);
#endif
}

std::optional<int> execute_cef_subprocess_if_needed(int argc, char* argv[]) {
    remember_cef_command_line(argc, argv);
    CefMainArgs main_args = cef_main_args();

    const int exit_code = CefExecuteProcess(main_args, create_cef_app(), nullptr);
    if (exit_code >= 0) {
        return exit_code;
    }

    process_dispatch_completed.store(true, std::memory_order_release);
    return std::nullopt;
}

bool was_cef_process_dispatch_completed() {
    return process_dispatch_completed.load(std::memory_order_acquire);
}

}  // namespace Corona::Systems::UI
