#include <CoronaEngineC.h>

extern "C" CP_PLUGIN_EXPORT cp_status CP_CALL cp_plugin_entry(
    uint32_t host_abi_version, cp_plugin* out_plugin) {
    (void)host_abi_version;
    (void)out_plugin;
    return CP_UNSUPPORTED;
}
