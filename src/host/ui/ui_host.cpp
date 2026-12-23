#include <host/ui/ui_host.h>

#include <core/engine.h>
#include <core/engine_extensions.h>
#include <host/ui/cef/cef_runtime.h>
#include <host/ui/cef/dynamic_bridge.h>
#include <host/ui/ui_commands.h>
#include <host/ui/ui_system.h>
#include <services/host_services/host_commands.h>
#if defined(__APPLE__)
#include <wrapper/cef_library_loader.h>
#endif

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <utility>

namespace Corona::Systems::UI {

std::optional<int> initialize_cef_for_process(int argc, char* argv[]) {
#if defined(__APPLE__)
    // The macOS CEF distribution resolves every C API entry point through the
    // framework it loads at run time (libcef_dll_dylib.cc trampolines). Load it
    // before the first CEF call -- the dispatch below and the settings built in
    // the UI system both go through those trampolines. The function-local static
    // keeps the loader alive for the process lifetime.
    static CefScopedLibraryLoader cef_library_loader;
    const bool cef_child = is_cef_child_process(argc, argv);
    if (!(cef_child ? cef_library_loader.LoadInHelper() : cef_library_loader.LoadInMain())) {
        std::fprintf(stderr, "Failed to load the CEF framework.\n");
        return EXIT_FAILURE;
    }
#endif
    return execute_cef_subprocess_if_needed(argc, argv);
}

bool register_engine_module() {
    auto ui = std::make_shared<UiSystem>();
    PresentationPump pump;
    pump.update = [ui] { ui->update(); };
    pump.is_running = [ui] { return ui->is_ui_running(); };
    pump.stop = [ui] { ui->stop(); };

    EngineSystemProvider provider;
    provider.bit = kEngineSystemUi;
    provider.name = "UI";
    provider.create = [ui]() -> std::shared_ptr<Kernel::ISystem> { return ui; };
    provider.pump = std::move(pump);
    Corona::Host::set_show_window_handler([] {
        Corona::UiCommandChannel::instance().commands().push(Corona::UiShowWindowCommand{});
    });
    install_dynamic_event_sink();
    return register_engine_system_provider(std::move(provider));
}

}  // namespace Corona::Systems::UI
