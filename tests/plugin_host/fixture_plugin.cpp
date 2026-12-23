#include <abi/data.h>
#include <CoronaEngineC.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

std::filesystem::path g_log_path;
bool g_fail_init = false;
bool g_fail_shutdown = false;
int g_provider_state = 0;

extern "C" void* ABI_CALL fixture_provider_create(void* userdata) {
    (void)userdata;
    return &g_provider_state;
}

extern "C" void ABI_CALL fixture_provider_destroy(void* state) {
    (void)state;
}

extern "C" abi_status ABI_CALL fixture_provider_initialize(void* state) {
    (void)state;
    return ABI_OK;
}

extern "C" void ABI_CALL fixture_provider_update(void* state) {
    (void)state;
}

extern "C" void ABI_CALL fixture_provider_stop(void* state) {
    (void)state;
}

extern "C" void ABI_CALL fixture_provider_shutdown(void* state) {
    (void)state;
}

void append_event(const char* event) {
    if (g_log_path.empty()) {
        return;
    }
    std::ofstream output(g_log_path, std::ios::app);
    output << event << '\n';
}

}  // namespace

extern "C" abi_status ABI_CALL test_plugin_initialize(
    void* state, const plugin_host_api* host, void* plugin_token,
    const plugin_environment* environment) {
    (void)state;
    bool register_provider = false;
    if (environment != nullptr && environment->config != nullptr) {
        try {
            const auto options = Corona::Abi::read(*environment->config);
            g_log_path = options.value("log", std::string{});
            g_fail_init = options.value("fail_init", false);
            g_fail_shutdown = options.value("fail_shutdown", false);
            register_provider = options.value("register_provider", false);
        } catch (const std::exception&) {
            return ABI_INTERNAL;
        }
    }
    append_event("init");
    if (g_fail_init) {
        return ABI_INTERNAL;
    }
    if (register_provider) {
        if (host == nullptr || plugin_token == nullptr || host->register_system_provider == nullptr) {
            return ABI_INTERNAL;
        }
        system_provider provider{};
        provider.header.size = sizeof(system_provider);
        provider.header.version = ABI_VERSION;
        provider.bit = SYSTEM_SCRIPT;
        provider.name = "FixtureScript";
        provider.priority = 60;
        provider.target_fps = 60;
        provider.create = &fixture_provider_create;
        provider.destroy = &fixture_provider_destroy;
        provider.initialize = &fixture_provider_initialize;
        provider.update = &fixture_provider_update;
        provider.stop = &fixture_provider_stop;
        provider.shutdown = &fixture_provider_shutdown;
        if (host->register_system_provider(plugin_token, &provider) != ABI_OK) {
            return ABI_INTERNAL;
        }
    }
    return ABI_OK;
}

extern "C" abi_status ABI_CALL test_plugin_shutdown(
    void* state, const plugin_host_api* host, void* plugin_token) {
    (void)state;
    (void)host;
    (void)plugin_token;
    append_event("shutdown");
    return g_fail_shutdown ? ABI_INTERNAL : ABI_OK;
}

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
    out_plugin->name = "test_ok";
    out_plugin->version = "1.0";
    out_plugin->state = nullptr;
    out_plugin->initialize = &test_plugin_initialize;
    out_plugin->shutdown = &test_plugin_shutdown;
    return ABI_OK;
}
