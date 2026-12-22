#include <stdexcept>

#include "api_internal.h"
#include "detail/state.h"
#include "numbers.h"

namespace Corona::Reflection {
namespace {
constexpr CallContext script{Source::Script};

struct Failure {
    abi_status status;
    const char* message;
};

struct Stored {
    Value value;
    TypeId type;
    uint32_t kind;
    bool owned;
};

// Handles never expose pointers. Extract entries before running arbitrary payload destructors.
class Handles {
    std::mutex mutex_;
    std::map<uint64_t, Stored> values_;
    uint64_t serial_{};

   public:
    uint64_t add(Stored entry) {
        std::lock_guard lock(mutex_);
        if (serial_ == UINT64_MAX) throw std::bad_alloc();
        values_.emplace(++serial_, std::move(entry));
        return serial_;
    }

    Stored read(uint64_t id) {
        std::lock_guard lock(mutex_);
        auto it = values_.find(id);
        if (it == values_.end()) throw Failure{ABI_STALE_HANDLE, "invalid reflection handle"};
        return it->second;
    }

    abi_status remove(uint64_t id, bool owned) {
        decltype(values_)::node_type old;
        std::lock_guard lock(mutex_);
        auto it = values_.find(id);
        if (it == values_.end() || it->second.owned != owned) return ABI_STALE_HANDLE;
        old = values_.extract(it);
        return ABI_OK;
    }
};

Handles& handles() {
    static Handles table;
    return table;
}

abi_status ABI_CALL retain(uint64_t handle, uint64_t* out) noexcept {
    if (!out) return ABI_INVALID_ARGUMENT;
    *out = 0;
    try {
        auto copy = handles().read(handle);
        copy.owned = true;
        *out = handles().add(std::move(copy));
        return ABI_OK;
    } catch (Failure f) {
        return f.status;
    } catch (const std::bad_alloc&) {
        return ABI_OUT_OF_MEMORY;
    } catch (...) {
        return ABI_INTERNAL;
    }
}

abi_status ABI_CALL release(uint64_t handle) noexcept {
    try {
        return handles().remove(handle, true);
    } catch (...) {
        return ABI_INTERNAL;
    }
}

Value decode(const reflection_value& v) {
    switch (v.type) {
        case VALUE_NULL:
            return nullptr;
        case VALUE_BOOL:
            return v.scalar.boolean != 0;
        case VALUE_INT:
            return v.scalar.integer;
        case VALUE_UINT:
            return v.scalar.unsigned_integer;
        case VALUE_DOUBLE:
            return v.scalar.number;
        case VALUE_STRING:
        case VALUE_LIST:
        case VALUE_MAP:
            if (v.type == VALUE_STRING) return Abi::string_value(v);
            return Value(Abi::read(v));
        case VALUE_STRUCT:
        case VALUE_ENUM:
        case VALUE_OBJECT: {
            auto entry = handles().read(v.handle);
            if (entry.kind != v.type || !runtime_registry().find_type(entry.type, script))
                throw Failure{ABI_STALE_HANDLE, "invalid value type"};
            return entry.value;
        }
        default:
            throw Failure{ABI_INVALID_ARGUMENT, "invalid reflection value"};
    }
}

Arguments arguments(const reflection_value* args, size_t count) {
    if (count && !args) throw Failure{ABI_INVALID_ARGUMENT, "missing arguments"};
    Arguments result(count);
    for (size_t i = 0; i < count; ++i)
        if (args[i].type != VALUE_MISSING) result[i] = decode(args[i]);
    return result;
}

abi_status status_for(ErrorCode code) {
    switch (code) {
        case ErrorCode::Visibility:
        case ErrorCode::MissingFunction:
            return ABI_NOT_FOUND;
        case ErrorCode::Argument:
            return ABI_INVALID_ARGUMENT;
        case ErrorCode::Thread:
            return ABI_WRONG_THREAD;
        case ErrorCode::Object:
            return ABI_STALE_HANDLE;
        case ErrorCode::Closed:
            return ABI_SHUTTING_DOWN;
        default:
            return ABI_INTERNAL;
    }
}

template <class F>
abi_status call(reflection_result_fn callback, void* user, F operation) noexcept {
    if (!callback) return ABI_INVALID_ARGUMENT;
    auto deliver = [&](abi_status code, const reflection_value* value, const char* error) noexcept {
        try {
            callback(user, code, value, error);
            return ABI_OK;
        } catch (...) {
            return ABI_INTERNAL;
        }
    };
    try {
        auto result = operation(runtime_registry());
        if (!result.ok()) return deliver(status_for(result.code()), nullptr, result.error().c_str());
        detail::ValueViews views;
        auto value = views.encode(result.value());
        return deliver(ABI_OK, &value, nullptr);
    } catch (Failure f) {
        return deliver(f.status, nullptr, f.message);
    } catch (const std::bad_alloc&) {
        return deliver(ABI_OUT_OF_MEMORY, nullptr, "out of memory");
    } catch (const std::invalid_argument& e) {
        return deliver(ABI_INVALID_ARGUMENT, nullptr, e.what());
    } catch (const std::exception& e) {
        return deliver(ABI_INTERNAL, nullptr, e.what());
    } catch (...) {
        return deliver(ABI_INTERNAL, nullptr, "reflection call failed");
    }
}

abi_status ABI_CALL invoke(const char* name, const reflection_value* args, size_t count,
                           reflection_result_fn callback, void* user) noexcept {
    return call(callback, user, [&](Registry& registry) {
        if (!name) throw Failure{ABI_INVALID_ARGUMENT, "missing function name"};
        auto info = registry.find_function(name, script);
        if (!info) return CallResult(ErrorCode::MissingFunction, "unknown function: " + std::string(name), name);
        return registry.invoke(info->id, arguments(args, count), script);
    });
}

abi_status ABI_CALL invoke_id(reflection_id id, const reflection_value* args, size_t count,
                              reflection_result_fn callback, void* user) noexcept {
    return call(callback, user, [&](Registry& registry) {
        return registry.invoke(FunctionId{id.registry, id.serial}, arguments(args, count), script);
    });
}

abi_status ABI_CALL invoke_method(uint64_t handle, const char* name, const reflection_value* args,
                                  size_t count, reflection_result_fn callback, void* user) noexcept {
    return call(callback, user, [&](Registry& registry) {
        if (!name) throw Failure{ABI_INVALID_ARGUMENT, "missing method name"};
        auto entry = handles().read(handle);
        if (entry.kind != VALUE_OBJECT) throw Failure{ABI_INVALID_ARGUMENT, "expected object"};
        return registry.invoke(entry.value.get<ObjectRef>(), name, arguments(args, count), script);
    });
}

CallResult member(Registry& registry, uint64_t handle, const char* name, const reflection_value* input) {
    if (!name) throw Failure{ABI_INVALID_ARGUMENT, "missing member name"};
    auto entry = handles().read(handle);
    if (auto* obj = entry.value.get_if<ObjectRef>())
        return input ? registry.set(*obj, name, decode(*input), script) : registry.get(*obj, name, script);
    auto type = registry.find_type(entry.type, script);
    if (!type) throw Failure{ABI_STALE_HANDLE, "type expired"};
    for (const auto& field : type->fields) {
        if (field.name != name) continue;
        if (!input) return field.read(entry.value);
        if (!field.write) throw Failure{ABI_UNSUPPORTED, "read-only field"};
        auto target = registry.find_type(field.type, script);
        if (!target) throw Failure{ABI_STALE_HANDLE, "field type expired"};
        auto value = field.nullable && input->type == VALUE_NULL
                         ? std::optional<Value>{Value{}}
                         : detail::convert(decode(*input), target->native, script);
        if (!value) throw Failure{ABI_INVALID_ARGUMENT, "field type mismatch"};
        field.write(entry.value, *value);
        return entry.value;
    }
    throw Failure{ABI_NOT_FOUND, "unknown field"};
}

abi_status ABI_CALL get(uint64_t handle, const char* name, reflection_result_fn cb, void* user) noexcept {
    return call(cb, user, [&](Registry& registry) { return member(registry, handle, name, nullptr); });
}

abi_status ABI_CALL set(uint64_t handle, const char* name, const reflection_value* value,
                        reflection_result_fn cb, void* user) noexcept {
    return call(cb, user, [&](Registry& registry) {
        if (!value) throw Failure{ABI_INVALID_ARGUMENT, "missing value"};
        return member(registry, handle, name, value);
    });
}
}  // namespace

detail::ValueViews::~ValueViews() {
    for (auto id : borrowed_) handles().remove(id, false);
}

reflection_value detail::ValueViews::encode(const Value& v) {
    reflection_value out{};
    if (v.is_null()) return out;
    if (v.is_void()) {
        out.type = VALUE_VOID;
        return out;
    }
    if (auto b = v.get_if<bool>()) {
        out.type = VALUE_BOOL;
        out.scalar.boolean = *b;
    } else if (auto i = signed_integer(v)) {
        out.type = VALUE_INT;
        out.scalar.integer = *i;
    } else if (auto u = unsigned_integer(v)) {
        out.type = VALUE_UINT;
        out.scalar.unsigned_integer = *u;
    } else if (auto number = script_number(v)) {
        out.type = VALUE_DOUBLE;
        out.scalar.number = *number;
    } else if (auto text = v.get_if<std::string>()) {
        out.type = VALUE_STRING;
        out.text = text->data();
        out.text_size = text->size();
    } else if (auto data = v.get_if<Data>()) {
        return views_.encode(*data);
    } else {
        auto info = runtime_registry().type_of(v, script);
        if (!info) throw Failure{ABI_UNSUPPORTED, "unsupported script return type"};
        out.type_id = {info->id.registry, info->id.serial};
        switch (info->kind) {
            case TypeKind::Enumeration:
                out.type = VALUE_ENUM;
                out.scalar.unsigned_integer = info->enum_bits(v);
                break;
            case TypeKind::Object:
                out.type = VALUE_OBJECT;
                break;
            case TypeKind::Structure:
                out.type = VALUE_STRUCT;
                break;
            default:
                throw Failure{ABI_UNSUPPORTED, "unsupported builtin"};
        }
        borrowed_.push_back(0);
        borrowed_.back() = out.handle = handles().add({v, info->id, out.type, false});
    }
    return out;
}

const reflection_api* api(uint32_t version) noexcept {
    static const reflection_api table{{sizeof(reflection_api), ABI_VERSION}, detail::visit_functions, detail::visit_types, invoke, invoke_id, invoke_method, get, set, retain, release};
    return version == ABI_VERSION ? &table : nullptr;
}
}  // namespace Corona::Reflection
