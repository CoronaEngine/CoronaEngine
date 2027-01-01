#pragma once

#include <nlohmann/json_fwd.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <string>

namespace Corona::Html {

using RpcEndpoint = std::string (*)();
using ScriptValue = nlohmann::json;
using ScriptBinding = std::function<ScriptValue(std::string_view, const ScriptValue&)>;
using ScriptBindingFactory = ScriptBinding (*)();

// Plugin-local callbacks. The module entry adapts the C service tables.
struct PageBindings {
    std::string file_dialog;
    ScriptBindingFactory reflection = nullptr;
    std::shared_ptr<void> (*subscribe_scene)(std::int64_t, std::function<void(ScriptValue)>) = nullptr;
};

using ScriptExecutor = bool (*)(void (*)());
void configure_script_executor(ScriptExecutor schedule);

// Only this main document can use the configured capabilities. Configure before loading it.
void configure_page_bridge(std::string entry, RpcEndpoint rpc = nullptr,
                           PageBindings bindings = {});
}  // namespace Corona::Html
