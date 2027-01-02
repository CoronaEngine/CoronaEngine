#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace Corona::Startup {

struct PluginConfig {
    std::string name;
    std::string path;
    bool enabled{true};
    std::string options{"{}"};
    std::vector<std::string> dependencies;
    // Unspecified keeps strict startup and the legacy mode-specific runtime policy.
    std::optional<bool> required;
    std::map<std::string, std::string> dependency_versions;
};

struct StartupConfig {
    std::filesystem::path path;
    bool file_loaded{false};
    bool switch_profile{false};
    bool from_environment{false};
    std::vector<PluginConfig> plugins;
};

/// Keep a headless script runtime and its transitive dependencies only.
void select_headless_plugins(StartupConfig& config, std::string_view provider);

// Resolve the application configuration from the process's current working directory.
std::filesystem::path default_startup_config_path();
StartupConfig read_startup_config(const std::filesystem::path& path,
                                  const char* switch_profile_environment);
// Call before engine initialization and the profiler's first enabled() query.
void apply_startup_config(const StartupConfig& config);

}  // namespace Corona::Startup
