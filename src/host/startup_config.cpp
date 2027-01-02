#include <host/startup_config.h>
#include <host/plugin_version.h>

#include <utils/path_utils.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>

namespace Corona::Startup {

void select_headless_plugins(StartupConfig& config, std::string_view provider) {
    std::unordered_set<std::string> selected;
    if (!provider.empty()) selected.emplace(provider);
    std::size_t count;
    do {
        count = selected.size();
        for (const auto& plugin : config.plugins) {
            if (plugin.enabled && selected.contains(plugin.name))
                selected.insert(plugin.dependencies.begin(), plugin.dependencies.end());
        }
    } while (selected.size() != count);
    std::erase_if(config.plugins, [&](const auto& plugin) { return !selected.contains(plugin.name); });
}

std::filesystem::path default_startup_config_path() {
    return std::filesystem::current_path() / "CoronaEngine.json";
}

StartupConfig read_startup_config(const std::filesystem::path& path,
                                  const char* switch_profile_environment) {
    StartupConfig config;
    config.path = std::filesystem::absolute(path);
    try {
        if (std::filesystem::exists(config.path)) {
            std::ifstream input(config.path, std::ios::binary);
            if (!input) throw std::runtime_error("Cannot open configuration file");
            const auto data = nlohmann::json::parse(input);
            if (!data.is_object()) throw std::runtime_error("Root must be an object");
            for (const auto& [key, value] : data.items()) {
                if (key != "profiling" && key != "display" && key != "plugins") {
                    throw std::runtime_error("Unknown startup section: " + key);
                }
            }
            if (data.contains("display")) {
                const auto& display = data.at("display");
                if (!display.is_object()) throw std::runtime_error("display must be an object");
                for (const auto& [key, value] : display.items()) {
                    if (key != "width" && key != "height") {
                        throw std::runtime_error("Unknown display option: " + key);
                    }
                    if (!value.is_number_integer() || value.get<long long>() < 320 ||
                        value.get<long long>() > 16384) {
                        throw std::runtime_error("display." + key + " must be an integer in [320, 16384]");
                    }
                }
            }
            if (data.contains("profiling")) {
                const auto& profiling = data.at("profiling");
                if (!profiling.is_object()) throw std::runtime_error("profiling must be an object");
                for (const auto& [key, value] : profiling.items()) {
                    if (key != "switch_profile") throw std::runtime_error("Unknown profiling option: " + key);
                    if (!value.is_boolean()) {
                        throw std::runtime_error("profiling.switch_profile must be a boolean (true/false)");
                    }
                    config.switch_profile = value.get<bool>();
                }
            }
            if (data.contains("plugins")) {
                const auto& plugins = data.at("plugins");
                if (!plugins.is_array()) {
                    throw std::runtime_error("plugins must be an array");
                }
                for (std::size_t index = 0; index < plugins.size(); ++index) {
                    const auto& item = plugins.at(index);
                    if (!item.is_object()) {
                        throw std::runtime_error(
                            "plugins[" + std::to_string(index) + "] must be an object");
                    }
                    PluginConfig plugin;
                    bool has_name = false;
                    bool has_path = false;
                    for (const auto& [key, value] : item.items()) {
                        if (key == "name") {
                            if (!value.is_string() || value.get<std::string>().empty()) {
                                throw std::runtime_error(
                                    "plugins[" + std::to_string(index) +
                                    "].name must be a non-empty string");
                            }
                            plugin.name = value.get<std::string>();
                            has_name = true;
                        } else if (key == "path") {
                            if (!value.is_string() || value.get<std::string>().empty()) {
                                throw std::runtime_error(
                                    "plugins[" + std::to_string(index) +
                                    "].path must be a non-empty string");
                            }
                            plugin.path = value.get<std::string>();
                            has_path = true;
                        } else if (key == "enabled" || key == "required") {
                            if (!value.is_boolean()) {
                                throw std::runtime_error(
                                    "plugins[" + std::to_string(index) +
                                    "]." + key + " must be a boolean (true/false)");
                            }
                            if (key == "enabled") plugin.enabled = value.get<bool>();
                            else plugin.required = value.get<bool>();
                        } else if (key == "dependencies") {
                            if (!value.is_array()) {
                                throw std::runtime_error("plugin dependencies must be an array");
                            }
                            for (const auto& dep : value) {
                                if (dep.is_string() && !dep.get_ref<const std::string&>().empty()) {
                                    plugin.dependencies.push_back(dep.get<std::string>());
                                } else if (dep.is_object() && dep.size() == 2 && dep.contains("name") &&
                                           dep.contains("version") && dep.at("name").is_string() &&
                                           dep.at("version").is_string()) {
                                    auto name = dep.at("name").get<std::string>();
                                    auto version = dep.at("version").get<std::string>();
                                    if (name.empty() || !valid_plugin_constraint(version))
                                        throw std::runtime_error("invalid plugin dependency version: " + name);
                                    plugin.dependencies.push_back(name);
                                    plugin.dependency_versions.emplace(name, version);
                                } else {
                                    throw std::runtime_error("expected plugin dependency name or {name, version}");
                                }
                            }
                        } else if (key == "options") {
                            if (!value.is_object()) {
                                throw std::runtime_error(
                                    "plugins[" + std::to_string(index) +
                                    "].options must be an object");
                            }
                            plugin.options = value.dump();
                        } else {
                            throw std::runtime_error("Unknown plugin option: " + key);
                        }
                    }
                    if (!has_name) {
                        throw std::runtime_error(
                            "plugins[" + std::to_string(index) + "].name is required");
                    }
                    if (!has_path) {
                        throw std::runtime_error(
                            "plugins[" + std::to_string(index) + "].path is required");
                    }
                    config.plugins.push_back(std::move(plugin));
                }
            }
            config.file_loaded = true;
        }
    } catch (const std::exception& error) {
        throw std::runtime_error("Invalid startup configuration " +
                                 Utils::path_to_utf8(config.path) + ": " + error.what());
    }
    if (switch_profile_environment != nullptr) {
        // Match the existing profiler: only the exact value "1" enables it.
        config.switch_profile = std::string_view(switch_profile_environment) == "1";
        config.from_environment = true;
    }
    return config;
}

void apply_startup_config(const StartupConfig& config) {
    const char* value = config.switch_profile ? "1" : "0";
#ifdef _WIN32
    const auto result = _putenv_s("CORONA_SWITCH_PROFILE", value);
#else
    const auto result = setenv("CORONA_SWITCH_PROFILE", value, 1);
#endif
    if (result != 0) throw std::runtime_error("Cannot apply CORONA_SWITCH_PROFILE startup setting");
}

}  // namespace Corona::Startup
