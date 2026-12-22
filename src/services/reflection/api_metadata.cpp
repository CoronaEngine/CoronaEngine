#include <deque>
#include <stdexcept>

#include "api_internal.h"

namespace Corona::Reflection::detail {
namespace {
constexpr CallContext script{Source::Script};

template <class Id>
reflection_id id(Id value) {
    return {value.registry, value.serial};
}

uint32_t kind(TypeKind value) {
    switch (value) {
        case TypeKind::Builtin:
            return REFLECTION_BUILTIN;
        case TypeKind::Structure:
            return REFLECTION_STRUCTURE;
        case TypeKind::Enumeration:
            return REFLECTION_ENUMERATION;
        case TypeKind::Object:
            return REFLECTION_OBJECT;
    }
    throw std::logic_error("unknown reflection type");
}

// Each descriptor lives for one callback. Its strings borrow the registry snapshot;
// nested arrays and handles must survive construction of all sibling descriptors.
class Views {
    ValueViews values_;
    std::deque<std::vector<reflection_metadata>> metadata_;
    std::deque<std::vector<reflection_parameter>> parameters_;
    std::vector<reflection_member> fields_, properties_;
    std::vector<reflection_function> methods_;

    const reflection_metadata* metadata(const Metadata& source) {
        if (source.empty()) return nullptr;
        auto& items = metadata_.emplace_back();
        items.reserve(source.size());
        for (const auto& [key, value] : source) items.push_back({key.c_str(), values_.encode(value)});
        return items.data();
    }

    reflection_member member(const auto& source, bool writable) {
        return {source.name.c_str(), id(source.type), writable, metadata(source.metadata),
                source.metadata.size()};
    }

   public:
    reflection_function function(const FunctionInfo& source) {
        auto& params = parameters_.emplace_back();
        params.reserve(source.params.size());
        for (const auto& param : source.params) {
            reflection_value fallback{};
            fallback.type = VALUE_MISSING;
            if (param.default_value) fallback = values_.encode(*param.default_value);
            params.push_back({param.name.c_str(), id(param.type), fallback});
        }
        return {source.name.c_str(), id(source.id),   id(source.owner),          id(source.return_type),
                params.data(),       params.size(),   metadata(source.metadata), source.metadata.size(),
                source.is_variadic,  source.is_const, source.thread.has_value()};
    }

    reflection_type type(const TypeInfo& source) {
        for (const auto& field : source.fields)
            fields_.push_back(member(field, static_cast<bool>(field.write)));
        for (const auto& prop : source.properties)
            properties_.push_back(member(prop, prop.setter.has_value()));
        for (const auto& method : source.methods) methods_.push_back(function(method));
        return {source.name.c_str(),       id(source.id),           id(source.underlying_type),
                kind(source.kind),         fields_.data(),          fields_.size(),
                properties_.data(),        properties_.size(),      methods_.data(),
                methods_.size(),           metadata(source.values), source.values.size(),
                metadata(source.metadata), source.metadata.size()};
    }
};

template <class Visitor, class Enumerate, class Lookup, class Describe>
abi_status visit(Visitor visitor, void* user, Enumerate enumerate, Lookup lookup,
                 Describe describe) noexcept {
    if (!visitor) return ABI_INVALID_ARGUMENT;
    try {
        auto& registry = runtime_registry();
        for (const auto& name : (registry.*enumerate)(script)) {
            auto snapshot = lookup(registry, name);
            if (!snapshot) continue;  // A prior callback may have retired this registration.
            Views views;
            const auto descriptor = (views.*describe)(*snapshot);
            visitor(user, &descriptor);
        }
        return ABI_OK;
    } catch (const std::bad_alloc&) {
        return ABI_OUT_OF_MEMORY;
    } catch (...) {
        return ABI_INTERNAL;
    }
}
}  // namespace

abi_status ABI_CALL visit_functions(reflection_visit_fn visitor, void* user) noexcept {
    return visit(
        visitor, user, &Registry::names,
        [](Registry& r, const std::string& name) { return r.find_function(name, script); }, &Views::function);
}

abi_status ABI_CALL visit_types(reflection_type_visit_fn visitor, void* user) noexcept {
    return visit(
        visitor, user, &Registry::type_names,
        [](Registry& r, const std::string& name) { return r.find_type(name, script); }, &Views::type);
}
}  // namespace Corona::Reflection::detail
