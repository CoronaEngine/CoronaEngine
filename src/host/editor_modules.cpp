#include <host/host_dynamic.h>
#include <host/host_modules.h>

#include <CoronaEngine.h>
#include <horizon/core/logging.h>
#include <host/editor_bridge/editor_host.h>
#include <host/scene_bridge/scene_bridge.h>
#if CORONA_ENABLE_CEF
#include <host/ui/ui_host.h>
#endif
#if CORONA_ENABLE_PYTHON
#include <host/script/script_host.h>
#endif

#include <optional>

namespace Corona::Host {

std::optional<int> bootstrap_process(int argc, char* argv[]) {
#if CORONA_ENABLE_CEF
    return Corona::Systems::UI::initialize_cef_for_process(argc, argv);
#else
    (void)argc;
    (void)argv;
    return std::nullopt;
#endif
}

void register_modules() {
    register_host_dynamic_functions();
    Corona::Sdk::Bridge::register_scene_bridge();
    Corona::Host::Editor::register_editor_bridge();
#if CORONA_ENABLE_CEF
    if (!Corona::Systems::UI::register_engine_module()) {
        CFW_LOG_ERROR("[Main] Failed to register the UI host module");
    }
#endif
#if CORONA_ENABLE_PYTHON
    if (!Corona::Script::Python::register_engine_module()) {
        CFW_LOG_ERROR("[Main] Failed to register the script host module");
    }
#endif
}

std::uint32_t engine_system_mask() {
    std::uint32_t systems = Corona::Sdk::kSystemGeometry | Corona::Sdk::kSystemMechanics |
                            Corona::Sdk::kSystemAcoustics | Corona::Sdk::kSystemOptics |
                            Corona::Sdk::kSystemDisplay | Corona::Sdk::kSystemNetwork;
#if CORONA_ENABLE_CEF
    systems |= Corona::Sdk::kSystemUi;
#endif
#if CORONA_ENABLE_PYTHON
    systems |= Corona::Sdk::kSystemScript;
#endif
    return systems;
}

}  // namespace Corona::Host
