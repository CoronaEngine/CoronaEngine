#include <core/engine.h>
#include <core/engine_extensions.h>
#include <horizon/core/logging.h>
#include <systems/display/display_system.h>
#include <systems/network/network_system.h>

namespace Corona {

// Keep all references to host-only factories in this archive member. The
// shared scene SDK uses EngineRuntime(SceneOnly{}) and never pulls it in.
EngineRuntime::EngineRuntime() : EngineRuntime(SceneOnly{}) {
    static const HostAssembly host{
        []() -> std::shared_ptr<Kernel::ISystem> { return std::make_shared<Systems::DisplaySystem>(); },
        &EngineRuntime::register_host_systems,
        &set_engine_system_registration_open,
    };
    host_ = &host;
}

bool EngineRuntime::register_host_systems(std::uint32_t systems) {
    auto* sys_mgr = kernel_->system_manager();
    if ((systems & kEngineSystemScript) != 0) {
        PresentationPump ignored_pump;
        auto script_system = create_engine_system(kEngineSystemScript, &ignored_pump);
        if (!script_system) {
            CFW_LOG_CRITICAL(
                "[Engine] Script system was requested but no script host module is registered");
            return false;
        }
        sys_mgr->register_system(script_system);
    }

    if ((systems & kEngineSystemNetwork) != 0) {
        // Network System (ENet LAN collaborative editing)
        sys_mgr->register_system(std::make_shared<Systems::NetworkSystem>());
    }

    // Presentation owns its event loop outside the scene DAG. Only UI supplies the presentation pump.
    if ((systems & kEngineSystemPresentation) != 0) {
        presentation_system_ = create_engine_system(kEngineSystemPresentation, nullptr);
        if (!presentation_system_) {
            CFW_LOG_CRITICAL(
                "[Engine] presentation system was requested but no presentation host module is registered");
            return false;
        }
        sys_mgr->register_system(presentation_system_);
    }

    if ((systems & kEngineSystemUi) != 0) {
        auto ui_system = create_engine_system(kEngineSystemUi, &presentation_pump_);
        if (!ui_system) {
            CFW_LOG_CRITICAL(
                "[Engine] UI system was requested but no UI host module is registered");
            return false;
        }
        sys_mgr->register_system(ui_system);
    }

    if ((systems & kEngineSystemExtension) != 0) {
        for (const auto& provider : engine_extension_providers()) {
            if (sys_mgr->get_system(provider.name)) {
                CFW_LOG_ERROR("[Engine] Duplicate system name: {}", provider.name);
                return false;
            }
            auto system = provider.create();
            if (!system || system->get_name() != provider.name) {
                CFW_LOG_ERROR("[Engine] Invalid extension system: {}", provider.name);
                return false;
            }
            sys_mgr->register_system(std::move(system));
        }
    }

    CFW_LOG_NOTICE("All core systems registered successfully");

    return true;
}

}  // namespace Corona
