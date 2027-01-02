#pragma once

#include "property.h"

namespace Corona::Reflection {

enum class TypeKind { Builtin,
                      Structure,
                      Enumeration,
                      Object,
                      List,
                      Map,
                      Optional };

struct Elements {
    std::vector<Value> items;
    std::vector<std::string> keys;  // UTF-8 string keys for maps only.
};

// Dynamic values are copied on write and keep the declaring registration's ID.
struct RuntimeValue {
    TypeId type;
    int64_t number{};
    std::vector<Value> fields;
};

struct TypeInfo : Declaration {
    TypeId id;
    std::type_index native{typeid(void)};
    Value (*wrap_element)(const Value&, TypeId){};
    std::function<Value(const ObjectRef&)> borrow_object;
    uint64_t (*enum_bits)(const Value&){};
    TypeKind kind{};
    std::vector<FieldInfo> fields;
    TypeId underlying_type;  // Enum base, list element, map value, or optional payload.
    Value (*pack)(const Elements&){};
    Elements (*unpack)(const Value&){};
    std::map<std::string, Value> values;
    std::vector<FunctionInfo> methods;
    std::vector<PropertyInfo> properties;
};

}  // namespace Corona::Reflection
