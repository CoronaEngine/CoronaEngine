#include <CoronaEngineC.h>
#include <plugin_runtime.h>
#include <script_system.h>

namespace {

using Corona::Systems::ScriptSystem;

void* ABI_CALL create_script_system(void* userdata) {
    (void)userdata;
    return new ScriptSystem();
}

void ABI_CALL destroy_script_system(void* state) {
    delete static_cast<ScriptSystem*>(state);
}

abi_status ABI_CALL initialize_script_system(void* state) {
    auto* system = static_cast<ScriptSystem*>(state);
    return system != nullptr && system->initialize() ? ABI_OK : ABI_INTERNAL;
}

void ABI_CALL update_script_system(void* state) {
    static_cast<ScriptSystem*>(state)->update();
}

void ABI_CALL stop_script_system(void* state) {
    static_cast<ScriptSystem*>(state)->stop();
}

void ABI_CALL log_script_timeout(void* state) {
    static_cast<ScriptSystem*>(state)->log_stop_timeout();
}

void ABI_CALL shutdown_script_system(void* state) {
    static_cast<ScriptSystem*>(state)->shutdown();
}

abi_status ABI_CALL plugin_initialize(void* state, const plugin_host_api* host, void* plugin_token,
                                   const plugin_environment* environment) {
    (void)state;
    if (!Corona::Script::Python::Plugin::install_host_api(host, plugin_token, environment)) {
        return ABI_INTERNAL;
    }
    if (host == nullptr || host->register_system_provider == nullptr) {
        Corona::Script::Python::Plugin::uninstall_host_api();
        return ABI_INTERNAL;
    }

    system_provider provider{};
    provider.header.size = sizeof(system_provider);
    provider.header.version = ABI_VERSION;
    provider.bit = SYSTEM_SCRIPT;
    provider.name = "Script";
    provider.priority = 60;
    provider.target_fps = 60;
    provider.create = &create_script_system;
    provider.destroy = &destroy_script_system;
    provider.initialize = &initialize_script_system;
    provider.update = &update_script_system;
    provider.stop = &stop_script_system;
    provider.on_stop_timeout = &log_script_timeout;
    provider.shutdown = &shutdown_script_system;

    if (host->register_system_provider(plugin_token, &provider) != ABI_OK) {
        Corona::Script::Python::Plugin::uninstall_host_api();
        return ABI_INTERNAL;
    }
    return ABI_OK;
}

abi_status ABI_CALL plugin_shutdown(void* state, const plugin_host_api* host, void* plugin_token) {
    (void)state;
    (void)host;
    (void)plugin_token;
    Corona::Script::Python::Plugin::uninstall_host_api();
    return ABI_OK;
}

}  // namespace

extern "C" PLUGIN_EXPORT abi_status ABI_CALL plugin_entry(
    uint32_t host_abi_version, plugin_desc* out_plugin, uint32_t capacity) {
    if (host_abi_version != ABI_VERSION) {
        return ABI_UNSUPPORTED;
    }
    if (out_plugin == nullptr || capacity < sizeof(plugin_desc)) {
        return ABI_INVALID_ARGUMENT;
    }
    *out_plugin = {};
    out_plugin->header.size = sizeof(plugin_desc);
    out_plugin->header.version = ABI_VERSION;
    out_plugin->name = "python";
    out_plugin->version = "1.0";
    out_plugin->state = nullptr;
    out_plugin->initialize = &plugin_initialize;
    out_plugin->shutdown = &plugin_shutdown;
    return ABI_OK;
}
