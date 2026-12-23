#include <CoronaEngineC.h>

#include <stddef.h>
#include <stdint.h>

_Static_assert(ABI_VERSION == 5u, "plugin ABI version");
_Static_assert(offsetof(engine_api, header) == 0, "engine table header");
_Static_assert(offsetof(reflection_function, invoke) > 0, "callable descriptor");
_Static_assert(STRUCT_VERSION == 1u, "plugin struct version");
_Static_assert(LOG_LEVEL_TRACE == 0 && LOG_LEVEL_DEBUG == 1 && LOG_LEVEL_INFO == 2 &&
                   LOG_LEVEL_WARNING == 3 && LOG_LEVEL_ERROR == 4 && LOG_LEVEL_CRITICAL == 5,
               "plugin log levels");
_Static_assert(offsetof(struct_header, size) == 0, "struct_header starts with size");
_Static_assert(offsetof(plugin_desc, header) == 0, "plugin_desc starts with header");
_Static_assert(offsetof(plugin_host_api, header) == 0, "plugin_host_api starts with header");
_Static_assert(offsetof(system_provider, header) == 0,
               "system_provider starts with header");
_Static_assert(offsetof(system_provider, bit) == sizeof(struct_header),
               "system_provider bit follows header");
_Static_assert(SYSTEM_SCRIPT == (1u << 5), "phase-1 system provider bit");

static void* ABI_CALL make_state(void* userdata) {
    return userdata;
}

static void ABI_CALL destroy_state(void* state) {
    (void)state;
}

static abi_status ABI_CALL initialize_state(void* state) {
    (void)state;
    return ABI_OK;
}

static void ABI_CALL noop_state(void* state) {
    (void)state;
}

static abi_status ABI_CALL plugin_initialize(void* state, const plugin_host_api* host,
                                          void* plugin_token,
                                          const plugin_environment* environment) {
    (void)host;
    (void)plugin_token;
    (void)environment;
    (void)state;
    return ABI_OK;
}

static abi_status ABI_CALL plugin_shutdown(void* state, const plugin_host_api* host,
                                         void* plugin_token) {
    (void)host;
    (void)plugin_token;
    (void)state;
    return ABI_OK;
}

_Static_assert(offsetof(reflection_api, header) == 0, "reflection ABI header");
_Static_assert(VALUE_NULL != VALUE_MISSING && VALUE_NULL != VALUE_VOID, "distinct null, omitted and void");

int main(void) {
    reflection_value value_map = {0};
    reflection_value key = {0}, item = {0};
    key.type = VALUE_STRING;
    key.text = "list";
    key.text_size = 4;
    item.type = VALUE_LIST;
    value_map.type = VALUE_MAP;
    value_map.keys = &key;
    value_map.items = &item;
    value_map.count = 1;
    if (value_map.items[0].type != VALUE_LIST) return 1;
    plugin_host_api host = {0};
    host.header.size = (uint32_t)sizeof(host);
    host.header.version = ABI_VERSION;

    system_provider provider = {0};
    provider.header.size = (uint32_t)sizeof(provider);
    provider.header.version = ABI_VERSION;
    provider.bit = 1u;
    provider.name = "test";
    provider.create = make_state;
    provider.destroy = destroy_state;
    provider.initialize = initialize_state;
    provider.update = noop_state;
    provider.stop = noop_state;
    provider.shutdown = noop_state;

    plugin_desc plugin = {0};
    plugin.header.size = (uint32_t)sizeof(plugin);
    plugin.header.version = ABI_VERSION;
    plugin.name = "test";
    plugin.version = "1";
    plugin.initialize = plugin_initialize;
    plugin.shutdown = plugin_shutdown;

    reflection_value value = {0};
    value.type = VALUE_BOOL;
    value.scalar.boolean = 1;

    plugin_entry_fn entry = 0;
    (void)entry;

    return host.header.version == ABI_VERSION && plugin.header.size > 0 &&
                   provider.create != 0 && value.type == VALUE_BOOL
               ? 0
               : 1;
}
