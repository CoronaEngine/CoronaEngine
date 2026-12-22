#include <CoronaEngineC.h>

#include <stddef.h>
#include <stdint.h>

_Static_assert(CP_ABI_VERSION == 1u, "plugin ABI version");
_Static_assert(CP_STRUCT_VERSION == 1u, "plugin struct version");
_Static_assert(CP_LOG_TRACE == 0 && CP_LOG_DEBUG == 1 && CP_LOG_INFO == 2 &&
                   CP_LOG_WARNING == 3 && CP_LOG_ERROR == 4 && CP_LOG_CRITICAL == 5,
               "plugin log levels");
_Static_assert(offsetof(cp_header, size) == 0, "cp_header starts with size");
_Static_assert(offsetof(cp_plugin, header) == 0, "cp_plugin starts with header");
_Static_assert(offsetof(cp_host_api, header) == 0, "cp_host_api starts with header");
_Static_assert(offsetof(cp_system_provider, header) == 0,
               "cp_system_provider starts with header");
_Static_assert(offsetof(cp_system_provider, bit) == sizeof(cp_header),
               "cp_system_provider bit follows header");
_Static_assert(CP_SYSTEM_SCRIPT == (1u << 5), "phase-1 system provider bit");

static void* CP_CALL make_state(void* userdata) {
    return userdata;
}

static void CP_CALL destroy_state(void* state) {
    (void)state;
}

static cp_status CP_CALL initialize_state(void* state) {
    (void)state;
    return CP_OK;
}

static void CP_CALL noop_state(void* state) {
    (void)state;
}

static cp_status CP_CALL plugin_initialize(void* state, const cp_host_api* host,
                                          void* plugin_token,
                                          const cp_plugin_environment* environment) {
    (void)host;
    (void)plugin_token;
    (void)environment;
    (void)state;
    return CP_OK;
}

static cp_status CP_CALL plugin_shutdown(void* state, const cp_host_api* host,
                                         void* plugin_token) {
    (void)host;
    (void)plugin_token;
    (void)state;
    return CP_OK;
}

int main(void) {
    cp_host_api host = {0};
    host.header.size = (uint32_t)sizeof(host);
    host.header.version = CP_ABI_VERSION;

    cp_system_provider provider = {0};
    provider.header.size = (uint32_t)sizeof(provider);
    provider.header.version = CP_ABI_VERSION;
    provider.bit = 1u;
    provider.name = "test";
    provider.create = make_state;
    provider.destroy = destroy_state;
    provider.initialize = initialize_state;
    provider.update = noop_state;
    provider.stop = noop_state;
    provider.shutdown = noop_state;

    cp_plugin plugin = {0};
    plugin.header.size = (uint32_t)sizeof(plugin);
    plugin.header.version = CP_ABI_VERSION;
    plugin.name = "test";
    plugin.version = "1";
    plugin.initialize = plugin_initialize;
    plugin.shutdown = plugin_shutdown;

    cp_value value = {0};
    value.type = CP_VALUE_BOOL;
    value.scalar.boolean = 1;

    cp_plugin_entry_fn entry = 0;
    (void)entry;

    return host.header.version == CP_ABI_VERSION && plugin.header.size > 0 &&
                   provider.create != 0 && value.type == CP_VALUE_BOOL
               ? 0
               : 1;
}
