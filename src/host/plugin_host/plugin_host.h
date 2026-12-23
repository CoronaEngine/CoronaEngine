#pragma once

#include <CoronaEngineC.h>
#include <host/startup_config.h>

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

namespace Corona::Host {

struct PluginHostToken;

/// Owns the host API table and the per-plugin environment strings passed to a
/// plugin. The token is the opaque value handed to host API callbacks.
class PluginContext {
   public:
    explicit PluginContext(std::string name);
    ~PluginContext();

    PluginContext(const PluginContext&) = delete;
    PluginContext& operator=(const PluginContext&) = delete;

    const plugin_host_api* api() const;
    void* token() const;
    const std::string& name() const;
    const plugin_environment* environment() const;

   private:
    friend class PluginHost;

    void set_environment(const std::string& executable_directory,
                         const std::string& runtime_root,
                         const std::string& editor_directory,
                         const std::string& plugin_directory,
                         const std::string& config_json);

    std::unique_ptr<PluginHostToken> token_;
};

/// Loads configured plugin modules for the lifetime of the process. Successful
/// modules remain loaded; shutdown calls plugin shutdown callbacks but does not
/// unload code.
class PluginHost {
   public:
    PluginHost();
    ~PluginHost();

    PluginHost(const PluginHost&) = delete;
    PluginHost& operator=(const PluginHost&) = delete;

    bool load(const std::vector<Corona::Startup::PluginConfig>& plugins, std::string* error);
    void shutdown();
    std::size_t plugin_count() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace Corona::Host
