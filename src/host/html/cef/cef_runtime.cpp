#include <host/html/cef/cef_runtime.h>

#include <atomic>
#include <string_view>

#include "cef_process.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace Corona::Html {

namespace {

std::atomic_bool process_prepared{false};

// POSIX builds cannot recover main()'s arguments later, so the startup entry point
// keeps them for the browser-process initialization that follows.
int cef_argument_count = 0;
char** cef_argument_values = nullptr;

}  // namespace

bool is_cef_child_process(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (!argv[i]) continue;
        const std::string_view arg(argv[i]);
        if (arg == "--type" || arg.starts_with("--type=") || arg == "-type" || arg.starts_with("-type="))
            return true;
#ifdef _WIN32
        if (arg == "/type" || arg.starts_with("/type=")) return true;
#endif
    }
    return false;
}

void prepare_cef_process(int argc, char* argv[]) {
    cef_argument_count = argc;
    cef_argument_values = argv;
    process_prepared.store(true, std::memory_order_release);
}

CefMainArgs cef_main_args() {
#ifdef _WIN32
    return CefMainArgs(GetModuleHandleW(nullptr));
#else
    return CefMainArgs(cef_argument_count, cef_argument_values);
#endif
}

bool was_cef_process_prepared() {
    return process_prepared.load(std::memory_order_acquire);
}

}  // namespace Corona::Html
