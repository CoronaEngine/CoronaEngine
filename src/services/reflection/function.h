#pragma once

#include <functional>
#include <map>
#include <optional>
#include <thread>
#include <vector>

#include "value.h"

namespace Corona::Reflection {

enum class Source { Internal,
                    Script,
                    Editor };
struct CallContext {
    Source source = Source::Internal;
};

using Metadata = std::map<std::string, Value>;

struct Declaration {
    std::string name;
    Metadata metadata;
    bool scripts{}, editor{};

    bool visible(CallContext ctx) const {
        return ctx.source == Source::Internal ||
               (ctx.source == Source::Script && scripts) ||
               (ctx.source == Source::Editor && editor);
    }
};

struct Parameter {
    std::string name;
    std::type_index type;
    std::optional<Value> default_value{};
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
