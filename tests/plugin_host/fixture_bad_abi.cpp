#include <CoronaEngineC.h>

extern "C" PLUGIN_EXPORT abi_status ABI_CALL plugin_entry(
    uint32_t host_abi_version, plugin_desc* out_plugin, uint32_t capacity) {
    (void)host_abi_version;
    (void)out_plugin;
    (void)capacity;
    return ABI_UNSUPPORTED;
}
