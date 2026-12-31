#include <concurrency/dispatch.h>
#include <host/ui/ui_host.h>

#include <core/engine.h>
#include <core/engine_extensions.h>
#include <host/ui/ui_commands.h>
#include <host/ui/window_system.h>
#include <services/host_services/host_commands.h>

#include <memory>
#include <utility>

namespace Corona::Systems::UI {

bool register_engine_module() {
    auto ui = std::make_shared<WindowSystem>();
    PresentationPump pump;
    pump.update = [ui] { ui->update(); };
    pump.is_running = [ui] { return ui->is_running(); };
    pump.stop = [ui] { ui->stop(); };

    EngineSystemProvider provider;
    provider.bit = kEngineSystemUi;
    provider.name = "UI";
    provider.create = [ui]() -> std::shared_ptr<Kernel::ISystem> { return ui; };
    provider.pump = std::move(pump);
    Corona::Host::set_show_window_handler([] {
        (void)Corona::Dispatch::post(Corona::UiCommandChannel::instance().commands(), Corona::UiShowWindowCommand{});
    });
    return register_engine_system_provider(std::move(provider));
}

}  // namespace Corona::Systems::UI
