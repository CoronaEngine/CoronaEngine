#include <CoronaEngineC.h>

#include <cstddef>
#include <type_traits>

static_assert(std::is_standard_layout_v<struct_header>);
static_assert(std::is_trivially_copyable_v<struct_header>);
static_assert(std::is_standard_layout_v<reflection_value>);
static_assert(std::is_trivially_copyable_v<reflection_value>);
// The SDK targets 64-bit consumers. Keep descriptor strides in sync with FFI clients.
static_assert(sizeof(plugin_host_api) == 128 && offsetof(plugin_host_api, input_drain) == 32 &&
              offsetof(plugin_host_api, get_input_stats) == 88 &&
              offsetof(plugin_host_api, register_service) == 96 &&
              offsetof(plugin_host_api, get_service) == 104 &&
              offsetof(plugin_host_api, plugin_version) == 112 &&
              offsetof(plugin_host_api, report_failure) == 120);
static_assert(offsetof(system_provider, on_stop_timeout) ==
              offsetof(system_provider, pump_stop) + sizeof(system_provider::pump_stop));
static_assert(sizeof(engine_api) == 88 && offsetof(engine_api, reflection) == 8 &&
              offsetof(engine_api, request_exit) == 72 && offsetof(engine_api, should_exit) == 80);
static_assert(sizeof(reflection_api) == 56 && offsetof(reflection_api, read_consistent) == 48 &&
              offsetof(reflection_api, acquire_snapshot) == 8);
static_assert(sizeof(reflection_snapshot) == 32);
static_assert(sizeof(reflection_value) == 80 && offsetof(reflection_value, handle) == 48);
static_assert(sizeof(reflection_result) == 88 && offsetof(reflection_result, error) == 80);
static_assert(sizeof(reflection_function) == 112 && offsetof(reflection_function, invoke) == 104);
static_assert(sizeof(reflection_member) == 80 && offsetof(reflection_member, get) == 64);
static_assert(sizeof(reflection_type) == 128);
static_assert(VALUE_NULL == 0 && VALUE_LIST == 5);

static_assert(std::is_same_v<plugin_entry_fn,
                             abi_status(ABI_CALL*)(uint32_t, plugin_desc*, uint32_t)>);
static_assert(std::is_same_v<decltype(plugin_host_api::get_reflection_api),
                             const reflection_api*(ABI_CALL*)(void*, uint32_t)>);

int main() {
    reflection_value value{};
    value.type = VALUE_MAP;


    plugin_host_api host{};
    host.header.size = static_cast<uint32_t>(sizeof(host));
    host.header.version = ABI_VERSION;

    plugin_desc plugin{};
    plugin.header.size = static_cast<uint32_t>(sizeof(plugin));
    plugin.header.version = ABI_VERSION;

    return value.type == VALUE_MAP && host.header.size == sizeof(host) &&
                   plugin.header.version == ABI_VERSION
               ? 0
               : 1;
}
