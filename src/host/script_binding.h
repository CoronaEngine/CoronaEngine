#pragma once

#include <nlohmann/json_fwd.hpp>

#include <functional>
#include <memory>
#include <cstdint>
#include <string>
#include <string_view>

namespace Corona::Host {
// A factory creates an isolated session for one document. Calls are serialized
// on the script worker. No browser handles or native object pointers cross it.
using ScriptValue = nlohmann::json;
using ScriptBinding = std::function<ScriptValue(std::string_view, const ScriptValue&)>;
using ScriptBindingFactory = ScriptBinding (*)();

struct PageBindings {
    std::string file_dialog;
    ScriptBindingFactory reflection = nullptr;
    std::shared_ptr<void> (*subscribe_scene)(std::int64_t, std::function<void(ScriptValue)>) = nullptr;
};
}  // namespace Corona::Host
