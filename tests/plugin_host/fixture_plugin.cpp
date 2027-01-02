#include <abi/bindings/data.h>
#include <abi/services/plugin_reflection.h>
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
    if (register_provider || g_fail_init) {
        const auto* extensions = static_cast<const corona_plugin_reflection*>(
            host->get_service(plugin_token, CORONA_PLUGIN_REFLECTION, 1, sizeof(corona_plugin_reflection)));
        if (!extensions) return ABI_NOT_FOUND;
        const corona_plugin_parameter param{"value", VALUE_INT};
        const corona_plugin_function echo{"echo", &param, 1, VALUE_INT,
            [](void*, const reflection_value* args, size_t count, corona_emit_value emit, void* sink) -> abi_status {
                return count == 1 ? emit(sink, args) : ABI_INVALID_ARGUMENT;
            }, nullptr, 1};
        if (extensions->register_function(plugin_token, &echo) != ABI_OK ||
            extensions->register_function(plugin_token, &echo) == ABI_OK) return ABI_INTERNAL;
        static int destroyed;
        destroyed = 0;
        if (host->register_service(plugin_token, "fixture.destroyed", 1, &destroyed, sizeof(destroyed)) != ABI_OK)
            return ABI_INTERNAL;
        const corona_plugin_property value{"value", VALUE_INT,
            [](void* self, const reflection_value*, size_t, corona_emit_value emit, void* sink) -> abi_status {
                return emit(sink, static_cast<reflection_value*>(self));
            },
            [](void* self, const reflection_value* args, size_t, corona_emit_value, void*) -> abi_status {
                *static_cast<reflection_value*>(self) = args[0];
                return ABI_OK;
            }};
        const corona_plugin_method read{"read", nullptr, 0, VALUE_INT, value.get};
        corona_plugin_type type{"Counter", &param, 1,
            [](void*, const reflection_value* args, size_t, void** out) -> abi_status {
                *out = new reflection_value(args[0]);
                return ABI_OK;
            },
            [](void* ptr) { ++destroyed; delete static_cast<reflection_value*>(ptr); },
            nullptr, &read, 1, &value, 1, 1};
        if (extensions->register_type(plugin_token, &type) != ABI_OK ||
            extensions->register_type(plugin_token, &type) == ABI_OK) return ABI_INTERNAL;
        type.name = "Other";
        if (extensions->register_type(plugin_token, &type) != ABI_OK) return ABI_INTERNAL;
        const auto id = extensions->object_type(plugin_token, "Counter");
        if (!id || extensions->object_type(plugin_token, "Missing")) return ABI_INTERNAL;
        const corona_plugin_parameter source{"source", id};
        static const corona_plugin_reflection* api;
        api = extensions;
        corona_plugin_function alias{"alias", &source, 1, id,
            [](void*, const reflection_value* args, size_t, corona_emit_value, void* sink) -> abi_status {
                const auto copy = args[0];
                if (api->borrow_object(&copy)) return ABI_INTERNAL;
                return api->emit_object(sink, api->borrow_object(args));
            }, nullptr, 1};
        if (extensions->register_function(plugin_token, &alias) != ABI_OK) return ABI_INTERNAL;
        const corona_plugin_constant modes[] = {{"Down", -1}, {"Up", 1}};
        const corona_plugin_constant ambiguous[] = {{"Up", 1}, {"UP", 2}};
        uint32_t mode{}, settings{}, nested{};
        if (extensions->register_enum(plugin_token, "Mode", ambiguous, 2, 1, &mode) != ABI_INVALID_ARGUMENT ||
            mode || extensions->register_enum(plugin_token, "Mode", modes, 2, 1, &mode) != ABI_OK)
            return ABI_INTERNAL;
        const corona_plugin_parameter fields[] = {{"mode", mode}, {"label", VALUE_STRING}, {"count", VALUE_INT}};
        if (extensions->register_struct(plugin_token, "Settings", &source, 1, 1, &settings) != ABI_INVALID_ARGUMENT ||
            extensions->register_struct(plugin_token, "Settings", fields, 3, 1, &settings) != ABI_OK)
            return ABI_INTERNAL;
        const corona_plugin_parameter config{"config", settings};
        if (extensions->register_struct(plugin_token, "Nested", &config, 1, 1, &nested) != ABI_OK)
            return ABI_INTERNAL;
        const corona_plugin_parameter item{"item", nested};
        const corona_plugin_function copy{"copy_settings", &item, 1, nested, echo.call, nullptr, 1};
        if (extensions->register_function(plugin_token, &copy) != ABI_OK) return ABI_INTERNAL;
        const corona_plugin_function invalid{"bad_mode", nullptr, 0, mode,
            [](void*, const reflection_value*, size_t, corona_emit_value emit, void* sink) -> abi_status {
                reflection_value value{};
                value.type = VALUE_ENUM;
                value.scalar.unsigned_integer = 77;
                return emit(sink, &value);
            }, nullptr, 1};
        if (extensions->register_function(plugin_token, &invalid) != ABI_OK) return ABI_INTERNAL;
        alias.name = "bad_alias";
        alias.result_type = extensions->object_type(plugin_token, "Other");
        if (extensions->register_function(plugin_token, &alias) != ABI_OK) return ABI_INTERNAL;
    }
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
