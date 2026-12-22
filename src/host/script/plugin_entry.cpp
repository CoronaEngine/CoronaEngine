#include <CoronaEngineC.h>
#include <host/script/plugin_runtime.h>
#include <host/script/script_system.h>

namespace {

using Corona::Systems::ScriptSystem;

void* CP_CALL create_script_system(void* userdata) {
    (void)userdata;
    return new ScriptSystem();
}

void CP_CALL destroy_script_system(void* state) {
    delete static_cast<ScriptSystem*>(state);
}

cp_status CP_CALL initialize_script_system(void* state) {
    auto* system = static_cast<ScriptSystem*>(state);
    return system != nullptr && system->initialize() ? CP_OK : CP_INTERNAL;
}

void CP_CALL update_script_system(void* state) {
    static_cast<ScriptSystem*>(state)->update();
}

void CP_CALL stop_script_system(void* state) {
    static_cast<ScriptSystem*>(state)->stop();
}

void CP_CALL shutdown_script_system(void* state) {
    static_cast<ScriptSystem*>(state)->shutdown();
}

cp_status CP_CALL plugin_initialize(void* state, const cp_host_api* host, void* plugin_token,
                                   const cp_plugin_environment* environment) {
    (void)state;
    if (!Corona::Script::Python::Plugin::install_host_api(host, plugin_token, environment)) {
        return CP_INTERNAL;
    }
    if (host == nullptr || host->register_system_provider == nullptr) {
        Corona::Script::Python::Plugin::uninstall_host_api();
        return CP_INTERNAL;
    }

    cp_system_provider provider{};
    provider.header.size = sizeof(cp_system_provider);
    provider.header.version = CP_ABI_VERSION;
    provider.bit = CP_SYSTEM_SCRIPT;
    provider.name = "Script";
    provider.priority = 60;
    provider.target_fps = 60;
    provider.create = &create_script_system;
    provider.destroy = &destroy_script_system;
    provider.initialize = &initialize_script_system;
    provider.update = &update_script_system;
    provider.stop = &stop_script_system;
    provider.shutdown = &shutdown_script_system;

    if (host->register_system_provider(plugin_token, &provider) != CP_OK) {
        Corona::Script::Python::Plugin::uninstall_host_api();
        return CP_INTERNAL;
    }
    return CP_OK;
}

cp_status CP_CALL plugin_shutdown(void* state, const cp_host_api* host, void* plugin_token) {
    (void)state;
    (void)host;
    (void)plugin_token;
    Corona::Script::Python::Plugin::uninstall_host_api();
    return CP_OK;
}

}  // namespace

extern "C" CP_PLUGIN_EXPORT cp_status CP_CALL cp_plugin_entry(
    uint32_t host_abi_version, cp_plugin* out_plugin) {
    if (out_plugin == nullptr || host_abi_version != CP_ABI_VERSION) {
        return CP_UNSUPPORTED;
    }
    *out_plugin = {};
    out_plugin->header.size = sizeof(cp_plugin);
    out_plugin->header.version = CP_ABI_VERSION;
    out_plugin->name = "python";
    out_plugin->version = "1.0";
    out_plugin->state = nullptr;
    out_plugin->initialize = &plugin_initialize;
    out_plugin->shutdown = &plugin_shutdown;
    return CP_OK;
}
