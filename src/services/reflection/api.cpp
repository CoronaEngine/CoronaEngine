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

struct Result : reflection_result {
    Value backing;
    std::string message;
    detail::ValueViews views;
};

void ABI_CALL release_result(const reflection_result* result) noexcept {
    delete static_cast<const Result*>(result);
}

template <class F>
abi_status call(const reflection_result** out, F operation) noexcept {
    if (!out) return ABI_INVALID_ARGUMENT;
    *out = nullptr;
    try {
        auto storage = std::make_unique<Result>();
        auto fail = [&](abi_status status, const char* message) {
            storage->message = message;
            storage->error = storage->message.c_str();
            *out = storage.release();
            return status;
        };
        try {
            auto result = operation(runtime_registry());
            if (!result.ok()) return fail(status_for(result.code()), result.error().c_str());
            storage->backing = result.value();
            storage->value = storage->views.encode(storage->backing);
            *out = storage.release();
            return ABI_OK;
        } catch (Failure f) {
            return fail(f.status, f.message);
        } catch (const std::bad_alloc&) {
            return ABI_OUT_OF_MEMORY;
        } catch (const std::invalid_argument& e) {
            return fail(ABI_INVALID_ARGUMENT, e.what());
        } catch (const std::exception& e) {
            return fail(ABI_INTERNAL, e.what());
        } catch (...) {
            return fail(ABI_INTERNAL, "reflection call failed");
        }
    } catch (...) {
        return ABI_OUT_OF_MEMORY;
    }
}

CallResult member(Registry& registry, const reflection_member* self, uint64_t handle,
                  const reflection_value* input) {
    if (!self) throw Failure{ABI_INVALID_ARGUMENT, "missing member"};
    auto entry = handles().read(handle);
    if (entry.type != TypeId{self->owner.registry, self->owner.serial})
        throw Failure{ABI_INVALID_ARGUMENT, "wrong member owner"};
    auto type = registry.find_type(entry.type, script);
    if (!type) throw Failure{ABI_STALE_HANDLE, "type expired"};
    if (auto* obj = entry.value.get_if<ObjectRef>()) {
        if (self->index >= type->properties.size()) throw Failure{ABI_NOT_FOUND, "unknown property"};
        const auto& prop = type->properties[self->index];
        if (!input) return registry.invoke(*obj, prop.getter, {}, script);
        if (!prop.setter) throw Failure{ABI_UNSUPPORTED, "read-only property"};
        return registry.invoke(*obj, *prop.setter, {decode(*input)}, script);
    }
    if (self->index < type->fields.size()) {
        const auto& field = type->fields[self->index];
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

}  // namespace

abi_status ABI_CALL detail::invoke(const reflection_function* self, uint64_t instance,
                                   const reflection_value* args, size_t count,
                                   const reflection_result** out) noexcept {
    return call(out, [&](Registry& registry) {
        if (!self) throw Failure{ABI_INVALID_ARGUMENT, "missing function"};
        FunctionId id{self->id.registry, self->id.serial};
        if (!instance) return registry.invoke(id, arguments(args, count), script);
        auto entry = handles().read(instance);
        if (entry.kind != VALUE_OBJECT) throw Failure{ABI_INVALID_ARGUMENT, "expected object"};
        return registry.invoke(entry.value.get<ObjectRef>(), id, arguments(args, count), script);
    });
}

abi_status ABI_CALL detail::get(const reflection_member* self, uint64_t instance,
                                const reflection_result** out) noexcept {
    return call(out, [&](Registry& registry) { return member(registry, self, instance, nullptr); });
}

abi_status ABI_CALL detail::set(const reflection_member* self, uint64_t instance,
                                const reflection_value* value, const reflection_result** out) noexcept {
    return call(out, [&](Registry& registry) {
        if (!value) throw Failure{ABI_INVALID_ARGUMENT, "missing value"};
        return member(registry, self, instance, value);
    });
}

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
    static const reflection_api table{{sizeof(reflection_api), ABI_VERSION},
        detail::acquire_snapshot, detail::release_snapshot, release_result, retain, release};
    return version == ABI_VERSION ? &table : nullptr;
}
}  // namespace Corona::Reflection
