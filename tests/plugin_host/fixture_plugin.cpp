#include <abi/bindings/data.h>
#include <CoronaEngineC.h>
#include <abi/services/presentation.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace {

std::filesystem::path g_log_path;
bool g_fail_init = false;
bool g_fail_system = false;
bool g_fail_shutdown = false;
bool g_stall_shutdown = false;
bool g_stall_legacy_stop = false;
bool g_report_shutdown = false;
bool g_trace_system = false;
void append_event(const char* event);
struct ProviderState {
    const plugin_host_api* host{};
    void* token{};
} g_provider_state;

#ifdef CORONA_TEST_CONSUMER
constexpr const char* plugin_name = "consumer";
#else
constexpr const char* plugin_name = "test_ok";
#endif

extern "C" void* ABI_CALL fixture_provider_create(void* userdata) {
    (void)userdata;
    return &g_provider_state;
}

extern "C" void ABI_CALL fixture_provider_destroy(void* state) {
    (void)state;
}

extern "C" abi_status ABI_CALL fixture_provider_initialize(void* state) {
    (void)state;
    if (g_trace_system) append_event(plugin_name);
    return g_fail_system ? ABI_INTERNAL : ABI_OK;
}

extern "C" void ABI_CALL fixture_provider_update(void* state) {
    auto& provider = *static_cast<ProviderState*>(state);
    std::string reason = "fixture worker stopped";
    provider.host->report_failure(provider.token, reason.c_str());
    reason.assign("duplicate");
    provider.host->report_failure(provider.token, reason.c_str());
}

extern "C" void ABI_CALL fixture_provider_stop(void* state) {
    (void)state;
    if (g_stall_legacy_stop) std::this_thread::sleep_for(std::chrono::seconds(40));
}

extern "C" void ABI_CALL fixture_provider_shutdown(void* state) {
    (void)state;
    if (g_trace_system) append_event(plugin_name);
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
    bool fail_prepare = false;
    if (environment != nullptr && environment->config != nullptr) {
        try {
            const auto options = Corona::Abi::read(*environment->config);
            g_log_path = options.value("log", std::string{});
            g_fail_init = options.value("fail_init", false);
            g_fail_system = options.value("fail_system", false);
            fail_prepare = options.value("fail_prepare", false);
            g_fail_shutdown = options.value("fail_shutdown", false);
            g_stall_shutdown = options.value("stall_shutdown", false);
            g_stall_legacy_stop = options.value("stall_legacy_stop", false);
            g_report_shutdown = options.value("report_shutdown", false);
            g_trace_system = options.value("trace_system", false);
            register_provider = options.value("register_provider", false);
        } catch (const std::exception&) {
            return ABI_INTERNAL;
        }
    }
    if (!host || host->header.size < sizeof(plugin_host_api)) return ABI_UNSUPPORTED;
#ifdef CORONA_TEST_CONSUMER
    append_event("consumer.init");
    const auto* answer = static_cast<const int*>(
        host->get_service(plugin_token, "fixture.value", 1, sizeof(int)));
    const auto* version = host->plugin_version(plugin_token, "test_ok");
    if (!answer || *answer != 42 || !version || std::string(version) != "1.0" ||
        !host->get_service(plugin_token, "host.value", 2, sizeof(int))) return ABI_NOT_FOUND;
    if (host->register_service(plugin_token, "fixture.value", 1, answer, sizeof(int)) == ABI_OK)
        return ABI_INTERNAL;
    if (host->register_service(plugin_token, "consumer.value", 1, answer, sizeof(int)) != ABI_OK)
        return ABI_INTERNAL;
#else
    append_event("init");
    static const int answer = 42;
    if (host->register_service(plugin_token, "fixture.value", 1, &answer, sizeof(answer)) != ABI_OK)
        return ABI_INTERNAL;
#endif
    if (fail_prepare) {
        auto* output = static_cast<const corona_presentation_api*>(host->get_service(
            plugin_token, CORONA_PRESENTATION_SERVICE, 1, sizeof(corona_presentation_api)));
        if (!output) return ABI_NOT_FOUND;
        corona_presentation_client client{};
        client.prepare = [](void*) -> abi_status { return ABI_INTERNAL; };
        client.stop = [](void*) { std::abort(); };
        client.pump = [](void*) { std::abort(); };
        void* handle{};
        if (output->subscribe(output->host, &client, &handle) != ABI_OK) return ABI_INTERNAL;
    }
    if (register_provider) {
        if (host == nullptr || plugin_token == nullptr || host->register_system_provider == nullptr) {
            return ABI_INTERNAL;
        }
        g_provider_state = {host, plugin_token};
        system_provider provider{};
        provider.header.size = g_stall_legacy_stop ? offsetof(system_provider, on_stop_timeout)
                                                   : sizeof(system_provider);
        provider.header.version = ABI_VERSION;
        provider.bit = SYSTEM_SCRIPT;
        provider.name = "FixtureScript";
        provider.priority = 60;
#ifdef CORONA_TEST_CONSUMER
        if (g_trace_system) {
            provider.bit = SYSTEM_EXTENSION;
            provider.name = "FixtureConsumer";
            provider.priority = 200;
        }
#endif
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
    return g_fail_init ? ABI_INTERNAL : ABI_OK;
}

extern "C" abi_status ABI_CALL test_plugin_shutdown(
    void* state, const plugin_host_api* host, void* plugin_token) {
    (void)state;
#ifdef CORONA_TEST_CONSUMER
    if (host->get_service(plugin_token, "fixture.value", 1, sizeof(int)))
        append_event("consumer.shutdown");
#else
    if (!host->plugin_version(plugin_token, "consumer")) append_event("shutdown");
#endif
    if (g_stall_shutdown) std::this_thread::sleep_for(std::chrono::seconds(40));
    if (g_report_shutdown) host->report_failure(plugin_token, "shutdown report");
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
    out_plugin->name = plugin_name;
    out_plugin->version = "1.0";
    out_plugin->state = nullptr;
    out_plugin->initialize = &test_plugin_initialize;
    out_plugin->shutdown = &test_plugin_shutdown;
    return ABI_OK;
}
