#include <bindings/data.h>
#include <plugin_runtime.h>

#include <plugin_paths.h>

#include <cstddef>
#include <cstdio>
#include <string>
#include <utility>

namespace Corona::Script::Python::Plugin {
namespace {

struct RuntimeState {
    bool installed = false;
    const plugin_host_api* host = nullptr;
    void* token = nullptr;
    plugin_environment environment{};
    std::string executable_string;
    std::string runtime_root_string;
    std::string editor_string;
    std::string plugin_string;
    Abi::Data options;
    Abi::Views views;
    reflection_value config{};
    std::filesystem::path executable;
    std::filesystem::path runtime_root_path;
    std::filesystem::path editor;
    std::filesystem::path plugin;
    std::filesystem::path python_runtime;
};

RuntimeState& state() {
    static RuntimeState runtime;
    return runtime;
}

std::string copy_string(const char* value) {
    return value == nullptr ? std::string{} : std::string{value};
}

}  // namespace

bool install_host_api(const plugin_host_api* host, void* plugin_token,
                      const plugin_environment* environment) {
    auto& runtime = state();
    if (runtime.installed || host == nullptr || environment == nullptr) {
        return false;
    }
    if (host->header.version != ABI_VERSION || host->header.size < offsetof(plugin_host_api, register_service) ||
        plugin_token == nullptr || environment->header.version != ABI_VERSION ||
        environment->header.size < sizeof(plugin_environment)) {
        return false;
    }

    try {
        runtime.options = environment->config ? Abi::read(*environment->config) : Abi::Data::object();
        if (!runtime.options.is_object()) return false;
        runtime.config = runtime.views.encode(runtime.options);
    } catch (const std::invalid_argument&) {
        return false;
    }
    runtime.host = host;
    runtime.token = plugin_token;
    runtime.executable_string = copy_string(environment->executable_directory);
    runtime.runtime_root_string = copy_string(environment->runtime_root);
    runtime.editor_string = copy_string(environment->editor_directory);
    runtime.plugin_string = copy_string(environment->plugin_directory);

    runtime.executable = Paths::from_utf8(runtime.executable_string);
    runtime.runtime_root_path = Paths::from_utf8(runtime.runtime_root_string);
    runtime.editor = Paths::from_utf8(runtime.editor_string);
    runtime.plugin = Paths::from_utf8(runtime.plugin_string);
    runtime.python_runtime = runtime.plugin / "python-runtime";

    runtime.environment = {};
    runtime.environment.header.size = sizeof(plugin_environment);
    runtime.environment.header.version = ABI_VERSION;
    runtime.environment.executable_directory = runtime.executable_string.c_str();
    runtime.environment.runtime_root = runtime.runtime_root_string.c_str();
    runtime.environment.editor_directory = runtime.editor_string.c_str();
    runtime.environment.plugin_directory = runtime.plugin_string.c_str();
    runtime.environment.config = &runtime.config;
    runtime.installed = true;
    return true;
}

void uninstall_host_api() {
    auto& runtime = state();
    runtime.installed = false;
    runtime.host = nullptr;
    runtime.token = nullptr;
    runtime.environment = {};
    runtime.executable_string.clear();
    runtime.runtime_root_string.clear();
    runtime.editor_string.clear();
    runtime.plugin_string.clear();
    runtime.options.clear();
    runtime.views = {};
    runtime.executable.clear();
    runtime.runtime_root_path.clear();
    runtime.editor.clear();
    runtime.plugin.clear();
    runtime.python_runtime.clear();
}

const plugin_host_api* host_api() {
    const auto& runtime = state();
    return runtime.installed ? runtime.host : nullptr;
}

void* plugin_token() {
    const auto& runtime = state();
    return runtime.installed ? runtime.token : nullptr;
}

const plugin_environment* environment() {
    const auto& runtime = state();
    return runtime.installed ? &runtime.environment : nullptr;
}

const std::filesystem::path& executable_directory() {
    return state().executable;
}

const std::filesystem::path& runtime_root() {
    return state().runtime_root_path;
}

const std::filesystem::path& editor_directory() {
    return state().editor;
}

const std::filesystem::path& plugin_directory() {
    return state().plugin;
}

const std::filesystem::path& python_runtime_directory() {
    return state().python_runtime;
}

void log(uint32_t level, std::string_view message) {
    const auto& runtime = state();
    if (runtime.installed && runtime.host != nullptr && runtime.host->log != nullptr) {
        const std::string text{message};
        runtime.host->log(runtime.token, level, text.c_str());
        return;
    }
    std::fprintf(stderr, "[Python plugin] %.*s\n", static_cast<int>(message.size()),
                 message.data());
}

void report_failure(const char* message) noexcept {
    const auto& runtime = state();
    const auto* host = runtime.host;
    if (runtime.installed && host &&
        host->header.size >= offsetof(plugin_host_api, report_failure) + sizeof(host->report_failure) &&
        host->report_failure) {
        host->report_failure(runtime.token, message);
    }
}

void request_show_window() {
    const auto& runtime = state();
    if (runtime.installed && runtime.host != nullptr &&
        runtime.host->request_show_window != nullptr) {
        runtime.host->request_show_window(runtime.token);
    }
}

}  // namespace Corona::Script::Python::Plugin
