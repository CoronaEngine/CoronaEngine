#include <CoronaEngineC.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

std::filesystem::path g_log_path;
bool g_fail_init = false;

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
    (void)host;
    (void)plugin_token;
    if (environment != nullptr && environment->config_json != nullptr) {
        try {
            const auto options = nlohmann::json::parse(environment->config_json);
            g_log_path = options.value("log", std::string{});
            g_fail_init = options.value("fail_init", false);
        } catch (const std::exception&) {
            return CP_INTERNAL;
        }
    }
    append_event("init");
    return g_fail_init ? CP_INTERNAL : CP_OK;
}

extern "C" cp_status CP_CALL test_plugin_shutdown(
    void* state, const cp_host_api* host, void* plugin_token) {
    (void)state;
    (void)host;
    (void)plugin_token;
    append_event("shutdown");
    return CP_OK;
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
