#include <host/editor_reflection.h>
#include <services/reflection/registry.h>
#include <host/host_modules.h>
#include <host/plugin_host/plugin_host.h>

#include <reflection/registration.h>
#include <reflection/objects.h>
#include <scene_events.h>
#include <nlohmann/json.hpp>

#include <string>
#include <utility>

namespace Corona::Host {
namespace {

PluginHost& process_plugin_host() {
    static PluginHost host;
    return host;
}

}  // namespace

bool register_modules(std::string* error, bool presentation) {
    auto& registry = Reflection::runtime_registry();
    if (!Corona::Sdk::SceneReflection::install(registry)) {
        if (error) *error = "scene reflection registration failed";
        return false;
    }
    if (!presentation) return true;
    PageBindings page;
#if CORONA_ENABLE_CEF && CORONA_ENABLE_UI
    page.file_dialog = "editor.pick_path";
    page.reflection = &editor_reflection;
    page.subscribe_scene = [](std::int64_t id, std::function<void(ScriptValue)> post) -> std::shared_ptr<void> {
        auto entry = Sdk::SceneReflection::get_scene(id).lock();
        if (!entry) return {};
        return Sdk::subscribe_scene(entry->scene, [post = std::move(post)](const Sdk::SceneChanges& batch) {
            auto events = ScriptValue::array();
            for (const auto& change : batch.events) {
                events.push_back({{"sequence", change.sequence}, {"revision", change.revision},
                                  {"kind", change.kind}, {"guid", change.guid},
                                  {"property", change.property}, {"operation_id", change.operation_id}});
            }
            post({{"sequence", batch.sequence}, {"reset_required", batch.reset_required},
                  {"events", std::move(events)}});
        });
    };
#endif
    if (!register_presentation_modules(error, std::move(page))) {
        Corona::Sdk::SceneReflection::uninstall();
        return false;
    }
    return true;
}

bool load_plugins(const Corona::Startup::StartupConfig& config, std::string* error) {
    return process_plugin_host().load(config.plugins, error);
}

void shutdown_plugins() {
    process_plugin_host().shutdown();
    Reflection::runtime_registry().close();
    Corona::Sdk::SceneReflection::uninstall();
}

}  // namespace Corona::Host
