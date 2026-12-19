#include "editor_bridge.h"

#include <dynamic_binding/dynamic_binding.h>
#include <editor_host/editor_signal.h>
#include <horizon/core/logging.h>
#include <host_signals.h>

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Corona::Host::EditorBridge {
namespace {

using Corona::DynamicBinding::DynamicArgs;
using Corona::DynamicBinding::DynamicCallback;
using Corona::DynamicBinding::DynamicFuncDesc;
using Corona::DynamicBinding::DynamicValue;
using Corona::DynamicBinding::JsonText;
using Corona::DynamicBinding::ParamSpec;
using Corona::DynamicBinding::register_dynamic_function;
using Corona::DynamicBinding::unregister_dynamic_function;

std::vector<std::string> g_registered;

void add(std::string name, std::vector<ParamSpec> params, DynamicCallback callback) {
    const std::string registered_name = name;
    DynamicFuncDesc desc;
    desc.name = std::move(name);
    desc.params = std::move(params);
    desc.callback = std::move(callback);
    if (register_dynamic_function(std::move(desc))) {
        g_registered.push_back(registered_name);
    }
}

std::optional<Corona::Host::PendingSignal> take_host_signal() {
    auto request = Corona::Editor::SignalMailbox::instance().take();
    if (!request) return std::nullopt;
    return Corona::Host::PendingSignal{request->id, std::move(request->name),
                                       std::move(request->payload)};
}

void settle_host_signal(std::uint64_t id, bool ok, const std::string& json) {
    Corona::Editor::SignalMailbox::instance().settle(id, ok, json);
}

// The editor page and the host Python service talk through one opaque mailbox: the page posts
// a name plus a JSON payload, the service settles a result, the page collects results. No
// signal name is known here, so a new editor feature never adds a function to this table.
DynamicValue do_editor_signal(const DynamicArgs& args) {
    const std::string& name = std::get<std::string>(args[0]);
    const std::string& payload = std::get<std::string>(args[1]);
    const std::uint64_t id = Corona::Editor::SignalMailbox::instance().post(name, payload);
    CFW_LOG_INFO("[Bridge] editor.signal name={} id={} payload={}B mailbox={}",
                 name, id, payload.size(),
                 reinterpret_cast<std::uintptr_t>(&Corona::Editor::SignalMailbox::instance()));
    return DynamicValue{static_cast<std::int64_t>(id)};
}

DynamicValue do_editor_results(const DynamicArgs&) {
    nlohmann::json list = nlohmann::json::array();
    for (const auto& result : Corona::Editor::SignalMailbox::instance().drain_results()) {
        list.push_back({});
        auto& entry = list.back();
        entry["id"] = result.id;
        entry["ok"] = result.ok;
        entry["json"] = result.json;
    }
    return DynamicValue{JsonText{list.dump()}};
}

}  // namespace

void install() {
    static bool installed = false;
    if (installed) {
        return;
    }
    installed = true;

    // The embedded Python host needs the host-owned editor mailbox through this callback
    // boundary. The mailbox itself never enters the engine target.
    Corona::Host::set_signal_callbacks(
        Corona::Host::SignalCallbacks{&take_host_signal, &settle_host_signal});

    add("editor.signal",
        {Corona::DynamicBinding::param<std::string>("name", ""),
         Corona::DynamicBinding::param<std::string>("payload", "")},
        &do_editor_signal);
    add("editor.results", {}, &do_editor_results);
}

void uninstall() {
    for (const std::string& name : g_registered) {
        unregister_dynamic_function(name);
    }
    g_registered.clear();
}

}  // namespace Corona::Host::EditorBridge
