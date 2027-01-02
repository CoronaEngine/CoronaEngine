#pragma once

#include <CoronaEngineC.h>
#include <host/script_binding.h>

#include <compare>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace Corona::Host::JavaScript {
using Names = std::set<std::string, std::less<>>;

struct Members {
    Names properties;
    Names methods;
};

// A host may translate a selection into an allowed global lookup followed
// by member lookups. Ordinary object references need no resolver.
struct Lookup {
    std::string function;
    uint32_t id;
    auto operator<=>(const Lookup&) const = default;
};

using ReadProperty = std::function<ScriptValue(std::string_view)>;
struct Policy {
    Names globals;
    std::map<std::string, Members, std::less<>> objects;
    // Opt in by type. Explicit member lists above remain restrictive.
    Names reflected_objects;
    std::vector<Lookup> (*resolve)(const ScriptValue&) = nullptr;
    void (*validate_write)(std::string_view type, std::string_view property,
                           const ScriptValue& value, const ReadProperty& read) = nullptr;
};

ScriptBinding bind_reflection(const reflection_api& api, Policy policy);
}  // namespace Corona::Host::JavaScript
