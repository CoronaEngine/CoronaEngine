#pragma once

#include "property.h"

namespace Corona::Reflection {

enum class TypeKind { Builtin,
                      Structure,
                      Enumeration,
                      Object };

struct TypeInfo : Declaration {
    TypeId id;
    TypeKind kind{};
    std::vector<FieldInfo> fields;
    TypeId underlying_type;
    std::map<std::string, Value> values;
    std::vector<FunctionInfo> methods;
    std::vector<PropertyInfo> properties;
};

}  // namespace Corona::Reflection
