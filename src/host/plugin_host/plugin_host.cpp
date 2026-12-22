#include <host/plugin_host/plugin_host.h>

#include <core/engine_extensions.h>
#include <horizon/core/logging.h>
#include <kernel/system/system_base.h>
#include <utils/path_utils.h>
#include <utils/runtime_paths.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#if defined(_WIN32)
#    ifndef NOMINMAX
#        define NOMINMAX
#    endif
#    include <windows.h>
#else
#    include <dlfcn.h>
#endif

namespace Corona::Host {

struct PluginHostToken {
    cp_host_api api{};
    cp_plugin_environment environment{};
    std::string name;
    std::string executable_directory;
    std::string runtime_root;
    std::string editor_directory;
    std::string plugin_directory;
    std::string config_json;
    std::vector<std::uint32_t> registered_bits;
};

namespace {

PluginHostToken* token_from(void* plugin_token) {
    return static_cast<PluginHostToken*>(plugin_token);
}

const std::string* name_from(const PluginHostToken* token) {
    return token == nullptr ? nullptr : &token->name;
}

}  // namespace

class PluginSystemAdapter final : public Kernel::SystemBase {
   public:
    PluginSystemAdapter(cp_system_provider provider, void* state)
        : provider_(provider), state_(state), name_(provider.name == nullptr ? "" : provider.name) {
        set_target_fps(provider_.target_fps);
    }

    ~PluginSystemAdapter() override {
        if (provider_.destroy != nullptr) {
            provider_.destroy(state_);
        }
    }

    std::string_view get_name() const override {
        return name_;
    }

    int get_priority() const override {
        return provider_.priority;
    }

    bool initialize(Kernel::ISystemContext* context) override {
        (void)context;
        if (provider_.initialize == nullptr) {
            return true;
        }
        return provider_.initialize(state_) == CP_OK;
    }

    void update() override {
        if (provider_.update != nullptr) {
            provider_.update(state_);
        }
    }

    void stop() override {
        if (provider_.stop != nullptr) {
            provider_.stop(state_);
        }
        Kernel::SystemBase::stop();
    }

    void shutdown() override {
        if (provider_.shutdown != nullptr) {
            provider_.shutdown(state_);
        }
    }

    void* raw_state() const {
        return state_;
    }

   private:
    cp_system_provider provider_{};
    void* state_{nullptr};
    std::string name_;
};

namespace {

struct PluginProviderBinding {
    std::mutex mutex;
    std::weak_ptr<PluginSystemAdapter> adapter;
};

std::shared_ptr<PluginSystemAdapter> adapter_from(
    const std::shared_ptr<PluginProviderBinding>& binding) {
    std::lock_guard lock(binding->mutex);
    return binding->adapter.lock();
}

}  // namespace

extern "C" void CP_CALL cp_host_log(void* plugin_token, uint32_t level, const char* message) {
    const auto* token = token_from(plugin_token);
    if (token == nullptr || message == nullptr) {
        return;
    }
    const auto& name = *name_from(token);
    switch (level) {
        case CP_LOG_WARNING:
            CFW_LOG_WARNING("[Plugin:{}] {}", name, message);
            break;
        case CP_LOG_ERROR:
            CFW_LOG_ERROR("[Plugin:{}] {}", name, message);
            break;
        case CP_LOG_CRITICAL:
            CFW_LOG_CRITICAL("[Plugin:{}] {}", name, message);
            break;
        case CP_LOG_TRACE:
        case CP_LOG_DEBUG:
        case CP_LOG_INFO:
        default:
            CFW_LOG_INFO("[Plugin:{}] {}", name, message);
            break;
    }
}

extern "C" cp_status CP_CALL cp_host_register_system_provider(
    void* plugin_token, const cp_system_provider* provider) {
    auto* token = token_from(plugin_token);
    if (token == nullptr || provider == nullptr) {
        return CP_INVALID_ARGUMENT;
    }
    if (provider->header.version != CP_ABI_VERSION ||
        provider->header.size < sizeof(cp_system_provider)) {
        return CP_INVALID_ARGUMENT;
    }
    if (provider->bit != kEngineSystemScript) {
        return CP_UNSUPPORTED;
    }
    if (provider->name == nullptr || provider->name[0] == '\0' ||
        provider->create == nullptr) {
        return CP_INVALID_ARGUMENT;
    }

    const cp_system_provider copy = *provider;
    auto binding = std::make_shared<PluginProviderBinding>();

    EngineSystemProvider engine_provider;
    engine_provider.bit = copy.bit;
    engine_provider.name = copy.name;
    engine_provider.create = [copy, binding]() -> std::shared_ptr<Kernel::ISystem> {
        void* state = copy.create(copy.userdata);
        auto adapter = std::make_shared<PluginSystemAdapter>(copy, state);
        {
            std::lock_guard lock(binding->mutex);
            binding->adapter = adapter;
        }
        return adapter;
    };

    if (copy.pump_update != nullptr || copy.pump_is_running != nullptr ||
        copy.pump_stop != nullptr) {
        engine_provider.pump.update = [copy, binding]() {
            auto adapter = adapter_from(binding);
            if (adapter != nullptr && copy.pump_update != nullptr) {
                copy.pump_update(adapter->raw_state());
            }
        };
        engine_provider.pump.is_running = [copy, binding]() {
            auto adapter = adapter_from(binding);
            if (adapter == nullptr || copy.pump_is_running == nullptr) {
                return false;
            }
            return copy.pump_is_running(adapter->raw_state()) != 0;
        };
        engine_provider.pump.stop = [copy, binding]() {
            auto adapter = adapter_from(binding);
            if (adapter != nullptr && copy.pump_stop != nullptr) {
                copy.pump_stop(adapter->raw_state());
            }
        };
    }

    if (!register_engine_system_provider(std::move(engine_provider))) {
        return CP_INVALID_ARGUMENT;
    }
    token->registered_bits.push_back(copy.bit);
    return CP_OK;
}

extern "C" void CP_CALL cp_host_visit_dynamic_functions(
    void* plugin_token, cp_dynamic_visit_fn visitor, void* user) {
    (void)plugin_token;
    (void)visitor;
    (void)user;
}

extern "C" cp_status CP_CALL cp_host_dynamic_call(
    void* plugin_token, const char* name, const cp_value* args, size_t arg_count,
    cp_dynamic_result_fn on_result, void* user) {
    (void)plugin_token;
    (void)name;
    (void)args;
    (void)arg_count;
    if (on_result != nullptr) {
        on_result(user, CP_UNSUPPORTED, nullptr, "dynamic function service is not available");
    }
    return CP_UNSUPPORTED;
}

extern "C" int CP_CALL cp_host_signal_take(
    void* plugin_token, cp_signal_taken_fn on_taken, void* user) {
    (void)plugin_token;
    (void)on_taken;
    (void)user;
    return 0;
}

extern "C" void CP_CALL cp_host_signal_settle(
    void* plugin_token, uint64_t id, int ok, const char* json) {
    (void)plugin_token;
    (void)id;
    (void)ok;
    (void)json;
}

extern "C" size_t CP_CALL cp_host_input_drain(
    void* plugin_token, cp_input_event_fn on_event, void* user) {
    (void)plugin_token;
    (void)on_event;
    (void)user;
    return 0;
}

extern "C" void CP_CALL cp_host_set_game_input_mode(void* plugin_token, int mode) {
    (void)plugin_token;
    (void)mode;
}

extern "C" int CP_CALL cp_host_game_input_mode(void* plugin_token) {
    (void)plugin_token;
    return 0;
}

extern "C" void CP_CALL cp_host_request_show_window(void* plugin_token) {
    (void)plugin_token;
}

PluginContext::PluginContext(std::string name) : token_(std::make_unique<PluginHostToken>()) {
    token_->name = std::move(name);
    token_->api.header.size = sizeof(cp_host_api);
    token_->api.header.version = CP_ABI_VERSION;
    token_->api.log = &cp_host_log;
    token_->api.register_system_provider = &cp_host_register_system_provider;
    token_->api.visit_dynamic_functions = &cp_host_visit_dynamic_functions;
    token_->api.dynamic_call = &cp_host_dynamic_call;
    token_->api.signal_take = &cp_host_signal_take;
    token_->api.signal_settle = &cp_host_signal_settle;
    token_->api.input_drain = &cp_host_input_drain;
    token_->api.set_game_input_mode = &cp_host_set_game_input_mode;
    token_->api.game_input_mode = &cp_host_game_input_mode;
    token_->api.request_show_window = &cp_host_request_show_window;

    token_->environment.header.size = sizeof(cp_plugin_environment);
    token_->environment.header.version = CP_ABI_VERSION;
}

PluginContext::~PluginContext() {
    if (token_ != nullptr) {
        for (const auto bit : token_->registered_bits) {
            (void)unregister_engine_system_provider(bit);
        }
    }
}

const cp_host_api* PluginContext::api() const {
    return &token_->api;
}

void* PluginContext::token() const {
    return token_.get();
}

const std::string& PluginContext::name() const {
    return token_->name;
}

const cp_plugin_environment* PluginContext::environment() const {
    return &token_->environment;
}

void PluginContext::set_environment(const std::string& executable_directory,
                                    const std::string& runtime_root,
                                    const std::string& editor_directory,
                                    const std::string& plugin_directory,
                                    const std::string& config_json) {
    token_->executable_directory = executable_directory;
    token_->runtime_root = runtime_root;
    token_->editor_directory = editor_directory;
    token_->plugin_directory = plugin_directory;
    token_->config_json = config_json;
    token_->environment.executable_directory = token_->executable_directory.c_str();
    token_->environment.runtime_root = token_->runtime_root.c_str();
    token_->environment.editor_directory = token_->editor_directory.c_str();
    token_->environment.plugin_directory = token_->plugin_directory.c_str();
    token_->environment.config_json = token_->config_json.c_str();
}

namespace {

constexpr const char* kPluginEntrySymbol = "cp_plugin_entry";

std::vector<std::filesystem::path> platform_module_suffixes() {
#if defined(_WIN32)
    return {".dll"};
#elif defined(__APPLE__)
    return {".dylib", ".so"};
#else
    return {".so"};
#endif
}

std::filesystem::path resolve_plugin_path(const std::string& configured, std::string* error) {
    auto path = Corona::Utils::utf8_to_path(configured);
    if (path.is_relative()) {
        path = Corona::Utils::executable_directory() / path;
    }

    std::vector<std::filesystem::path> candidates;
    candidates.push_back(path);
    if (!path.has_extension()) {
        for (const auto& suffix : platform_module_suffixes()) {
            auto candidate = path;
            candidate += suffix;
            candidates.push_back(std::move(candidate));
        }
    }

    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(candidate, ec)) {
            return candidate;
        }
    }

    if (error != nullptr) {
        *error = "plugin file not found: " + Corona::Utils::path_to_utf8(candidates.front());
    }
    return {};
}

void* load_plugin_module(const std::filesystem::path& path, std::string* error) {
#if defined(_WIN32)
    HMODULE handle = LoadLibraryW(path.c_str());
    if (handle == nullptr) {
        if (error != nullptr) {
            std::error_code ec(static_cast<int>(GetLastError()), std::system_category());
            *error = "cannot load plugin module '" + Corona::Utils::path_to_utf8(path) +
                     "': " + ec.message();
        }
        return nullptr;
    }
    return handle;
#else
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        if (error != nullptr) {
            const char* message = dlerror();
            *error = "cannot load plugin module '" + Corona::Utils::path_to_utf8(path) +
                     "': " + (message == nullptr ? "unknown error" : message);
        }
        return nullptr;
    }
    return handle;
#endif
}

cp_plugin_entry_fn resolve_plugin_entry(void* module_handle, std::string* error) {
#if defined(_WIN32)
    auto* symbol = GetProcAddress(static_cast<HMODULE>(module_handle), kPluginEntrySymbol);
    if (symbol == nullptr) {
        if (error != nullptr) {
            std::error_code ec(static_cast<int>(GetLastError()), std::system_category());
            *error = "plugin module does not export cp_plugin_entry: " + ec.message();
        }
        return nullptr;
    }
    return reinterpret_cast<cp_plugin_entry_fn>(symbol);
#else
    dlerror();
    void* symbol = dlsym(module_handle, kPluginEntrySymbol);
    if (symbol == nullptr) {
        const char* message = dlerror();
        if (error != nullptr) {
            *error = "plugin module does not export cp_plugin_entry: " +
                     std::string(message == nullptr ? "dlsym failed" : message);
        }
        return nullptr;
    }
    return reinterpret_cast<cp_plugin_entry_fn>(symbol);
#endif
}

bool validate_plugin_descriptor(const cp_plugin& plugin, std::string* error) {
    if (plugin.header.version != CP_ABI_VERSION) {
        if (error != nullptr) {
            *error = "plugin ABI version mismatch";
        }
        return false;
    }
    if (plugin.header.size < sizeof(cp_plugin)) {
        if (error != nullptr) {
            *error = "plugin descriptor is smaller than phase-1 cp_plugin";
        }
        return false;
    }
    if (plugin.name == nullptr || plugin.name[0] == '\0' || plugin.version == nullptr ||
        plugin.version[0] == '\0') {
        if (error != nullptr) {
            *error = "plugin descriptor is missing name or version";
        }
        return false;
    }
    if (plugin.initialize == nullptr || plugin.shutdown == nullptr) {
        if (error != nullptr) {
            *error = "plugin descriptor is missing initialize or shutdown";
        }
        return false;
    }
    return true;
}

}  // namespace

struct PluginHost::Impl {
    struct LoadedPlugin {
        std::unique_ptr<PluginContext> context;
        cp_plugin plugin{};
    };

    std::vector<LoadedPlugin> loaded;
};

PluginHost::PluginHost() : impl_(std::make_unique<Impl>()) {}

PluginHost::~PluginHost() {
    shutdown();
}

bool PluginHost::load(const std::vector<Corona::Startup::PluginConfig>& plugins,
                      std::string* error) {
    if (error != nullptr) {
        error->clear();
    }

    for (const auto& config : plugins) {
        if (!config.enabled) {
            continue;
        }

        const auto configured_path =
            std::filesystem::path(Corona::Utils::utf8_to_path(config.path));
        const auto resolved = resolve_plugin_path(config.path, error);
        if (resolved.empty()) {
            if (error != nullptr && error->empty()) {
                *error = "plugin path could not be resolved: " +
                         Corona::Utils::path_to_utf8(configured_path);
            }
            return false;
        }

        std::string module_error;
        void* module_handle = load_plugin_module(resolved, &module_error);
        if (module_handle == nullptr) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "': " + module_error;
            }
            return false;
        }

        cp_plugin_entry_fn entry = resolve_plugin_entry(module_handle, &module_error);
        if (entry == nullptr) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "': " + module_error;
            }
            return false;
        }

        cp_plugin plugin{};
        const cp_status entry_status = entry(CP_ABI_VERSION, &plugin);
        if (entry_status != CP_OK) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "' entry rejected ABI version " +
                         std::to_string(CP_ABI_VERSION) + " (status " +
                         std::to_string(entry_status) + ")";
            }
            return false;
        }
        if (!validate_plugin_descriptor(plugin, &module_error)) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "': " + module_error;
            }
            return false;
        }
        if (config.name != plugin.name) {
            if (error != nullptr) {
                *error = "plugin name mismatch: configuration '" + config.name +
                         "', module '" + plugin.name + "'";
            }
            return false;
        }

        auto context = std::make_unique<PluginContext>(config.name);
        const auto resolved_directory = resolved.parent_path();
        const auto executable_directory = Corona::Utils::executable_directory();
        context->set_environment(Corona::Utils::path_to_utf8(executable_directory),
                                 Corona::Utils::path_to_utf8(executable_directory),
                                 Corona::Utils::path_to_utf8(Corona::Utils::editor_directory()),
                                 Corona::Utils::path_to_utf8(resolved_directory),
                                 config.options);

        const cp_status initialize_status =
            plugin.initialize(plugin.state, context->api(), context->token(),
                              context->environment());
        if (initialize_status != CP_OK) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "' initialize failed (status " +
                         std::to_string(initialize_status) + ")";
            }
            return false;
        }

        Impl::LoadedPlugin loaded;
        loaded.context = std::move(context);
        loaded.plugin = plugin;
        impl_->loaded.push_back(std::move(loaded));
    }

    return true;
}

void PluginHost::shutdown() {
    if (!impl_) {
        return;
    }
    for (auto it = impl_->loaded.rbegin(); it != impl_->loaded.rend(); ++it) {
        auto& loaded = *it;
        if (loaded.context != nullptr && loaded.plugin.shutdown != nullptr) {
            (void)loaded.plugin.shutdown(loaded.plugin.state, loaded.context->api(),
                                         loaded.context->token());
        }
    }
    impl_->loaded.clear();
}

std::size_t PluginHost::plugin_count() const {
    return impl_ == nullptr ? 0 : impl_->loaded.size();
}

}  // namespace Corona::Host
