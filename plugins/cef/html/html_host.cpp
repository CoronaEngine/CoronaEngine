#include <html/html_host.h>

#include <html/cef/cef_runtime.h>
#include <cstdio>
#include <cstdlib>
#if defined(__APPLE__)
#include <wrapper/cef_library_loader.h>
#endif

namespace Corona::Html {

std::optional<int> prepare_browser_for_host(int argc, char* argv[]) {
    if (is_cef_child_process(argc, argv)) {
        std::fprintf(stderr, "CEF helper process arguments are disabled in this application.\n");
        return EXIT_FAILURE;
    }
#if defined(__APPLE__)
    static CefScopedLibraryLoader cef_library_loader;
    if (!cef_library_loader.LoadInMain()) {
        std::fprintf(stderr, "Failed to load the CEF framework.\n");
        return EXIT_FAILURE;
    }
#endif
    prepare_cef_process(argc, argv);
    return std::nullopt;
}

}  // namespace Corona::Html
