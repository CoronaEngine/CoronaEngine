#pragma once

#include <CoronaEngineC.h>
#include <host/startup_config.h>

#include <atomic>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace Corona::Host {

// Teardown runs on the owning thread. Never detach a stuck callback and
// unload its DLL while it can still access host state.
class PluginShutdownGuard {
   public:
    PluginShutdownGuard(std::string_view name, std::string_view phase);

   private:
    std::jthread watchdog_;
};

// Install the same reflected API for the application and standalone hosts.
bool install_script_api(std::string* error = nullptr);

struct PluginHostToken;

enum class PluginState { Disabled, Pending, Active, Failed, Blocked, Stopped };

struct PluginFailure {
    std::string name;
    std::string message;
    std::uint32_t systems{};
    bool required{};  // explicit runtime requirement, independent of the launch mode
};

struct PluginService {
    std::string name;
    std::uint32_t version{};
    std::size_t size{};
};

// Shared by host-owned adapters and subscriptions. Only the lifecycle thread
// changes availability. Workers can check it without touching loader state.
struct PluginType;
struct PluginSession {
    struct Resource {
        virtual ~Resource() = default;
        virtual void cancel() noexcept = 0;
    };
    class Call {
        std::shared_ptr<PluginSession> owner_;
       public:
        explicit Call(std::shared_ptr<PluginSession> owner);
        ~Call();
        Call(const Call&) = delete;
        explicit operator bool() const { return bool(owner_); }
    };
    bool own(const std::shared_ptr<Resource>& resource);
    bool track(const std::shared_ptr<Resource>& resource);
    void retire();
    std::string name;
    std::atomic<bool> active{true};
    bool required_for_startup{true};
    std::string startup_error;
    std::vector<std::weak_ptr<PluginSession>> consumers;
    // Only accessed on the owner thread during plugin initialization.
    std::vector<std::weak_ptr<PluginType>> plugin_types;
    std::vector<std::string> prerequisite_systems;
    bool fail_startup(std::string message);
   private:
    std::mutex mutex_;
    std::condition_variable idle_;
    std::size_t calls_{};
    std::vector<std::weak_ptr<Resource>> resources_;
    std::vector<std::shared_ptr<Resource>> owned_;
};

std::shared_ptr<PluginSession> plugin_session(void* token, bool initializing = false);

struct PluginInfo {
    std::string name;
    std::string version;
    PluginState state;
    std::uint32_t systems{};
    std::string error;  // first terminal error, retained until the next load
    std::optional<bool> required;
    std::vector<std::string> dependencies;
    std::vector<PluginService> services;
};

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
    /// Lifecycle thread only. Consume each terminal report once and mark the
    /// owning plugin Failed. The module stays loaded for orderly shutdown.
    std::vector<PluginFailure> take_failures();
    /// Finish every callback in reverse order, even when a required plugin
    /// fails. Returns false on a required shutdown error or a late report.
    bool shutdown(std::uint32_t required_systems = 0);
    /// Startup/shutdown and these queries run on the host's lifecycle thread.
    /// The returned pointer is invalidated by the next load or shutdown.
    const PluginInfo* find_plugin(std::string_view name) const;
    /// Owning snapshot in configuration order, including skipped plugins.
    std::vector<PluginInfo> plugins() const;
    bool has_system(std::uint32_t systems) const;
    /// Associates host callbacks registered in initialize() with their owner.
    std::shared_ptr<PluginSession> initializing_session() const;
    /// Host-provided tables must outlive the host. Plugin-provided tables are
    /// borrowed until shutdown. No ownership of the function table transfers.
    bool provide_service(const char* name, std::uint32_t version, const void* table, std::size_t size);
    const void* get_service(const char* name, std::uint32_t version, std::size_t minimum_size) const;
    std::size_t plugin_count() const;

   private:
    bool load_one(const Corona::Startup::PluginConfig& config, std::string* error);
    void collect_failures(std::vector<PluginFailure>* output);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

void publish_plugin_reflection(PluginHost& host);

}  // namespace Corona::Host
