#pragma once

#include <functional>
#include <map>
#include <optional>
#include <string_view>
#include <thread>
#include <vector>

#include "value.h"

namespace Corona::Reflection {

// A batch policy assigns access once. Consumers only select a view.
enum class Access : unsigned { Internal = 0, Api = 1, Inspector = 2, All = 3 };
enum class DeclarationKind { Type, Field, Property, Method, Function };
using AccessPolicy = Access (*)(DeclarationKind, std::string_view owner, std::string_view name);

struct CallContext {
    Access access = Access::Internal;
};

using Metadata = std::map<std::string, Value>;

struct Declaration {
    std::string name;
    Metadata metadata;
    Access access = Access::Internal;

    void restrict_to(const Declaration& owner) {
        access = static_cast<Access>(static_cast<unsigned>(access) & static_cast<unsigned>(owner.access));
    }

    bool visible(CallContext ctx) const {
        const auto required = static_cast<unsigned>(ctx.access);
        return (static_cast<unsigned>(access) & required) == required;
    }
};

struct Parameter {
    std::string name;
    std::type_index type;
    std::optional<Value> default_value{};
    std::string runtime_type{};
};

struct ParameterInfo {
    std::string name;
    TypeId type;
    std::optional<Value> default_value;
};

struct FunctionInfo : Declaration {
    FunctionId id;
    TypeId owner;
    TypeId return_type;
    std::vector<ParameterInfo> params;
    bool is_variadic{}, is_const{};
    std::optional<std::thread::id> thread;
};

}  // namespace Corona::Reflection
