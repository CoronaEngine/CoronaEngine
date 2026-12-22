#include <host/plugin_host/plugin_host.h>
#include <host/startup_config.h>

#include <nlohmann/json.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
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

    std::filesystem::remove(log_path, ec);
    if (g_failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_failures);
        return 1;
    }
    return 0;
}
