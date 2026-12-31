#include <abi/data.h>
#include <host/plugin_host/plugin_host.h>

#include <core/engine_extensions.h>
#include <horizon/core/logging.h>
#include <kernel/system/system_base.h>
#include <services/reflection/api.h>
#include <services/host_services/host_commands.h>
#include <services/host_services/input_queue.h>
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
#include <unordered_set>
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
    plugin_host_api api{};
    plugin_environment environment{};
    std::string name;
    std::string executable_directory;
    std::string runtime_root;
    std::string editor_directory;
    std::string plugin_directory;
    Abi::Data options;
    Abi::Views views;
    reflection_value config{};
    std::vector<std::uint32_t> registered_bits;
};

namespace {

std::mutex& token_registry_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::unordered_set<PluginHostToken*>& live_tokens() {
    static std::unordered_set<PluginHostToken*> tokens;
    return tokens;
}

PluginHostToken* token_from(void* plugin_token) {
    if (plugin_token == nullptr) {
        return nullptr;
    }
    auto* token = static_cast<PluginHostToken*>(plugin_token);
    std::lock_guard lock(token_registry_mutex());
    return live_tokens().count(token) == 0 ? nullptr : token;
}

const std::string* name_from(const PluginHostToken* token) {
    return token == nullptr ? nullptr : &token->name;
}

}  // namespace

class PluginSystemAdapter final : public Kernel::SystemBase {
   public:
    PluginSystemAdapter(system_provider provider, void* state, std::string name)
        : provider_(provider), state_(state), name_(std::move(name)) {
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
        return provider_.initialize(state_) == ABI_OK;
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
    system_provider provider_{};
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

extern "C" void ABI_CALL host_log(void* plugin_token, uint32_t level, const char* message) {
    const auto* token = token_from(plugin_token);
    if (token == nullptr || message == nullptr) {
        return;
    }
    const auto& name = *name_from(token);
    switch (level) {
        case LOG_LEVEL_TRACE:
            CFW_LOG_TRACE("[Plugin:{}] {}", name, message);
            break;
        case LOG_LEVEL_DEBUG:
            CFW_LOG_DEBUG("[Plugin:{}] {}", name, message);
            break;
        case LOG_LEVEL_WARNING:
            CFW_LOG_WARNING("[Plugin:{}] {}", name, message);
            break;
        case LOG_LEVEL_ERROR:
            CFW_LOG_ERROR("[Plugin:{}] {}", name, message);
            break;
        case LOG_LEVEL_CRITICAL:
            CFW_LOG_CRITICAL("[Plugin:{}] {}", name, message);
            break;
        case LOG_LEVEL_INFO:
        default:
            CFW_LOG_INFO("[Plugin:{}] {}", name, message);
            break;
    }
}

extern "C" abi_status ABI_CALL host_register_system_provider(
    void* plugin_token, const system_provider* provider) {
    auto* token = token_from(plugin_token);
    if (token == nullptr || provider == nullptr) {
        return ABI_INVALID_ARGUMENT;
    }
    if (provider->header.version != ABI_VERSION ||
        provider->header.size < sizeof(system_provider)) {
        return ABI_INVALID_ARGUMENT;
    }
    if (provider->bit != kEngineSystemScript) {
        return ABI_UNSUPPORTED;
    }
    if (provider->name == nullptr || provider->name[0] == '\0' ||
        provider->create == nullptr) {
        return ABI_INVALID_ARGUMENT;
    }

    system_provider copy = *provider;
    const std::string name(copy.name);
    // The descriptor name is borrowed only for this call. The adapter owns a
    // copy; callbacks keep their original user state.
    copy.name = nullptr;
    auto binding = std::make_shared<PluginProviderBinding>();

    EngineSystemProvider engine_provider;
    engine_provider.bit = copy.bit;
    engine_provider.name = name;
    engine_provider.create = [copy, binding, name]() -> std::shared_ptr<Kernel::ISystem> {
        void* state = copy.create(copy.userdata);
        auto adapter = std::make_shared<PluginSystemAdapter>(copy, state, name);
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
        return ABI_INVALID_ARGUMENT;
    }
    token->registered_bits.push_back(copy.bit);
    return ABI_OK;
}

extern "C" const reflection_api* ABI_CALL host_get_reflection_api(
    void* plugin_token, uint32_t version) {
    return token_from(plugin_token) ? Reflection::api(version) : nullptr;
}

extern "C" void ABI_CALL host_get_input_stats(void* token, input_queue_stats* output) {
    if (!token_from(token) || !output) return;
    const auto s = Corona::Host::input_stats();
    *output = {s.capacity, s.queue_size, s.queue_peak, s.events_received, s.events_processed,
               s.events_merged, s.events_dropped, s.overflow_resets, s.latency_ms};
}

extern "C" size_t ABI_CALL host_input_drain(
    void* plugin_token, input_event_fn on_event, void* user) {
    if (token_from(plugin_token) == nullptr || on_event == nullptr) {
        return 0;
    }
    const auto events = drain_input_events();
    for (const auto& item : events) {
        input_event event{};
        event.kind = item.kind.c_str();
        event.archive_session = item.archive_session.c_str();
        event.scene_id = item.scene_id.c_str();
        event.camera_id = item.camera_id.c_str();
        event.code = item.code.c_str();
        event.key = item.key.c_str();
        event.scancode_id = item.scancode_id;
        event.scancode = item.scancode.c_str();
        event.text = item.text.c_str();
        event.modifiers = item.modifiers.c_str();
        event.source = item.source.c_str();
        event.timestamp_ns = item.timestamp_ns;
        event.window_id = item.window_id;
        event.device_id = item.device_id;
        event.modifier_mask = item.modifier_mask;
        event.repeat = item.repeat;
        event.clicks = item.clicks;
        event.scale_x = item.scale_x;
        event.scale_y = item.scale_y;
        event.event = item.event.c_str();
        event.button = item.button.c_str();
        event.x = item.x;
        event.y = item.y;
        event.dx = item.dx;
        event.dy = item.dy;
        event.viewport_x = item.viewport_x;
        event.viewport_y = item.viewport_y;
        event.viewport_width = item.viewport_width;
        event.viewport_height = item.viewport_height;
        on_event(user, &event);
    }
    return events.size();
}

extern "C" void ABI_CALL host_set_game_input_mode(void* plugin_token, int mode) {
    if (token_from(plugin_token) == nullptr) {
        return;
    }
    Corona::Host::set_game_input_mode(mode);
}

extern "C" void ABI_CALL host_set_game_text_input(void* plugin_token, int enabled) {
    if (token_from(plugin_token)) Corona::Host::set_game_text_input(enabled != 0);
}

extern "C" void ABI_CALL host_set_game_mouse(void* token, const game_mouse_settings* s) {
    if (!token_from(token) || !s || !s->cursor) return;
    Corona::Host::GameMouse mouse;
    mouse.relative = s->relative != 0;
    mouse.visible = s->visible != 0;
    mouse.confined = s->confined != 0;
    mouse.cursor = s->cursor;
    if (s->rgba) {
        if (s->width > 256 || s->height > 256 || s->hot_x >= s->width || s->hot_y >= s->height) return;
        mouse.width = s->width;
        mouse.height = s->height;
        mouse.hot_x = s->hot_x;
        mouse.hot_y = s->hot_y;
        mouse.rgba.assign(s->rgba, s->rgba + 4 * s->width * s->height);
    }
    Corona::Host::set_game_mouse(std::move(mouse));
}

extern "C" void ABI_CALL host_warp_game_mouse(void* token, double x, double y) {
    if (token_from(token)) Corona::Host::warp_game_mouse(x, y);
}

extern "C" int ABI_CALL host_game_input_mode(void* plugin_token) {
    if (token_from(plugin_token) == nullptr) {
        return 0;
    }
    return Corona::Host::game_input_mode();
}

extern "C" void ABI_CALL host_request_show_window(void* plugin_token) {
    if (token_from(plugin_token) == nullptr) {
        return;
    }
    Corona::Host::request_show_window();
}

PluginContext::PluginContext(std::string name) : token_(std::make_unique<PluginHostToken>()) {
    token_->name = std::move(name);
    {
        std::lock_guard lock(token_registry_mutex());
        live_tokens().insert(token_.get());
    }
    token_->api.header.size = sizeof(plugin_host_api);
    token_->api.header.version = ABI_VERSION;
    token_->api.log = &host_log;
    token_->api.register_system_provider = &host_register_system_provider;
    token_->api.get_reflection_api = &host_get_reflection_api;
    token_->api.input_drain = &host_input_drain;
    token_->api.get_input_stats = &host_get_input_stats;
    token_->api.set_game_input_mode = &host_set_game_input_mode;
    token_->api.game_input_mode = &host_game_input_mode;
    token_->api.request_show_window = &host_request_show_window;
    token_->api.set_game_text_input = &host_set_game_text_input;
    token_->api.set_game_mouse = &host_set_game_mouse;
    token_->api.warp_game_mouse = &host_warp_game_mouse;

    token_->environment.header.size = sizeof(plugin_environment);
    token_->environment.header.version = ABI_VERSION;
}

PluginContext::~PluginContext() {
    if (token_ == nullptr) {
        return;
    }
    {
        std::lock_guard lock(token_registry_mutex());
        live_tokens().erase(token_.get());
    }
    for (const auto bit : token_->registered_bits) {
        (void)unregister_engine_system_provider(bit);
    }
}

const plugin_host_api* PluginContext::api() const {
    return &token_->api;
}

void* PluginContext::token() const {
    return token_.get();
}

const std::string& PluginContext::name() const {
    return token_->name;
}

const plugin_environment* PluginContext::environment() const {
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
    token_->options = config_json.empty() ? Abi::Data::object() : Abi::Data::parse(config_json);
    token_->views = {};
    token_->config = token_->views.encode(token_->options);
    token_->environment.executable_directory = token_->executable_directory.c_str();
    token_->environment.runtime_root = token_->runtime_root.c_str();
    token_->environment.editor_directory = token_->editor_directory.c_str();
    token_->environment.plugin_directory = token_->plugin_directory.c_str();
    token_->environment.config = &token_->config;
}

namespace {

constexpr const char* kPluginEntrySymbol = "plugin_entry";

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

void register_plugin_dll_directory(const std::filesystem::path& directory) {
#if defined(_WIN32)
    if (!directory.empty()) {
        std::filesystem::path native_directory = directory;
        native_directory.make_preferred();
        (void)AddDllDirectory(native_directory.c_str());
    }
#else
    (void)directory;
#endif
}

void* load_plugin_module(const std::filesystem::path& path, std::string* error) {
#if defined(_WIN32)
    std::filesystem::path native_path = path;
    native_path.make_preferred();
    HMODULE handle = LoadLibraryExW(native_path.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                        LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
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

plugin_entry_fn resolve_plugin_entry(void* module_handle, std::string* error) {
#if defined(_WIN32)
    auto* symbol = GetProcAddress(static_cast<HMODULE>(module_handle), kPluginEntrySymbol);
    if (symbol == nullptr) {
        if (error != nullptr) {
            std::error_code ec(static_cast<int>(GetLastError()), std::system_category());
            *error = "plugin module does not export plugin_entry: " + ec.message();
        }
        return nullptr;
    }
    return reinterpret_cast<plugin_entry_fn>(symbol);
#else
    dlerror();
    void* symbol = dlsym(module_handle, kPluginEntrySymbol);
    if (symbol == nullptr) {
        const char* message = dlerror();
        if (error != nullptr) {
            *error = "plugin module does not export plugin_entry: " +
                     std::string(message == nullptr ? "dlsym failed" : message);
        }
        return nullptr;
    }
    return reinterpret_cast<plugin_entry_fn>(symbol);
#endif
}

bool validate_plugin_descriptor(const plugin_desc& plugin, std::string* error) {
    if (plugin.header.version != ABI_VERSION) {
        if (error != nullptr) {
            *error = "plugin ABI version mismatch";
        }
        return false;
    }
    if (plugin.header.size < sizeof(plugin_desc)) {
        if (error != nullptr) {
            *error = "plugin descriptor is smaller than phase-1 plugin_desc";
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
        plugin_desc plugin{};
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
            if (error != nullptr) {
                if (error->empty()) {
                    *error = "plugin path could not be resolved: " +
                             Corona::Utils::path_to_utf8(configured_path);
                }
                *error = "plugin '" + config.name + "': " + *error;
            }
            return false;
        }
        const std::string resolved_text = Corona::Utils::path_to_utf8(resolved);

        std::string module_error;
        void* module_handle = load_plugin_module(resolved, &module_error);
        if (module_handle == nullptr) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "': " + module_error;
            }
            return false;
        }
        register_plugin_dll_directory(resolved.parent_path());

        plugin_entry_fn entry = resolve_plugin_entry(module_handle, &module_error);
        if (entry == nullptr) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "' (" + resolved_text + "): " + module_error;
            }
            return false;
        }

        plugin_desc plugin{};
        const abi_status entry_status = entry(ABI_VERSION, &plugin, sizeof(plugin));
        if (entry_status != ABI_OK) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "' (" + resolved_text +
                         ") entry rejected ABI version " +
                         std::to_string(ABI_VERSION) + " (status " +
                         std::to_string(entry_status) + ")";
            }
            return false;
        }
        if (!validate_plugin_descriptor(plugin, &module_error)) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "' (" + resolved_text + "): " + module_error;
            }
            return false;
        }
        if (config.name != plugin.name) {
            if (error != nullptr) {
                *error = "plugin name mismatch: configuration '" + config.name +
                         "', module '" + plugin.name + "' (" + resolved_text + ")";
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

        const abi_status initialize_status =
            plugin.initialize(plugin.state, context->api(), context->token(),
                              context->environment());
        if (initialize_status != ABI_OK) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "' (" + resolved_text +
                         ") initialize failed (status " +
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
            const abi_status shutdown_status = loaded.plugin.shutdown(
                loaded.plugin.state, loaded.context->api(), loaded.context->token());
            if (shutdown_status != ABI_OK) {
                CFW_LOG_ERROR("[Plugin:{}] shutdown failed (status {})",
                              loaded.context->name(), shutdown_status);
            }
        }
    }
    impl_->loaded.clear();
}

std::size_t PluginHost::plugin_count() const {
    return impl_ == nullptr ? 0 : impl_->loaded.size();
}

}  // namespace Corona::Host
