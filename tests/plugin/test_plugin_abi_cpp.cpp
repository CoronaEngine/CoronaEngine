#include <CoronaEngineC.h>

#include <type_traits>

static_assert(std::is_standard_layout_v<cp_header>);
static_assert(std::is_trivially_copyable_v<cp_header>);
static_assert(std::is_standard_layout_v<cp_value>);
static_assert(std::is_trivially_copyable_v<cp_value>);
static_assert(CP_VALUE_NULL == 0 && CP_VALUE_JSON == 5);

int main() {
    cp_value value{};
    value.type = CP_VALUE_JSON;
    value.text = "{}";
    value.text_size = 2;

    cp_host_api host{};
    host.header.size = static_cast<uint32_t>(sizeof(host));
    host.header.version = CP_ABI_VERSION;

    cp_plugin plugin{};
    plugin.header.size = static_cast<uint32_t>(sizeof(plugin));
    plugin.header.version = CP_ABI_VERSION;

    return value.type == CP_VALUE_JSON && host.header.size == sizeof(host) &&
                   plugin.header.version == CP_ABI_VERSION
               ? 0
               : 1;
}
