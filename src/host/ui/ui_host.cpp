#include <host/ui/ui_host.h>

#include <core/engine.h>
#include <core/engine_extensions.h>
#include <host/ui/cef/dynamic_bridge.h>
#include <host/ui/ui_commands.h>
#include <host/ui/ui_system.h>
#include <services/host_services/host_commands.h>

#include <memory>
#include <utility>

namespace Corona::Systems::UI {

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
