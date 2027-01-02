#pragma once

#include "../services/script.h"

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace Corona::Abi {

// Private to the embedding runtime. Resolve borrowed services on each call so
// a module refresh or a new session cannot retain another plugin's token.
template<class Session>
struct ScriptContext {
    using Command = std::optional<std::pair<std::string, std::string>>;

    Command (*script_command)() = +[]() -> Command {
        const auto* request = command();
        if (!request) return std::nullopt;
        return std::pair<std::string, std::string>{request->file ? request->file : "",
                                                   request->expression ? request->expression : ""};
    };

    void (*script_succeeded)() = +[] {
        if (const auto* request = command(); request && request->succeeded)
            request->succeeded(request->user);
    };

    void (*publish_ui_rpc_endpoint)(const std::string&) = +[](const std::string& address) {
        const auto* rpc = service<corona_ui_rpc_api>(CORONA_UI_RPC_SERVICE);
        if (!rpc) return;  // Standalone embedding without a presentation host.
        if (!rpc->publish || rpc->publish(address.c_str()) != ABI_OK)
            throw std::runtime_error("Failed to publish UI RPC endpoint");
    };

private:
    template<class Table>
    static const Table* service(const char* name) {
        const auto* host = Session::host_api();
        if (!host || host->header.size < offsetof(plugin_host_api, plugin_version) || !host->get_service)
            return nullptr;
        return static_cast<const Table*>(host->get_service(Session::plugin_token(), name, 1, sizeof(Table)));
    }

    static const corona_script_command* command() {
        const auto* request = service<corona_script_command>(CORONA_SCRIPT_COMMAND_SERVICE);
        if (!request || !request->provider || Session::provider != request->provider) return nullptr;
        return request;
    }
};

}  // namespace Corona::Abi
