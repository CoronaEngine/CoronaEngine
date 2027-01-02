#include <abi/bindings/data.h>
#include <host/plugin_host/plugin_host.h>

#include <core/engine_extensions.h>
#include <host/plugin_version.h>
#include <horizon/core/logging.h>
#include <kernel/system/system_base.h>
#include <kernel/system/lifecycle_dependencies.h>
#include <abi/reflection/api.h>
#include <services/host_services/host_commands.h>
#include <services/host_services/input_queue.h>
#include <utils/path_utils.h>
#include <utils/runtime_paths.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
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
#    include <unistd.h>
#endif

namespace Corona::Host {

PluginShutdownGuard::PluginShutdownGuard(std::string_view name, std::string_view phase)
    : watchdog_([message = "[PluginHost] " + std::string(name) + " " + std::string(phase) +
                           " timed out after 10 seconds\n"](std::stop_token stop) {
          std::mutex mutex;
          std::unique_lock lock(mutex);
          std::condition_variable_any wake;
          wake.wait_for(lock, stop, std::chrono::seconds(10), [] { return false; });
          if (stop.stop_requested()) return;
          // The stalled thread may hold the logger or the CRT stream lock.
#if defined(_WIN32)
          DWORD written{};
          ::WriteFile(::GetStdHandle(STD_ERROR_HANDLE), message.data(),
                      static_cast<DWORD>(message.size()), &written, nullptr);
          ::TerminateProcess(::GetCurrentProcess(), EXIT_FAILURE);
#else
          (void)::write(STDERR_FILENO, message.data(), message.size());
#endif
          std::_Exit(EXIT_FAILURE);
      }) {}

PluginSession::Call::Call(std::shared_ptr<PluginSession> owner) {
    if (!owner) return;
    std::lock_guard lock(owner->mutex_);
    if (!owner->active) return;
    ++owner->calls_;
    owner_ = std::move(owner);
}

PluginSession::Call::~Call() {
    if (!owner_) return;
    std::lock_guard lock(owner_->mutex_);
    if (--owner_->calls_ == 0) owner_->idle_.notify_all();
}

bool PluginSession::own(const std::shared_ptr<Resource>& resource) {
    std::lock_guard lock(mutex_);
    if (!active) return false;
    owned_.push_back(resource);
    return true;
}

bool PluginSession::track(const std::shared_ptr<Resource>& resource) {
    std::lock_guard lock(mutex_);
    if (!active) return false;
    std::erase_if(resources_, [](const auto& item) { return item.expired(); });
    resources_.push_back(resource);
    return true;
}

void PluginSession::retire() {
    std::vector<std::weak_ptr<Resource>> pending;
    std::vector<std::shared_ptr<Resource>> owned;
    {
        std::unique_lock lock(mutex_);
        active = false;
        if (calls_) {
            PluginShutdownGuard guard(name, "callback drain");
            idle_.wait(lock, [&] { return calls_ == 0; });
        }
        pending.swap(resources_);
        owned.swap(owned_);
    }
    remove_input_reader(this);
    for (auto it = owned.rbegin(); it != owned.rend(); ++it) (*it)->cancel();
    // Destructors and plugin callbacks may call back into the host.
    for (auto it = pending.rbegin(); it != pending.rend(); ++it)
        if (auto resource = it->lock()) resource->cancel();
}

bool PluginSession::fail_startup(std::string message) {
    startup_error = std::move(message);
    active = false;
    // Reject new calls on the entire affected branch before releasing resources.
    std::vector<std::shared_ptr<PluginSession>> pending;
    auto block = [&](auto& visit, PluginSession& current) -> void {
        for (auto& weak : current.consumers) {
            if (auto child = weak.lock(); child && child->active.exchange(false)) {
                visit(visit, *child);
                pending.push_back(std::move(child));
            }
        }
    };
    block(block, *this);
    for (auto& child : pending) child->retire();
    retire();
    return !required_for_startup;
}

// One registry per host. Table storage belongs to the publisher. Plugins
// may borrow only host services or services from declared dependencies.
struct PluginRegistry {
    struct Service {
        std::string owner;
        const void* table;
        std::size_t size;
    };
    std::mutex mutex;
    std::map<std::pair<std::string, std::uint32_t>, Service> services;
    struct Version {
        std::string text;
        std::shared_ptr<PluginSession> session;
    };
    std::map<std::string, Version, std::less<>> versions;

    bool publish(const std::string& owner, const char* name, std::uint32_t version,
                 const void* table, std::size_t size) {
        if (!name || !*name || !version || !table || !size) return false;
        std::lock_guard lock(mutex);
        return services.try_emplace(std::make_pair(name, version), Service{owner, table, size}).second;
    }

    const void* lookup(const char* name, std::uint32_t version, std::size_t size,
                       const std::vector<std::string>* dependencies = nullptr) {
        if (!name || !*name) return nullptr;
        std::lock_guard lock(mutex);
        auto it = services.find({name, version});
        if (it == services.end() || it->second.size < size) return nullptr;
        const auto& owner = it->second.owner;
        if (!owner.empty()) {
            const auto version_it = versions.find(owner);
            if (version_it == versions.end() || !version_it->second.session->active) return nullptr;
        }
        if (dependencies && !owner.empty() &&
            std::ranges::find(*dependencies, owner) == dependencies->end()) return nullptr;
        return it->second.table;
    }

    void remove(const std::string& owner) {
        std::lock_guard lock(mutex);
        std::erase_if(services, [&](const auto& entry) { return entry.second.owner == owner; });
        versions.erase(owner);
    }
};

namespace {
struct PluginProviderBinding;
}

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
    std::vector<std::pair<std::uint32_t, std::string>> systems;
    std::vector<std::shared_ptr<PluginProviderBinding>> bindings;
    PluginRegistry* registry{};
    std::shared_ptr<PluginSession> session = std::make_shared<PluginSession>();
    std::vector<std::string> dependencies;
    const std::thread::id owner = std::this_thread::get_id();
    bool initializing{true};
    // Writers serialize with token retirement. Once published, the message
    // is immutable and only the lifecycle thread consumes the notification.
    std::string failure;
    std::atomic<bool> failure_pending{false};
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

class PluginSystemAdapter final : public Kernel::SystemBase, public Kernel::LifecycleDependencies {
   public:
    PluginSystemAdapter(system_provider provider, void* state, std::string name,
                        std::shared_ptr<PluginSession> session)
        : provider_(provider), state_(state), name_(std::move(name)), session_(std::move(session)) {
        set_target_fps(provider_.target_fps);
    }

    ~PluginSystemAdapter() override {
        if (provider_.destroy != nullptr) {
            PluginShutdownGuard guard(name_, "system.destroy");
            provider_.destroy(state_);
        }
    }

    std::string_view get_name() const override {
        return name_;
    }

    std::span<const std::string> initialize_after() const override {
        return session_->prerequisite_systems;
    }

    int get_priority() const override {
        return provider_.priority;
    }

    bool initialize(Kernel::ISystemContext* context) override {
        (void)context;
        if (!session_->active) {
            skipped_ = true;
            return !session_->required_for_startup;
        }
        if (!provider_.initialize) return true;
        const auto status = provider_.initialize(state_);
        if (status == ABI_OK) return true;
        skipped_ = true;
        return session_->fail_startup("system " + name_ + " initialization failed (status " +
                                      std::to_string(status) + ")");
    }

    void start() override {
        if (!session_->active) return;
        // UI updates are driven exclusively by the owner's presentation pump.
        if (provider_.bit == SYSTEM_UI) Kernel::SystemBase::start_inline();
        else Kernel::SystemBase::start();
    }

    void update() override {
        if (session_->active && provider_.update != nullptr) {
            provider_.update(state_);
        }
    }

    void stop() override {
        if (skipped_ || get_state() == Kernel::SystemState::stopped) return;
        PluginShutdownGuard guard(name_, "system.stop");
        if (provider_.stop != nullptr) {
            provider_.stop(state_);
        }
        if (!provider_.on_stop_timeout) {
            Kernel::SystemBase::stop();
            return;
        }
        constexpr auto timeout = std::chrono::seconds(3);
        if (Kernel::SystemBase::stop_for(timeout)) return;

        // The worker may still access its system, services and executable code.
        // Neither destruction nor detaching the thread is safe at this point.
        std::fprintf(stderr, "[PluginHost] System %s did not stop within %lld seconds\n",
                     name_.c_str(), static_cast<long long>(timeout.count()));
        std::fflush(stderr);
        provider_.on_stop_timeout(state_);
        CFW_LOG_CRITICAL("[PluginHost] System {} shutdown timed out, terminating process", name_);
        CFW_LOG_FLUSH();
#if defined(_WIN32)
        ::TerminateProcess(::GetCurrentProcess(), EXIT_FAILURE);
#endif
        std::_Exit(EXIT_FAILURE);
    }

    void shutdown() override {
        if (!skipped_ && provider_.shutdown != nullptr) {
            PluginShutdownGuard guard(name_, "system.shutdown");
            provider_.shutdown(state_);
        }
    }

    bool active() const { return session_->active; }

    void* raw_state() const {
        return state_;
    }

   private:
    system_provider provider_{};
    void* state_{nullptr};
    std::string name_;
    std::shared_ptr<PluginSession> session_;
    bool skipped_ = false;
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
        provider->header.size < offsetof(system_provider, on_stop_timeout)) {
        return ABI_INVALID_ARGUMENT;
    }
    if (token->owner != std::this_thread::get_id()) return ABI_WRONG_THREAD;
    if (!token->initializing) return ABI_NOT_READY;
    if (provider->bit == SYSTEM_UI && (!provider->pump_update || !provider->pump_is_running))
        return ABI_INVALID_ARGUMENT;
    if (provider->bit != kEngineSystemScript && provider->bit != kEngineSystemUi &&
        provider->bit != kEngineSystemPresentation && provider->bit != kEngineSystemExtension) {
        return ABI_UNSUPPORTED;
    }
    if (provider->bit == SYSTEM_EXTENSION &&
        (provider->pump_update || provider->pump_is_running || provider->pump_stop))
        return ABI_UNSUPPORTED;
    if (provider->name == nullptr || provider->name[0] == '\0' ||
        provider->create == nullptr) {
        return ABI_INVALID_ARGUMENT;
    }

    // Older ABI v7 modules supply only the original prefix. A partially
    // supplied function pointer must never become callable.
    system_provider copy{};
    const auto bytes = provider->header.size >= sizeof(copy) ? sizeof(copy)
                                                            : offsetof(system_provider, on_stop_timeout);
    std::memcpy(&copy, provider, bytes);
    const std::string name(copy.name);
    // The descriptor name is borrowed only for this call. The adapter owns a
    // copy; callbacks keep their original user state.
    copy.name = nullptr;
    auto binding = std::make_shared<PluginProviderBinding>();

    EngineSystemProvider engine_provider;
    engine_provider.bit = copy.bit;
    engine_provider.name = name;
    engine_provider.create = [copy, binding, name, session = token->session]() -> std::shared_ptr<Kernel::ISystem> {
        void* state = copy.create(copy.userdata);
        auto adapter = std::make_shared<PluginSystemAdapter>(copy, state, name, session);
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
            if (adapter != nullptr && adapter->active() && copy.pump_update != nullptr) {
                copy.pump_update(adapter->raw_state());
            }
        };
        engine_provider.pump.is_running = [copy, binding]() {
            auto adapter = adapter_from(binding);
            if (adapter == nullptr || !adapter->active() || copy.pump_is_running == nullptr) {
                return false;
            }
            return copy.pump_is_running(adapter->raw_state()) != 0;
        };
        engine_provider.pump.stop = [copy, binding]() {
            auto adapter = adapter_from(binding);
            if (adapter != nullptr && copy.pump_stop != nullptr) {
                PluginShutdownGuard guard(adapter->get_name(), "pump.stop");
                copy.pump_stop(adapter->raw_state());
            }
        };
    }

    token->bindings.push_back(binding);
    token->systems.emplace_back(copy.bit, name);
    if (!register_engine_system_provider(std::move(engine_provider))) {
        token->bindings.pop_back();
        token->systems.pop_back();
        return ABI_INVALID_ARGUMENT;
    }
    return ABI_OK;
}

extern "C" const reflection_api* ABI_CALL host_get_reflection_api(
    void* plugin_token, uint32_t version) {
    if (!token_from(plugin_token) || version != ABI_VERSION) return nullptr;
    try {
        return install_script_api() ? Reflection::api(version) : nullptr;
    } catch (...) {
        return nullptr;
    }
}

extern "C" void ABI_CALL host_get_input_stats(void* token, input_queue_stats* output) {
    auto owner = plugin_session(token);
    PluginSession::Call call(owner);
    if (!call || !output) return;
    const auto s = Corona::Host::input_stats(owner.get());
    *output = {s.capacity, s.queue_size, s.queue_peak, s.events_received, s.events_processed,
               s.events_merged, s.events_dropped, s.overflow_resets, s.latency_ms};
}

extern "C" size_t ABI_CALL host_input_drain(
    void* plugin_token, input_event_fn on_event, void* user) {
    auto owner = plugin_session(plugin_token);
    PluginSession::Call call(owner);
    if (!call || on_event == nullptr) {
        return 0;
    }
    const auto events = drain_input_events(owner.get());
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
    PluginSession::Call call(plugin_session(plugin_token));
    if (call) Corona::Host::set_game_input_mode(mode);
}

extern "C" void ABI_CALL host_set_game_text_input(void* plugin_token, int enabled) {
    PluginSession::Call call(plugin_session(plugin_token));
    if (call) Corona::Host::set_game_text_input(enabled != 0);
}

extern "C" void ABI_CALL host_set_game_mouse(void* token, const game_mouse_settings* s) {
    PluginSession::Call call(plugin_session(token));
    if (!call || !s || !s->cursor) return;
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
    PluginSession::Call call(plugin_session(token));
    if (call) Corona::Host::warp_game_mouse(x, y);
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

extern "C" abi_status ABI_CALL host_register_service(void* key, const char* name,
        std::uint32_t version, const void* table, std::size_t size) {
    auto* token = token_from(key);
    if (!token || !token->registry) return ABI_INVALID_ARGUMENT;
    if (token->owner != std::this_thread::get_id()) return ABI_WRONG_THREAD;
    if (!token->initializing) return ABI_NOT_READY;
    try {
        return token->registry->publish(token->name, name, version, table, size)
                   ? ABI_OK : ABI_INVALID_ARGUMENT;
    } catch (...) {
        return ABI_INTERNAL;
    }
}

extern "C" const void* ABI_CALL host_get_service(void* key, const char* name,
        std::uint32_t version, std::size_t size) {
    auto* token = token_from(key);
    if (!token || !token->registry) return nullptr;
    try {
        return token->registry->lookup(name, version, size, &token->dependencies);
    } catch (...) {
        return nullptr;
    }
}

extern "C" const char* ABI_CALL host_plugin_version(void* key, const char* name) {
    auto* token = token_from(key);
    if (!token || !token->registry || !name) return nullptr;
    auto& registry = *token->registry;
    std::lock_guard lock(registry.mutex);
    const auto it = registry.versions.find(name);
    return it == registry.versions.end() || !it->second.session->active ? nullptr : it->second.text.c_str();
}

extern "C" abi_status ABI_CALL host_report_failure(void* key, const char* message) noexcept {
    if (!key || !message || !*message) return ABI_INVALID_ARGUMENT;
    try {
        std::lock_guard lock(token_registry_mutex());
        auto* token = static_cast<PluginHostToken*>(key);
        if (!live_tokens().contains(token)) return ABI_INVALID_ARGUMENT;
        if (!token->registry) return ABI_NOT_READY;
        if (token->failure.empty()) {
            token->failure = message;
            token->failure_pending.store(true, std::memory_order_release);
        }
        return ABI_OK;
    } catch (...) {
        return ABI_INTERNAL;
    }
}

std::shared_ptr<PluginSession> plugin_session(void* key, bool initializing) {
    std::lock_guard lock(token_registry_mutex());
    auto* token = static_cast<PluginHostToken*>(key);
    if (!live_tokens().contains(token)) return nullptr;
    if (initializing && (token->owner != std::this_thread::get_id() || !token->initializing)) return nullptr;
    return token->session;
}

PluginContext::PluginContext(std::string name) : token_(std::make_unique<PluginHostToken>()) {
    token_->session->name = name;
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
    token_->api.register_service = &host_register_service;
    token_->api.get_service = &host_get_service;
    token_->api.plugin_version = &host_plugin_version;
    token_->api.report_failure = &host_report_failure;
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
    token_->session->retire();
    if (token_->registry) token_->registry->remove(token_->name);
    for (const auto& [bit, name] : token_->systems) {
        (void)unregister_engine_system_provider(bit, name);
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
    if (!token_->options.is_object()) throw std::invalid_argument("plugin options must be an object");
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

// Keep one process reference per validated module. Do not hold the cache
// mutex across loader callbacks, entry points or plugin initialization.
struct ModuleCache {
    std::mutex mutex;
    std::map<std::filesystem::path, void*> modules;
#if defined(_WIN32)
    std::map<std::filesystem::path, DLL_DIRECTORY_COOKIE> directories;
#endif
};

struct ModuleLease {
    void* handle{};
    ~ModuleLease() {
        if (!handle) return;
#if defined(_WIN32)
        FreeLibrary(static_cast<HMODULE>(handle));
#else
        dlclose(handle);
#endif
    }
};

ModuleCache& module_cache() {
    static ModuleCache cache;
    return cache;
}

void* acquire_module(const std::filesystem::path& path, ModuleLease& lease, std::string* error) {
    auto& cache = module_cache();
    {
        std::lock_guard lock(cache.mutex);
        if (auto it = cache.modules.find(path); it != cache.modules.end()) return it->second;
    }
    lease.handle = load_plugin_module(path, error);
    return lease.handle;
}

bool pin_module(const std::filesystem::path& path, ModuleLease& lease, std::string* error) {
    if (!lease.handle) return true;
    auto& cache = module_cache();
    std::lock_guard lock(cache.mutex);
#if defined(_WIN32)
    auto directory = path.parent_path();
    auto [dir, inserted] = cache.directories.try_emplace(directory, nullptr);
    if (inserted && !(dir->second = AddDllDirectory(directory.c_str()))) {
        const auto code = GetLastError();
        cache.directories.erase(dir);
        *error = "cannot register plugin DLL directory: " + std::to_string(code);
        return false;
    }
#endif
    if (cache.modules.emplace(path, lease.handle).second) lease.handle = nullptr;
    return true;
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

    PluginRegistry registry;
    std::map<std::string, PluginInfo, std::less<>> info;
    std::vector<LoadedPlugin> loaded;
    std::vector<std::string> config_order;
    std::shared_ptr<PluginSession> initializing;
};

PluginHost::PluginHost() : impl_(std::make_unique<Impl>()) { publish_plugin_reflection(*this); }

PluginHost::~PluginHost() {
    shutdown();
}

bool PluginHost::load(const std::vector<Corona::Startup::PluginConfig>& plugins,
                      std::string* error) {
    std::string local_error;
    if (!error) error = &local_error;
    error->clear();
    if (!impl_->loaded.empty()) {
        if (error) *error = "plugins already loaded; shutdown before a new session";
        return false;
    }
    auto& info = impl_->info;
    info.clear();
    impl_->config_order.clear();
    auto fail = [&](const std::string& name, const std::string& message) {
        if (error) *error = "plugin '" + name + "': " + message;
        if (info.contains(name)) {
            info.at(name).state = PluginState::Failed;
            info.at(name).error = *error;
        }
        return false;
    };

    // Validate the whole graph before executing any module code. Break ties by
    // configuration order so independent plugins keep deterministic startup.
    std::map<std::string, std::size_t> indices;
    for (std::size_t i = 0; i < plugins.size(); ++i) {
        const auto& config = plugins[i];
        if (config.name.empty() || !indices.emplace(config.name, i).second)
            return fail(config.name, "empty or duplicate name");
        impl_->config_order.push_back(config.name);
        auto& record = info[config.name];
        record.name = config.name;
        record.state = config.enabled ? PluginState::Pending : PluginState::Disabled;
        record.required = config.required;
        record.dependencies = config.dependencies;
    }
    std::vector<std::vector<std::size_t>> consumers(plugins.size());
    std::vector<std::size_t> remaining(plugins.size());
    std::set<std::size_t> ready;
    for (std::size_t i = 0; i < plugins.size(); ++i) {
        const auto& config = plugins[i];
        if (!config.enabled) continue;
        std::unordered_set<std::string> unique;
        for (const auto& dep : config.dependencies) {
            if (!unique.insert(dep).second) return fail(config.name, "duplicate dependency " + dep);
            const auto it = indices.find(dep);
            if (it == indices.end() || !plugins[it->second].enabled) {
                auto& record = info.at(config.name);
                record.state = PluginState::Blocked;
                record.error = (it == indices.end() ? "missing dependency " : "disabled dependency ") + dep;
                continue;
            }
            consumers[it->second].push_back(i);
            ++remaining[i];
        }
        for (const auto& [dep, constraint] : config.dependency_versions)
            if (!unique.contains(dep) || !Startup::valid_plugin_constraint(constraint))
                return fail(config.name, "invalid dependency version for " + dep);
        if (!remaining[i]) ready.insert(i);
    }
    std::vector<std::size_t> order;
    while (!ready.empty()) {
        const auto index = *ready.begin();
        ready.erase(ready.begin());
        order.push_back(index);
        for (auto next : consumers[index]) {
            if (--remaining[next] == 0) ready.insert(next);
        }
    }
    auto blocked = [&](PluginInfo& record) {
        if (record.state == PluginState::Pending) {
            for (const auto& dep : record.dependencies) {
                const auto& provider = info.at(dep);
                if (provider.state != PluginState::Blocked && provider.state != PluginState::Failed) continue;
                record.state = PluginState::Blocked;
                record.error = "unavailable dependency " + dep;
                break;
            }
        }
        return record.state == PluginState::Blocked;
    };
    auto fatal = [&](const PluginInfo& record) {
        if (!record.required.value_or(true)) return false;
        *error = "plugin '" + record.name + "': " + record.error;
        return true;
    };
    // Nodes left by Kahn's algorithm are cycles or downstream from a cycle.
    for (std::size_t i = 0; i < remaining.size(); ++i) {
        if (!remaining[i]) continue;
        auto& record = info.at(plugins[i].name);
        record.state = PluginState::Blocked;
        record.error = "dependency cycle in startup graph";
        if (fatal(record)) return false;
    }
    // Resolve all statically unavailable branches before executing module code.
    for (auto index : order) {
        auto& record = info.at(plugins[index].name);
        if (blocked(record) && fatal(record)) return false;
    }

    impl_->loaded.reserve(order.size());
    for (auto index : order) {
        const auto& config = plugins[index];
        auto& status = info.at(config.name);
        if (!blocked(status)) {
            for (const auto& [dep, constraint] : config.dependency_versions) {
                const auto& version = info.at(dep).version;
                if (Startup::matches_plugin_version(version, constraint)) continue;
                status.state = PluginState::Blocked;
                status.error = "requires " + dep + " " + constraint + ", found " + version;
                break;
            }
        }
        if (status.state == PluginState::Blocked) {
            if (!fatal(status)) continue;
            shutdown();
            return false;
        }
        std::string message;
        bool loaded = false;
        try {
            loaded = load_one(config, &message);
        } catch (const std::exception& exception) {
            message = "plugin '" + config.name + "': " + exception.what();
        }
        if (loaded) {
            auto& token = *impl_->loaded.back().context->token_;
            auto& registry = impl_->registry;
            std::lock_guard lock(registry.mutex);
            registry.versions.emplace(config.name, PluginRegistry::Version{status.version, token.session});
            for (const auto& dep : config.dependencies)
                registry.versions.at(dep).session->consumers.push_back(token.session);
            for (const auto& [key, service] : registry.services) {
                if (service.owner == config.name)
                    status.services.push_back({key.first, key.second, service.size});
            }
            status.state = PluginState::Active;
            continue;
        }
        status.state = PluginState::Failed;
        status.error = message;
        if (config.required.value_or(true)) {
            *error = message;
            shutdown();
            return false;
        }
    }
    // Carry ordering through service-only plugins as well. The load order is
    // topological, so each provider's transitive system set is already known.
    std::map<std::string, std::set<std::string>> systems;
    for (const auto& loaded : impl_->loaded) {
        auto& token = *loaded.context->token_;
        auto& names = systems[token.name];
        for (const auto& dep : token.dependencies) {
            const auto& inherited = systems.at(dep);
            names.insert(inherited.begin(), inherited.end());
        }
        token.session->prerequisite_systems.assign(names.begin(), names.end());
        for (const auto& [bit, name] : token.systems) names.insert(name);
    }
    // Mandatory consumers also need all their providers during system startup.
    for (auto it = impl_->loaded.rbegin(); it != impl_->loaded.rend(); ++it) {
        auto& token = *it->context->token_;
        if (token.session->required_for_startup) {
            for (const auto& name : token.dependencies)
                impl_->registry.versions.at(name).session->required_for_startup = true;
        }
    }
    return true;
}

bool PluginHost::load_one(const Corona::Startup::PluginConfig& config, std::string* error) {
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
    const auto canonical = std::filesystem::canonical(resolved);
    ModuleLease lease;
    void* module_handle = acquire_module(canonical, lease, &module_error);
    if (module_handle == nullptr) {
        if (error != nullptr) {
            *error = "plugin '" + config.name + "': " + module_error;
        }
        return false;
    }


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

    // After initialize is entered, even a failed module can own deferred
    // code. Only release unvalidated or duplicate loader references.
    if (!pin_module(canonical, lease, &module_error)) {
        *error = "plugin '" + config.name + "': " + module_error;
        return false;
    }
    auto context = std::make_unique<PluginContext>(config.name);
    context->token_->registry = &impl_->registry;
    context->token_->session->name = config.name;
    context->token_->dependencies = config.dependencies;
    const auto resolved_directory = resolved.parent_path();
    const auto executable_directory = Corona::Utils::executable_directory();
    context->set_environment(Corona::Utils::path_to_utf8(executable_directory),
                             Corona::Utils::path_to_utf8(executable_directory),
                             Corona::Utils::path_to_utf8(Corona::Utils::editor_directory()),
                             Corona::Utils::path_to_utf8(resolved_directory),
                             config.options);

    impl_->info.at(config.name).version = plugin.version;
    context->token_->session->required_for_startup = config.required.value_or(true);
    const auto initialize_status = [&] {
        impl_->initializing = context->token_->session;
        struct Reset {
            std::shared_ptr<PluginSession>& slot;
            ~Reset() { slot.reset(); }
        } reset{impl_->initializing};
        return plugin.initialize(plugin.state, context->api(), context->token(), context->environment());
    }();
    context->token_->initializing = false;
    if (initialize_status != ABI_OK) {
        if (error != nullptr) {
            *error = "plugin '" + config.name + "' (" + resolved_text +
                     ") initialize failed (status " +
                     std::to_string(initialize_status) + ")";
        }
        return false;
    }

    auto& status = impl_->info.at(config.name);
    for (const auto& system : context->token_->systems) status.systems |= system.first;
    Impl::LoadedPlugin loaded;
    loaded.context = std::move(context);
    loaded.plugin = plugin;
    impl_->loaded.push_back(std::move(loaded));
    return true;
}

std::shared_ptr<PluginSession> PluginHost::initializing_session() const {
    return impl_->initializing;
}

std::vector<PluginInfo> PluginHost::plugins() const {
    std::vector<PluginInfo> records;
    records.reserve(impl_->config_order.size());
    for (const auto& name : impl_->config_order) records.push_back(impl_->info.at(name));
    return records;
}

bool PluginHost::has_system(std::uint32_t systems) const {
    std::uint32_t available = 0;
    for (const auto& plugin : impl_->loaded) {
        const auto& token = *plugin.context->token_;
        if (token.session->active) available |= impl_->info.at(token.name).systems;
    }
    return systems && (available & systems) == systems;
}

std::vector<PluginFailure> PluginHost::take_failures() {
    std::vector<PluginFailure> failures;
    collect_failures(&failures);
    return failures;
}

void PluginHost::collect_failures(std::vector<PluginFailure>* output) {
    // Load order is topological. Once a provider fails, all downstream
    // consumers see its terminal state in the same pass, even for diamonds.
    std::vector<PluginHostToken*> affected;
    for (const auto& loaded : impl_->loaded) {
        auto& token = *loaded.context->token_;
        const bool reported = token.failure_pending.load(std::memory_order_acquire);
        if (!reported && affected.empty() && token.session->startup_error.empty()) continue;
        if (reported) token.failure_pending.store(false, std::memory_order_relaxed);
        auto& status = impl_->info.at(token.name);
        if (status.state != PluginState::Active) continue;
        if (reported || !token.session->startup_error.empty()) {
            status.state = PluginState::Failed;
            status.error = reported ? token.failure : token.session->startup_error;
        } else {
            for (const auto& dep : status.dependencies) {
                if (impl_->info.at(dep).state == PluginState::Active) continue;
                status.state = PluginState::Blocked;
                status.error = "unavailable dependency " + dep;
                break;
            }
            if (status.state == PluginState::Active) continue;
        }
        token.session->active = false;
        affected.push_back(&token);
        if (output) output->push_back({token.name, status.error, status.systems,
                                       status.required.value_or(false)});
    }
    // A dependent may already be inside update() with a borrowed service.
    // Stop consumers first. Module storage stays live until normal shutdown.
    for (auto it = affected.rbegin(); it != affected.rend(); ++it) {
        (*it)->session->retire();
        for (const auto& binding : (*it)->bindings) {
            if (auto adapter = adapter_from(binding)) {
                const auto state = adapter->get_state();
                if (state == Kernel::SystemState::running || state == Kernel::SystemState::paused)
                    adapter->stop();
            }
        }
    }
}

bool PluginHost::shutdown(std::uint32_t required_systems) {
    if (!impl_) return true;
    bool success = true;
    std::vector<PluginFailure> pending;
    collect_failures(&pending);
    // A game can require a provider even when the configuration marks it
    // optional. Carry that requirement to its dependencies before teardown.
    std::set<std::string> required;
    for (auto it = impl_->loaded.rbegin(); it != impl_->loaded.rend(); ++it) {
        const auto& status = impl_->info.at(it->context->name());
        if (status.required.value_or(true) || (status.systems & required_systems) ||
            required.contains(status.name)) {
            required.insert(status.name);
            required.insert(status.dependencies.begin(), status.dependencies.end());
        }
    }
    for (const auto& failure : pending) {
        CFW_LOG_ERROR("[Plugin:{}] failure before shutdown: {}", failure.name, failure.message);
        if (required.contains(failure.name)) success = false;
    }
    // Destroy each context immediately after its callback, while all of its
    // dependencies are still available.
    while (!impl_->loaded.empty()) {
        auto& loaded = impl_->loaded.back();
        auto& status = impl_->info.at(loaded.context->name());
        abi_status shutdown_status = ABI_OK;
        loaded.context->token_->session->retire();
        if (loaded.plugin.shutdown != nullptr) {
            PluginShutdownGuard guard(status.name, "plugin.shutdown");
            shutdown_status = loaded.plugin.shutdown(
                loaded.plugin.state, loaded.context->api(), loaded.context->token());
            if (shutdown_status != ABI_OK) {
                CFW_LOG_ERROR("[Plugin:{}] shutdown failed (status {})",
                              loaded.context->name(), shutdown_status);
            }
        }
        // A custom host may shut down without a final poll. At this point
        // the plugin has joined all reporters and its message is immutable.
        auto& token = *loaded.context->token_;
        const bool reported = token.failure_pending.load(std::memory_order_acquire);
        if (reported) {
            CFW_LOG_ERROR("[Plugin:{}] failure during shutdown: {}", token.name, token.failure);
            if (status.error.empty()) status.error = std::move(token.failure);
        }
        if ((reported || shutdown_status != ABI_OK) && required.contains(token.name))
            success = false;
        if (shutdown_status != ABI_OK && status.error.empty())
            status.error = "shutdown failed (status " + std::to_string(shutdown_status) + ")";
        if (status.state == PluginState::Active)
            status.state = status.error.empty() ? PluginState::Stopped : PluginState::Failed;
        impl_->loaded.pop_back();
    }
    return success;
}

const PluginInfo* PluginHost::find_plugin(std::string_view name) const {
    const auto it = impl_->info.find(name);
    return it == impl_->info.end() ? nullptr : &it->second;
}

bool PluginHost::provide_service(const char* name, std::uint32_t version,
                                 const void* table, std::size_t size) {
    return impl_->loaded.empty() && impl_->registry.publish({}, name, version, table, size);
}

const void* PluginHost::get_service(const char* name, std::uint32_t version, std::size_t size) const {
    return impl_->registry.lookup(name, version, size);
}

std::size_t PluginHost::plugin_count() const {
    return impl_ == nullptr ? 0 : impl_->loaded.size();
}

}  // namespace Corona::Host
