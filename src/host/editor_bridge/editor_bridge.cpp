#include <host/editor_bridge/editor_host.h>

#include <services/reflection/reflection.h>
#include <services/host_services/signal_mailbox.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <utility>

namespace Corona::Host::Editor {
namespace {

using Reflection::JsonText;
using Json = nlohmann::json;

Reflection::RegistrationResult g_owner;

// The editor page and the runtime talk through one opaque mailbox: the page posts a name plus
// a JSON payload, the runtime settles a result, the page collects results. No signal name is
// known here, so a new editor feature never adds a function to this table.
std::int64_t do_editor_signal(const std::string& name, const std::string& payload) {
    return static_cast<std::int64_t>(SignalMailbox::instance().post(name, payload));
}

JsonText do_editor_results() {
    Json list = Json::array();
    for (const auto& result : SignalMailbox::instance().drain_results()) {
        list.push_back(Json{{"id", result.id}, {"ok", result.ok}, {"json", result.json}});
    }
    return JsonText{list.dump()};
}

}  // namespace

bool register_editor_bridge() { return register_editor_bridge(Reflection::runtime_registry()); }

bool register_editor_bridge(Reflection::Registry& registry) {
    if (g_owner.ok()) {
        return false;
    }
    Reflection::Registration batch;
    batch.function("editor.signal", &do_editor_signal)
        .param("name", std::string{})
        .param("payload", std::string{})
        .expose_to_scripts();
    batch.function("editor.results", &do_editor_results).expose_to_scripts();

    g_owner = registry.commit(std::move(batch));
    return g_owner.ok();
}

void unregister_editor_bridge() { g_owner.reset(); }

}  // namespace Corona::Host::Editor
