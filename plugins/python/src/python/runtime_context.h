#pragma once

#include <plugin_runtime.h>
#include <python/python_runtime_coordinator.h>
#include <bindings/script_context.h>

#include <tuple>

namespace Corona::Script::Python {

struct PluginSession {
    static constexpr std::string_view provider = "python";
    static const plugin_host_api* host_api() { return Plugin::host_api(); }
    static void* plugin_token() { return Plugin::plugin_token(); }
};

struct RuntimeLifecycle {
    bool (*should_stop)() = +[] {
        const auto* coordinator = active_python_runtime_coordinator();
        return coordinator && coordinator->stop_requested();
    };

    void (*python_runtime_phase)(const std::string&) = +[](const std::string& phase) {
        if (auto* coordinator = active_python_runtime_coordinator())
            coordinator->set_execution_phase(phase);
    };
};

inline auto runtime_context() {
    return std::tuple{Abi::ScriptContext<PluginSession>{}, RuntimeLifecycle{}};
}

}  // namespace Corona::Script::Python
