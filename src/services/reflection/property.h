#pragma once

#include "function.h"

namespace Corona::Reflection {

struct PropertyInfo : Declaration {
    TypeId type;
    FunctionId getter;
    std::optional<FunctionId> setter;
};

struct FieldInfo : Declaration {
    bool nullable{};
    TypeId type;
    std::function<Value(const Value&)> read;
    std::function<void(Value&, const Value&)> write;
};

}  // namespace Corona::Reflection
