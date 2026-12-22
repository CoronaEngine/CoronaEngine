#include <host/plugin_host/plugin_host.h>
#include <host/startup_config.h>

#include <core/engine.h>
#include <core/engine_extensions.h>
#include <kernel/system/system_base.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

int g_failures = 0;

void check(bool condition, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++g_failures;
    }
}

std::filesystem::path plugin_path(const char* file_name) {
    return std::filesystem::path(CORONA_TEST_PLUGIN_DIR) / file_name;
}

std::string read_log(const std::filesystem::path& path) {
    std::ifstream input(path);
    return std::string{(std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>()};
}

Corona::Startup::PluginConfig make_config(std::string name, const char* file_name,
                                          const std::filesystem::path& log_path) {
    Corona::Startup::PluginConfig config;
    config.name = std::move(name);
    config.path = plugin_path(file_name).string();
    config.options = nlohmann::json{{"log", log_path.string()}}.dump();
    return config;
}

struct ProviderTrace {
    std::vector<std::string> events;

    bool has(std::string_view event) const {
        return std::find(events.begin(), events.end(), event) != events.end();
    }
};

ProviderTrace* trace_from(void* state) {
    return static_cast<ProviderTrace*>(state);
}

extern "C" void* CP_CALL trace_create(void* userdata) {
    auto* trace = static_cast<ProviderTrace*>(userdata);
    trace->events.emplace_back("create");
    return trace;
}

extern "C" void CP_CALL trace_destroy(void* state) {
    if (state != nullptr) {
        trace_from(state)->events.emplace_back("destroy");
    }
}

extern "C" cp_status CP_CALL trace_initialize(void* state) {
    trace_from(state)->events.emplace_back("initialize");
    return CP_OK;
}

extern "C" void CP_CALL trace_update(void* state) {
    trace_from(state)->events.emplace_back("update");
}

extern "C" void CP_CALL trace_stop(void* state) {
    trace_from(state)->events.emplace_back("stop");
}

extern "C" void CP_CALL trace_shutdown(void* state) {
    trace_from(state)->events.emplace_back("shutdown");
}

extern "C" void CP_CALL trace_pump_update(void* state) {
    trace_from(state)->events.emplace_back("pump_update");
}

extern "C" int CP_CALL trace_pump_is_running(void* state) {
    return state != nullptr ? 1 : 0;
}

extern "C" void CP_CALL trace_pump_stop(void* state) {
    trace_from(state)->events.emplace_back("pump_stop");
}

cp_system_provider make_trace_provider(ProviderTrace* trace) {
    cp_system_provider provider{};
    provider.header.size = sizeof(cp_system_provider);
    provider.header.version = CP_ABI_VERSION;
    provider.bit = CP_SYSTEM_SCRIPT;
    provider.name = "PluginScript";
    provider.priority = 55;
    provider.target_fps = 60;
    provider.userdata = trace;
    provider.create = &trace_create;
    provider.destroy = &trace_destroy;
    provider.initialize = &trace_initialize;
    provider.update = &trace_update;
    provider.stop = &trace_stop;
    provider.shutdown = &trace_shutdown;
    provider.pump_update = &trace_pump_update;
    provider.pump_is_running = &trace_pump_is_running;
    provider.pump_stop = &trace_pump_stop;
    return provider;
}

}  // namespace

int main() {
    using namespace Corona::Host;

    // The context exposes a well-formed host API table even before any plugin is loaded.
    {
        PluginContext context("context-test");
        const cp_host_api* api = context.api();
        check(api != nullptr && context.token() != nullptr, "context exposes api and token");
        if (api != nullptr) {
            check(api->header.size == sizeof(cp_host_api), "host API size");
            check(api->header.version == CP_ABI_VERSION, "host API version");
            check(api->log != nullptr && api->register_system_provider != nullptr &&
                      api->visit_dynamic_functions != nullptr && api->dynamic_call != nullptr &&
                      api->signal_take != nullptr && api->signal_settle != nullptr &&
                      api->input_drain != nullptr && api->set_game_input_mode != nullptr &&
                      api->game_input_mode != nullptr && api->request_show_window != nullptr,
                  "host API table is complete");
        }
    }

    // Host API system provider registration: validates the descriptor, maps
    // callbacks into a Kernel system, exposes the optional presentation pump,
    // rejects duplicates, and unregisters on PluginContext destruction.
    Corona::clear_engine_system_providers();
    {
        ProviderTrace trace;
        PluginContext context("provider-test");
        auto provider = make_trace_provider(&trace);
        check(context.api()->register_system_provider(context.token(), &provider) == CP_OK,
              "provider registration succeeds");
        check(Corona::has_engine_system_provider(Corona::kEngineSystemScript),
              "provider is visible after registration");
        check(context.api()->register_system_provider(context.token(), &provider) ==
                  CP_INVALID_ARGUMENT,
              "duplicate provider registration is rejected");

        Corona::PresentationPump pump;
        auto system = Corona::create_engine_system(Corona::kEngineSystemScript, &pump);
        check(system != nullptr, "provider creates an engine system");
        if (system != nullptr) {
            check(system->get_name() == std::string_view("PluginScript"), "system name");
            check(system->get_priority() == 55, "system priority");
            check(system->get_target_fps() == 60, "system target fps");
            check(system->initialize(nullptr), "system initialize maps CP_OK");
            system->start_inline();
            system->update();
            check(pump.update != nullptr, "pump update exposed");
            if (pump.update != nullptr) {
                pump.update();
            }
            check(pump.is_running != nullptr && pump.is_running(), "pump running callback");
            if (pump.stop != nullptr) {
                pump.stop();
            }
            system->stop();
            system->shutdown();
            check(trace.has("initialize") && trace.has("update") && trace.has("pump_update") &&
                      trace.has("pump_stop") && trace.has("stop") && trace.has("shutdown"),
                  "provider lifecycle callbacks ran");
            system.reset();
            check(trace.has("destroy"), "system destruction releases plugin state");
        }
    }
    check(!Corona::has_engine_system_provider(Corona::kEngineSystemScript),
          "context destruction unregisters the provider");

    const auto log_path = std::filesystem::temp_directory_path() / "corona_plugin_host_test.log";
    std::error_code ec;
    std::filesystem::remove(log_path, ec);

    // Normal load: no suffix in the configured path, lifecycle callbacks run.
    {
        PluginHost host;
        std::string error;
        check(host.load({make_config("test_ok", "corona_test_plugin_ok", log_path)}, &error),
              "valid plugin loads");
        check(error.empty(), "valid plugin has no error");
        check(host.plugin_count() == 1, "valid plugin count");
        check(read_log(log_path).find("init") != std::string::npos, "plugin initialize ran");

        host.shutdown();
        check(host.plugin_count() == 0, "shutdown clears loaded plugins");
        check(read_log(log_path).find("shutdown") != std::string::npos, "plugin shutdown ran");
    }

    // Disabled plugins are skipped without touching the file system.
    {
        PluginHost host;
        std::string error;
        auto config = make_config("disabled", "does-not-exist", log_path);
        config.enabled = false;
        check(host.load({config}, &error), "disabled plugin is skipped");
        check(host.plugin_count() == 0, "disabled plugin is not counted");
    }

    // Missing files, bad ABI and missing entry symbols fail with an error and load nothing.
    {
        PluginHost host;
        std::string error;
        check(!host.load({make_config("missing", "does-not-exist", log_path)}, &error),
              "missing plugin fails");
        check(!error.empty(), "missing plugin reports an error");
        check(host.plugin_count() == 0, "missing plugin is not counted");
    }
    {
        PluginHost host;
        std::string error;
        check(!host.load({make_config("test_bad", "corona_test_plugin_bad_abi", log_path)}, &error),
              "bad ABI fails");
        check(!error.empty(), "bad ABI reports an error");
    }
    {
        PluginHost host;
        std::string error;
        check(!host.load({make_config("test_no_entry", "corona_test_plugin_no_entry", log_path)},
                         &error),
              "missing entry symbol fails");
        check(!error.empty(), "missing entry symbol reports an error");
    }

    // A fixture plugin can register a provider through the host API during
    // initialize; shutdown must unregister it with the plugin context.
    {
        Corona::clear_engine_system_providers();
        PluginHost host;
        std::string error;
        auto config = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto options = nlohmann::json::parse(config.options);
        options["register_provider"] = true;
        config.options = options.dump();
        check(host.load({config}, &error), "provider fixture plugin loads");
        check(Corona::has_engine_system_provider(Corona::kEngineSystemScript),
              "fixture provider registered during initialize");
        host.shutdown();
        check(!Corona::has_engine_system_provider(Corona::kEngineSystemScript),
              "shutdown unregisters fixture provider");
    }

    // Configured name must match the plugin's own descriptor name.
    {
        PluginHost host;
        std::string error;
        check(!host.load({make_config("wrong-name", "corona_test_plugin_ok", log_path)}, &error),
              "name mismatch fails");
        check(!error.empty(), "name mismatch reports an error");
    }

    // A failed initialize is a load failure and leaves no loaded plugin.
    {
        PluginHost host;
        std::string error;
        auto config = make_config("test_ok", "corona_test_plugin_ok", log_path);
        auto options = nlohmann::json::parse(config.options);
        options["fail_init"] = true;
        config.options = options.dump();
        check(!host.load({config}, &error), "failed initialize fails the load");
        check(!error.empty(), "failed initialize reports an error");
        check(host.plugin_count() == 0, "failed initialize is not counted");
    }

    Corona::clear_engine_system_providers();
    std::filesystem::remove(log_path, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    return 0;
}
