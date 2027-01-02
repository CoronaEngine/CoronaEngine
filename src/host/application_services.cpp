#include <host/application_services.h>
#include <concurrency/thread_pool.h>
#include <abi/services/application.h>
#include <host/game_launch.h>
#include <host/plugin_host/plugin_host.h>
#include <nlohmann/json.hpp>
#include <memory>
#include <mutex>
#include <abi/services/script.h>

namespace Corona::Host {
namespace {
PageBindings editor;
std::string entry;
std::mutex rpc_mutex;
std::string rpc_address;

abi_status ABI_CALL publish_endpoint(const char* address) noexcept {
    if (!address) return ABI_INVALID_ARGUMENT;
    try {
        std::lock_guard lock(rpc_mutex);
        rpc_address = address;
        return ABI_OK;
    } catch (...) { return ABI_INTERNAL; }
}

const char* ABI_CALL endpoint() noexcept {
    try {
        thread_local std::string address;
        std::lock_guard lock(rpc_mutex);
        address = rpc_address;
        return address.c_str();
    } catch (...) { return ""; }
}
void* ABI_CALL open_session() noexcept {
    try { return new ScriptBinding(editor.reflection()); }
    catch (...) { return nullptr; }
}
void ABI_CALL close_session(void* session) { delete static_cast<ScriptBinding*>(session); }

abi_status ABI_CALL invoke(void* session, const char* op, const char* params,
                            corona_json_fn result, void* user) noexcept {
    if (!session || !op || !params || !result) return ABI_INVALID_ARGUMENT;
    try {
        auto value = (*static_cast<ScriptBinding*>(session))(op, ScriptValue::parse(params));
        result(user, value.dump().c_str());
        return ABI_OK;
    } catch (const std::exception& e) {
        result(user, e.what());
    } catch (...) {
        result(user, "Editor operation failed");
    }
    return ABI_IO_ERROR;
}

using Watch = std::shared_ptr<void>;
struct Listener {
    void* user;
    void (ABI_CALL* release)(void*) = nullptr;
    ~Listener() { if (release) release(user); }
};
void* ABI_CALL subscribe(int64_t scene, corona_json_fn notify, void* user,
                         void (ABI_CALL* release)(void*)) noexcept {
    if (!notify || !release || !editor.subscribe_scene) return nullptr;
    try {
        auto listener = std::make_shared<Listener>();
        listener->user = user;
        auto watch = editor.subscribe_scene(scene, [listener, notify](ScriptValue value) {
            try { notify(listener->user, value.dump().c_str()); } catch (...) {}
        });
        if (!watch) return nullptr;
        auto* handle = new Watch(std::move(watch));
        listener->release = release;
        return handle;
    } catch (...) { return nullptr; }
}
int ABI_CALL post_background(void (ABI_CALL* task)(void)) noexcept {
    if (!task) return 0;
    try {
        return Concurrency::ThreadPool::instance().submit_void(Concurrency::TaskClass::Background, [task] { task(); });
    } catch (...) { return 0; }
}
void ABI_CALL unsubscribe(void* subscription) { delete static_cast<Watch*>(subscription); }

struct SceneWatch final : PluginSession::Resource {
    Watch watch;
    std::shared_ptr<Listener> listener;
    void cancel() noexcept override {
        watch.reset();
        listener.reset();
    }
};

using OwnedWatch = std::shared_ptr<SceneWatch>;
void* ABI_CALL subscribe_owned(void* token, int64_t scene, corona_json_fn notify, void* user,
                               void (ABI_CALL* release)(void*)) noexcept {
    if (!notify || !release || !editor.subscribe_scene) return nullptr;
    try {
        auto owner = plugin_session(token);
        PluginSession::Call call(owner);
        if (!call) return nullptr;
        auto resource = std::make_shared<SceneWatch>();
        auto handle = std::make_unique<OwnedWatch>(resource);
        resource->listener = std::make_shared<Listener>();
        resource->listener->user = user;
        resource->watch = editor.subscribe_scene(scene,
            [owner, notify, ref = std::weak_ptr(resource->listener)](ScriptValue value) {
                PluginSession::Call guard(owner);
                if (!guard) return;
                if (auto listener = ref.lock()) {
                    try { notify(listener->user, value.dump().c_str()); } catch (...) {}
                }
            });
        if (!resource->watch || !owner->track(resource)) return nullptr;
        resource->listener->release = release;
        return handle.release();
    } catch (...) { return nullptr; }
}

void ABI_CALL unsubscribe_owned(void* handle) { delete static_cast<OwnedWatch*>(handle); }
int ABI_CALL post_owned(void* token, void (ABI_CALL* task)(void)) noexcept {
    if (!task) return 0;
    try {
        auto owner = plugin_session(token);
        if (!owner || !owner->active) return 0;
        return Concurrency::ThreadPool::instance().submit_void(Concurrency::TaskClass::Background, [owner, task] {
            PluginSession::Call call(owner);
            if (call) task();
        });
    } catch (...) { return 0; }
}
}  // namespace

bool publish_application_services(PluginHost& host, int argc, char** argv, PageBindings bindings) {
    const auto path = GameLaunch::frontend_index_path();
    std::error_code ec;
    entry = std::filesystem::is_regular_file(path, ec) ? Utils::path_to_utf8(path) : "";
    static const corona_ui_rpc_api rpc{publish_endpoint};
    if (publish_endpoint("") != ABI_OK ||
        !host.provide_service(CORONA_UI_RPC_SERVICE, 1, &rpc, sizeof(rpc))) return false;
    static corona_application_api app;
    app = {argc, argv, entry.c_str(), endpoint};
    if (!host.provide_service(CORONA_APPLICATION_SERVICE, 1, &app, sizeof(app))) return false;
    if (!GameLaunch::game_project_directory().empty() || !bindings.reflection) return true;
    editor = std::move(bindings);
    static corona_editor_api api;
    api = {editor.file_dialog.c_str(), open_session, close_session, invoke, subscribe, unsubscribe, post_background,
           subscribe_owned, unsubscribe_owned, post_owned};
    return host.provide_service(CORONA_EDITOR_SERVICE, 1, &api, sizeof(api));
}
}  // namespace Corona::Host
