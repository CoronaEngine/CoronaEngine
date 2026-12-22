#include <host/editor_bridge/editor_host.h>

#include <services/dynamic_binding/dynamic_binding.h>
#include <services/host_services/signal_mailbox.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace Corona::Host::Editor {
namespace {

using Corona::DynamicBinding::DynamicArgs;
using Corona::DynamicBinding::DynamicCallback;
using Corona::DynamicBinding::DynamicFuncDesc;
using Corona::DynamicBinding::DynamicValue;
using Corona::DynamicBinding::JsonText;
using Corona::DynamicBinding::param;
using Corona::DynamicBinding::ParamSpec;
using Corona::DynamicBinding::register_dynamic_function;
using Corona::DynamicBinding::unregister_dynamic_function;
using Json = nlohmann::json;

std::vector<std::string> g_registered;
bool g_installed = false;

void add_typed(std::string name, std::vector<ParamSpec> params, DynamicCallback callback) {
    const std::string registered_name = name;
    DynamicFuncDesc desc;
    desc.name = std::move(name);
    desc.params = std::move(params);
    desc.callback = std::move(callback);
    if (register_dynamic_function(std::move(desc))) {
        g_registered.push_back(registered_name);
    }
}

// The editor page and the runtime talk through one opaque mailbox: the page posts a name plus
// a JSON payload, the runtime settles a result, the page collects results. No signal name is
// known here, so a new editor feature never adds a function to this table.
DynamicValue do_editor_signal(const DynamicArgs& args) {
    const auto& name = std::get<std::string>(args[0]);
    const auto& payload = std::get<std::string>(args[1]);
    const std::uint64_t id = SignalMailbox::instance().post(name, payload);
    return DynamicValue{static_cast<std::int64_t>(id)};
}

DynamicValue do_editor_results(const DynamicArgs&) {
    Json list = Json::array();
    for (const auto& result : SignalMailbox::instance().drain_results()) {
        list.push_back(Json{{"id", result.id}, {"ok", result.ok}, {"json", result.json}});
    }
    return DynamicValue{JsonText{list.dump()}};
}

}  // namespace

bool register_editor_bridge() {
    if (g_installed) {
        return true;
    }
    g_installed = true;
    add_typed("editor.signal",
        {param<std::string>("name", ""), param<std::string>("payload", "")},
        &do_editor_signal);
    add_typed("editor.results", {}, &do_editor_results);
    return true;
}

void unregister_editor_bridge() {
    for (const std::string& name : g_registered) {
        unregister_dynamic_function(name);
    }
    g_registered.clear();
    g_installed = false;
}

}  // namespace Corona::Host::Editor
