#include <host/plugin_host/plugin_host.h>

#include <core/engine_extensions.h>
#include <horizon/core/logging.h>
#include <kernel/system/system_base.h>
#include <host/reflected_numbers.h>
#include <services/reflection/reflection.h>
#include <services/host_services/host_commands.h>
#include <services/host_services/input_queue.h>
#include <services/host_services/signal_mailbox.h>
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
    PluginSystemAdapter(cp_system_provider provider, void* state, std::string name)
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
        case CP_LOG_TRACE:
            CFW_LOG_TRACE("[Plugin:{}] {}", name, message);
            break;
        case CP_LOG_DEBUG:
            CFW_LOG_DEBUG("[Plugin:{}] {}", name, message);
            break;
        case CP_LOG_WARNING:
            CFW_LOG_WARNING("[Plugin:{}] {}", name, message);
            break;
        case CP_LOG_ERROR:
            CFW_LOG_ERROR("[Plugin:{}] {}", name, message);
            break;
        case CP_LOG_CRITICAL:
            CFW_LOG_CRITICAL("[Plugin:{}] {}", name, message);
            break;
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

    cp_system_provider copy = *provider;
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
        return CP_INVALID_ARGUMENT;
    }
    token->registered_bits.push_back(copy.bit);
    return CP_OK;
}

extern "C" void CP_CALL cp_host_visit_dynamic_functions(
    void* plugin_token, cp_dynamic_visit_fn visitor, void* user) {
    if (token_from(plugin_token) == nullptr || visitor == nullptr) {
        return;
    }
    try {
        for (const auto& name : Reflection::runtime_registry().names({Reflection::Source::Script})) {
            visitor(user, name.c_str());
        }
    } catch (...) {
        // This ABI entry has no error channel. Never unwind through a plugin.
        return;
    }
}

namespace {

bool cp_value_to_dynamic(const cp_value& value, std::optional<Reflection::Value>& out,
                         std::string& error) {
    using namespace Corona::Reflection;
    switch (value.type) {
        case CP_VALUE_NULL:
            out.reset();
            return true;
        case CP_VALUE_BOOL:
            out = value.scalar.boolean != 0;
            return true;
        case CP_VALUE_INT:
            out = static_cast<std::int64_t>(value.scalar.integer);
            return true;
        case CP_VALUE_DOUBLE:
            out = value.scalar.number;
            return true;
        case CP_VALUE_STRING:
        case CP_VALUE_JSON:
            if (value.text == nullptr && value.text_size != 0) {
                error = "borrowed value text pointer is null";
                return false;
            }
            if (value.type == CP_VALUE_JSON) {
                out = JsonText{std::string(value.text == nullptr ? "" : value.text,
                                           value.text_size)};
            } else {
                out = std::string(value.text == nullptr ? "" : value.text, value.text_size);
            }
            return true;
        default:
            error = "unsupported dynamic value type";
            return false;
    }
}

std::optional<cp_value> dynamic_to_cp_value(const Reflection::Value& value) {
    using namespace Corona::Reflection;
    cp_value out{};
    out.type = CP_VALUE_NULL;
    if (value.is_null() || value.is_void()) {
        return out;
    }
    if (const auto* boolean = value.get_if<bool>()) {
        out.type = CP_VALUE_BOOL;
        out.scalar.boolean = *boolean ? 1 : 0;
    } else if (const auto integer = script_integer(value)) {
        out.type = CP_VALUE_INT;
        out.scalar.integer = *integer;
    } else if (const auto number = script_number(value)) {
        out.type = CP_VALUE_DOUBLE;
        out.scalar.number = *number;
    } else if (const auto* text = value.get_if<std::string>()) {
        out.type = CP_VALUE_STRING;
        out.text = text->data();
        out.text_size = text->size();
    } else if (const auto* json = value.get_if<JsonText>()) {
        out.type = CP_VALUE_JSON;
        out.text = json->text.data();
        out.text_size = json->text.size();
    } else {
        return std::nullopt;
    }
    return out;
}

}  // namespace

extern "C" cp_status CP_CALL cp_host_dynamic_call(
    void* plugin_token, const char* name, const cp_value* args, size_t arg_count,
    cp_dynamic_result_fn on_result, void* user) {
    using namespace Corona::Reflection;
    if (token_from(plugin_token) == nullptr) {
        return CP_INVALID_ARGUMENT;
    }
    if (on_result == nullptr) {
        return CP_INVALID_ARGUMENT;
    }
    // A plugin may throw from its callback. Do not retry a notification already delivered.
    auto deliver = [&](cp_status status, const cp_value* value, const char* message) noexcept {
        try {
            on_result(user, status, value, message);
            return CP_OK;
        } catch (...) {
            return CP_INTERNAL;
        }
    };
    if (!name) return deliver(CP_INVALID_ARGUMENT, nullptr, "dynamic function name is required");
    if (arg_count && !args) return deliver(CP_INVALID_ARGUMENT, nullptr, "dynamic arguments are missing");

    try {
        auto& registry = runtime_registry();
        const CallContext script{Source::Script};
        const auto function = registry.find_function(name, script);
        if (!function) {
            const std::string message = "unknown function: " + std::string(name);
            return deliver(CP_NOT_FOUND, nullptr, message.c_str());
        }
        Arguments raw(arg_count);
        for (size_t index = 0; index < arg_count; ++index) {
            std::string error;
            if (!cp_value_to_dynamic(args[index], raw[index], error)) {
                return deliver(CP_INVALID_ARGUMENT, nullptr, error.c_str());
            }
        }
        const auto result = registry.invoke(function->id, raw, script);
        if (!result.ok()) {
            cp_status status = CP_INTERNAL;
            switch (result.code()) {
                case ErrorCode::MissingFunction:
                case ErrorCode::Visibility: status = CP_NOT_FOUND; break;
                case ErrorCode::Argument: status = CP_INVALID_ARGUMENT; break;
                default: break;
            }
            return deliver(status, nullptr, result.error().c_str());
        }
        const auto converted = dynamic_to_cp_value(result.value());
        if (!converted) return deliver(CP_UNSUPPORTED, nullptr, "unsupported script return type");
        return deliver(CP_OK, &*converted, nullptr);
    } catch (const std::exception& error) {
        return deliver(CP_INTERNAL, nullptr, error.what());
    } catch (...) {
        return deliver(CP_INTERNAL, nullptr, "dynamic function callback failed");
    }
}

extern "C" int CP_CALL cp_host_signal_take(
    void* plugin_token, cp_signal_taken_fn on_taken, void* user) {
    if (token_from(plugin_token) == nullptr || on_taken == nullptr) {
        return 0;
    }
    auto request = SignalMailbox::instance().take();
    if (!request.has_value()) {
        return 0;
    }
    on_taken(user, request->id, request->name.c_str(), request->payload.c_str());
    return 1;
}

extern "C" void CP_CALL cp_host_signal_settle(
    void* plugin_token, uint64_t id, int ok, const char* json) {
    if (token_from(plugin_token) == nullptr) {
        return;
    }
    SignalMailbox::instance().settle(id, ok != 0, json == nullptr ? std::string{} : json);
}

extern "C" size_t CP_CALL cp_host_input_drain(
    void* plugin_token, cp_input_event_fn on_event, void* user) {
    if (token_from(plugin_token) == nullptr || on_event == nullptr) {
        return 0;
    }
    const auto events = drain_input_events();
    for (const auto& item : events) {
        cp_input_event event{};
        event.kind = item.kind.c_str();
        event.archive_session = item.archive_session.c_str();
        event.scene_id = item.scene_id.c_str();
        event.camera_id = item.camera_id.c_str();
        event.code = item.code.c_str();
        event.key = item.key.c_str();
        event.modifiers = item.modifiers.c_str();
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

extern "C" void CP_CALL cp_host_set_game_input_mode(void* plugin_token, int mode) {
    if (token_from(plugin_token) == nullptr) {
        return;
    }
    Corona::Host::set_game_input_mode(mode);
}

extern "C" int CP_CALL cp_host_game_input_mode(void* plugin_token) {
    if (token_from(plugin_token) == nullptr) {
        return 0;
    }
    return Corona::Host::game_input_mode();
}

extern "C" void CP_CALL cp_host_request_show_window(void* plugin_token) {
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

        cp_plugin_entry_fn entry = resolve_plugin_entry(module_handle, &module_error);
        if (entry == nullptr) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "' (" + resolved_text + "): " + module_error;
            }
            return false;
        }

        cp_plugin plugin{};
        const cp_status entry_status = entry(CP_ABI_VERSION, &plugin);
        if (entry_status != CP_OK) {
            if (error != nullptr) {
                *error = "plugin '" + config.name + "' (" + resolved_text +
                         ") entry rejected ABI version " +
                         std::to_string(CP_ABI_VERSION) + " (status " +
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

        const cp_status initialize_status =
            plugin.initialize(plugin.state, context->api(), context->token(),
                              context->environment());
        if (initialize_status != CP_OK) {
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
            const cp_status shutdown_status = loaded.plugin.shutdown(
                loaded.plugin.state, loaded.context->api(), loaded.context->token());
            if (shutdown_status != CP_OK) {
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
