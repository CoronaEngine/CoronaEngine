#pragma once

#include <CoronaEngineC.h>

#include <filesystem>
#include <string>
#include <string_view>

namespace Corona::Script::Python::Plugin {

/// Install the host services/environment passed to plugin_entry. The data
/// is copied into plugin-owned storage; the host pointers remain borrowed.
bool install_host_api(const plugin_host_api* host, void* plugin_token,
                      const plugin_environment* environment);

/// Drop the host services/environment. Must only run after the runtime is no
/// longer using them (normally after the script system is shut down).
void uninstall_host_api();

const plugin_host_api* host_api();
void* plugin_token();
const plugin_environment* environment();

const std::filesystem::path& executable_directory();
const std::filesystem::path& runtime_root();
const std::filesystem::path& editor_directory();
const std::filesystem::path& plugin_directory();
const std::filesystem::path& python_runtime_directory();

void log(uint32_t level, std::string_view message);
void report_failure(const char* message) noexcept;
void request_show_window();

}  // namespace Corona::Script::Python::Plugin
