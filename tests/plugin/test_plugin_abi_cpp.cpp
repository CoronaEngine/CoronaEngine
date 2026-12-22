#include <CoronaEngineC.h>

#include <type_traits>

static_assert(std::is_standard_layout_v<struct_header>);
static_assert(std::is_trivially_copyable_v<struct_header>);
static_assert(std::is_standard_layout_v<reflection_value>);
static_assert(std::is_trivially_copyable_v<reflection_value>);
static_assert(VALUE_NULL == 0 && VALUE_JSON == 5);

static_assert(std::is_same_v<plugin_entry_fn,
                             abi_status(ABI_CALL*)(uint32_t, plugin_desc*, uint32_t)>);
static_assert(std::is_same_v<decltype(plugin_host_api::get_reflection_api),
                             const reflection_api*(ABI_CALL*)(void*, uint32_t)>);

int main() {
    reflection_value value{};
    value.type = VALUE_JSON;
    value.text = "{}";
    value.text_size = 2;

    plugin_host_api host{};
    host.header.size = static_cast<uint32_t>(sizeof(host));
    host.header.version = ABI_VERSION;

    plugin_desc plugin{};
    plugin.header.size = static_cast<uint32_t>(sizeof(plugin));
    plugin.header.version = ABI_VERSION;

    return value.type == VALUE_JSON && host.header.size == sizeof(host) &&
                   plugin.header.version == ABI_VERSION
               ? 0
               : 1;
}
