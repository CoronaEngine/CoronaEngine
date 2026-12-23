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
        case TypeKind::List:
            return REFLECTION_LIST;
        case TypeKind::Map:
            return REFLECTION_MAP;
        case TypeKind::Optional:
            return REFLECTION_OPTIONAL;
    }
    throw std::logic_error("unknown reflection type");
}

// Copy metadata without keeping plugin accessors alive.
class Views {
    std::deque<std::string> strings_;
    std::deque<Value> backing_;
    const char* text(const std::string& value) { return strings_.emplace_back(value).c_str(); }
    ValueViews values_;
    std::deque<std::vector<reflection_metadata>> metadata_;
    std::deque<std::vector<reflection_parameter>> parameters_;
    std::vector<reflection_member> fields_, properties_;
    std::vector<reflection_function> methods_;

    const reflection_metadata* metadata(const Metadata& source) {
        if (source.empty()) return nullptr;
        auto& items = metadata_.emplace_back();
        items.reserve(source.size());
        for (const auto& [key, value] : source) items.push_back({text(key), values_.encode(backing_.emplace_back(value))});
        return items.data();
    }

    reflection_member member(const auto& source, bool writable, TypeId owner, size_t index) {
        return {text(source.name), id(source.type), metadata(source.metadata),
                source.metadata.size(), id(owner), index, get, writable ? set : nullptr};
    }

   public:
    reflection_function function(const FunctionInfo& source) {
        auto& params = parameters_.emplace_back();
        params.reserve(source.params.size());
        for (const auto& param : source.params) {
            reflection_value fallback{};
            fallback.type = VALUE_MISSING;
            if (param.default_value) fallback = values_.encode(backing_.emplace_back(*param.default_value));
            params.push_back({text(param.name), id(param.type), fallback});
        }
        return {text(source.name), id(source.id), id(source.owner), id(source.return_type),
                params.data(), params.size(), metadata(source.metadata), source.metadata.size(),
                source.is_variadic, source.is_const, source.thread.has_value(), invoke};
    }

    reflection_type type(const TypeInfo& source) {
        for (const auto& field : source.fields)
            fields_.push_back(member(field, static_cast<bool>(field.write), source.id, fields_.size()));
        for (const auto& prop : source.properties)
            properties_.push_back(member(prop, prop.setter.has_value(), source.id, properties_.size()));
        for (const auto& method : source.methods) methods_.push_back(function(method));
        return {text(source.name), id(source.id), id(source.underlying_type),
                kind(source.kind), fields_.data(), fields_.size(),
                properties_.data(), properties_.size(), methods_.data(),
                methods_.size(), metadata(source.values), source.values.size(),
                metadata(source.metadata), source.metadata.size()};
    }
};

struct Snapshot : reflection_snapshot {
    std::deque<Views> views;
    std::vector<reflection_function> globals;
    std::vector<reflection_type> declarations;

    explicit Snapshot(const RegistrySnapshot& source) {
        for (const auto& [name, info] : source.functions)
            globals.push_back(views.emplace_back().function(*info));
        for (const auto& [name, info] : source.types)
            declarations.push_back(views.emplace_back().type(*info));
        functions = globals.data();
        function_count = globals.size();
        types = declarations.data();
        type_count = declarations.size();
    }
};
}  // namespace

abi_status ABI_CALL acquire_snapshot(const reflection_snapshot** out) noexcept {
    if (!out) return ABI_INVALID_ARGUMENT;
    *out = nullptr;
    try {
        *out = new Snapshot(runtime_registry().snapshot(script));
        return ABI_OK;
    } catch (const std::bad_alloc&) {
        return ABI_OUT_OF_MEMORY;
    } catch (...) {
        return ABI_INTERNAL;
    }
}

void ABI_CALL release_snapshot(const reflection_snapshot* view) noexcept {
    delete static_cast<const Snapshot*>(view);
}
}  // namespace Corona::Reflection::detail
