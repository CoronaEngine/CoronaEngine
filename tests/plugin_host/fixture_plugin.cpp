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

extern "C" void* CP_CALL fixture_provider_create(void* userdata) {
    (void)userdata;
    return &g_provider_state;
}

extern "C" void CP_CALL fixture_provider_destroy(void* state) {
    (void)state;
}

extern "C" cp_status CP_CALL fixture_provider_initialize(void* state) {
    (void)state;
    return CP_OK;
}

extern "C" void CP_CALL fixture_provider_update(void* state) {
    (void)state;
}

extern "C" void CP_CALL fixture_provider_stop(void* state) {
    (void)state;
}

extern "C" void CP_CALL fixture_provider_shutdown(void* state) {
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

extern "C" cp_status CP_CALL test_plugin_initialize(
    void* state, const cp_host_api* host, void* plugin_token,
    const cp_plugin_environment* environment) {
    (void)state;
    bool register_provider = false;
    if (environment != nullptr && environment->config_json != nullptr) {
        try {
            const auto options = nlohmann::json::parse(environment->config_json);
            g_log_path = options.value("log", std::string{});
            g_fail_init = options.value("fail_init", false);
            g_fail_shutdown = options.value("fail_shutdown", false);
            register_provider = options.value("register_provider", false);
        } catch (const std::exception&) {
            return CP_INTERNAL;
        }
    }
    append_event("init");
    if (g_fail_init) {
        return CP_INTERNAL;
    }
    if (register_provider) {
        if (host == nullptr || plugin_token == nullptr || host->register_system_provider == nullptr) {
            return CP_INTERNAL;
        }
        cp_system_provider provider{};
        provider.header.size = sizeof(cp_system_provider);
        provider.header.version = CP_ABI_VERSION;
        provider.bit = CP_SYSTEM_SCRIPT;
        provider.name = "FixtureScript";
        provider.priority = 60;
        provider.target_fps = 60;
        provider.create = &fixture_provider_create;
        provider.destroy = &fixture_provider_destroy;
        provider.initialize = &fixture_provider_initialize;
        provider.update = &fixture_provider_update;
        provider.stop = &fixture_provider_stop;
        provider.shutdown = &fixture_provider_shutdown;
        if (host->register_system_provider(plugin_token, &provider) != CP_OK) {
            return CP_INTERNAL;
        }
    }
    return CP_OK;
}

extern "C" cp_status CP_CALL test_plugin_shutdown(
    void* state, const cp_host_api* host, void* plugin_token) {
    (void)state;
    (void)host;
    (void)plugin_token;
    append_event("shutdown");
    return g_fail_shutdown ? CP_INTERNAL : CP_OK;
}

extern "C" CP_PLUGIN_EXPORT cp_status CP_CALL cp_plugin_entry(
    uint32_t host_abi_version, cp_plugin* out_plugin) {
    if (out_plugin == nullptr || host_abi_version != CP_ABI_VERSION) {
        return CP_UNSUPPORTED;
    }
    *out_plugin = {};
    out_plugin->header.size = sizeof(cp_plugin);
    out_plugin->header.version = CP_ABI_VERSION;
    out_plugin->name = "test_ok";
    out_plugin->version = "1.0";
    out_plugin->state = nullptr;
    out_plugin->initialize = &test_plugin_initialize;
    out_plugin->shutdown = &test_plugin_shutdown;
    return CP_OK;
}
