#include <nlohmann/json.hpp>
#include <cmath>
#include <limits>
#include <stdexcept>

#include "detail/state.h"

namespace Corona::Reflection {
namespace {

template <class To, class From>
std::optional<Value> number(From x, CallContext ctx) {
    if constexpr (std::is_integral_v<To> && std::is_integral_v<From>) {
        if (!std::in_range<To>(x)) return {};
    } else if constexpr (std::is_integral_v<To>) {
        // The exclusive upper bound is exactly representable even for uint64.
        const auto limit = std::ldexp(1.0, std::numeric_limits<To>::digits);
        if (!std::isfinite(x) || std::trunc(x) != x ||
            x < (std::is_signed_v<To> ? -limit : 0.0) || x >= limit) return {};
    } else if constexpr (std::is_integral_v<From>) {
        if (ctx.access != Access::Api || !std::is_same_v<To, double>) {
            auto restored = number<From>(static_cast<To>(x), ctx);
            if (!restored || restored->template get<From>() != x) return {};
        }
    } else {
        if (std::abs(x) > (std::numeric_limits<To>::max)() ||
            static_cast<From>(static_cast<To>(x)) != x) return {};
    }
    return Value(static_cast<To>(x));
}

template <class... T>
std::optional<Value> numeric(const Value& x, std::type_index target, CallContext ctx) {
    std::optional<Value> out;
    auto convert_to = [&]<class From>(const From& v) {
        return ((target == typeid(T) && (out = number<T>(v, ctx), true)) || ...);
    };
    ((x.get_if<T>() && convert_to(x.get<T>())) || ...);
    return out;
}

std::string expected(std::type_index type) {
    if (type == typeid(bool)) return "bool";
    if (type == typeid(std::string)) return "string";
    if (type == typeid(Data)) return "data";
    if (type == typeid(double) || type == typeid(float)) return "double";
    if (type == typeid(Value)) return "any";
    if (type == typeid(int64_t) || type == typeid(uint64_t) ||
        type == typeid(int32_t) || type == typeid(uint32_t) ||
        type == typeid(int16_t) || type == typeid(uint16_t) ||
        type == typeid(int8_t) || type == typeid(uint8_t)) return "int";
    return "registered type";
}

struct Permit {
    std::shared_ptr<detail::State> state;
    ~Permit() {
        std::lock_guard lock(state->mutex);
        auto it = state->callers.find(std::this_thread::get_id());
        if (!--it->second) state->callers.erase(it);
        if (!--state->active) state->idle.notify_all();
    }
};

CallResult execute(const detail::Entry& entry, void* object, const Arguments& raw, CallContext ctx) {
    const auto& name = entry.info->name;
    std::vector<Value> args;
    args.reserve((std::max)(entry.params.size(), raw.size()));
    for (size_t i = 0; i < entry.params.size(); ++i) {
        const auto& p = entry.params[i];
        if (i >= raw.size() || !raw[i]) {
            if (!p.default_value)
                return {ErrorCode::Argument, "missing required parameter '" + p.name + "'", name, i};
            args.push_back(*p.default_value);
        } else {
            if (!p.runtime_type.empty()) {
                auto ref = raw[i]->get_if<ObjectRef>();
                auto value = raw[i]->get_if<RuntimeValue>();
                auto id = ref && ref->runtime_instance() ? ref->type_id() : value ? value->type : TypeId{};
                if (id != entry.info->params[i].type)
                    return {ErrorCode::Argument, "expected " + p.runtime_type, name, i};
            }
            auto value = detail::convert(*raw[i], p.type, ctx);
            if (!value)
                return {ErrorCode::Argument, "parameter '" + p.name + "' expects " + expected(p.type), name, i};
            args.push_back(std::move(*value));
        }
    }
    for (size_t i = entry.params.size(); i < raw.size(); ++i) {
        if (!entry.info->is_variadic)
            return {ErrorCode::Argument, "too many arguments (expected at most " + std::to_string(i) + ")", name, i};
        if (!raw[i] || raw[i]->is_void())
            return {ErrorCode::Argument, "argument " + std::to_string(i) + " is undefined", name, i};
        args.push_back(*raw[i]);
    }
    return entry.invoke(object, args);
}

std::shared_ptr<const TypeInfo> lookup(detail::State& state, TypeId type, CallContext ctx) {
    std::lock_guard lock(state.mutex);
    for (auto& [id, batch] : state.batches) {
        for (auto& [key, info] : batch->types)
            if (info->id == type && info->visible(ctx)) return info;
    }
    return {};
}

}  // namespace

std::optional<Value> detail::convert(const Value& value, std::type_index target, CallContext ctx) {
    if (value.is_void()) return {};
    if (target == typeid(Value) || target == value.type()) return value;
    return numeric<int8_t, uint8_t, int16_t, uint16_t, int32_t, uint32_t, int64_t, uint64_t, float, double>(
        value, target, ctx);
}

CallResult Registry::dispatch(FunctionId id, const ObjectRef* ref, const Arguments& args, CallContext ctx) const {
    auto state = state_;
    std::unique_lock lock(state->mutex);
    if (state->closed) return {ErrorCode::Closed, "registry closed", {}};
    std::shared_ptr<const detail::Entry> entry;
    if (id.registry == state->instance) {
        for (auto& [batch_id, batch] : state->batches) {
            auto it = batch->calls.find(id.serial);
            if (it != batch->calls.end()) {
                entry = it->second;
                break;
            }
        }
    }
    if (!entry) return {ErrorCode::MissingFunction, "unknown function", {}};
    auto& info = *entry->info;
    if (!info.visible(ctx)) return {ErrorCode::Visibility, "function not visible", info.name};
    auto thread = std::this_thread::get_id();
    if (info.thread && *info.thread != thread) return {ErrorCode::Thread, "wrong thread", info.name};
    if ((ref ? ref->type_ : TypeId{}) != info.owner)
        return {ErrorCode::Object, "invalid object type", info.name};
    ++state->callers[thread];
    ++state->active;
    lock.unlock();
    Permit permit{state};
    auto active = std::move(entry);
    auto object = ref ? ref->object_.lock() : nullptr;
    if (ref && !object) return {ErrorCode::Object, "expired object", info.name};
    try {
        if (active->alive && !active->alive(object.get()))
            return {ErrorCode::Object, "expired object", info.name};
        return execute(*active, object.get(), args, ctx);
    } catch (const std::invalid_argument& e) {
        return {ErrorCode::Argument, e.what(), info.name};
    } catch (const std::exception& e) {
        return {ErrorCode::Exception, e.what(), info.name};
    } catch (...) {
        return {ErrorCode::Exception, "unknown exception", info.name};
    }
}

CallResult Registry::invoke(FunctionId id, const Arguments& args, CallContext ctx) const {
    return dispatch(id, nullptr, args, ctx);
}

CallResult Registry::invoke(std::string_view name, const Arguments& args, CallContext ctx) const {
    auto f = find_function(name, ctx);
    if (!f) return {ErrorCode::MissingFunction, "unknown function: " + std::string(name), std::string(name)};
    return invoke(f->id, args, ctx);
}

CallResult Registry::invoke(const ObjectRef& ref, std::string_view method, const Arguments& args, CallContext ctx) const {
    auto type = lookup(*state_, ref.type_, ctx);
    if (!type) return {ErrorCode::Object, "invalid object type", std::string(method)};
    const auto name = type->name + "." + std::string(method);
    for (const auto& f : type->methods)
        if (f.name == name && f.visible(ctx)) return dispatch(f.id, &ref, args, ctx);
    return {ErrorCode::MissingFunction, "unknown method", name};
}

CallResult Registry::access(const ObjectRef& ref, std::string_view name, const Arguments& args, CallContext ctx) const {
    auto type = lookup(*state_, ref.type_, ctx);
    if (!type) return {ErrorCode::Object, "invalid object type", std::string(name)};
    for (const auto& p : type->properties) {
        if (p.name != name || !p.visible(ctx)) continue;
        if (args.empty()) return dispatch(p.getter, &ref, args, ctx);
        if (p.setter) return dispatch(*p.setter, &ref, args, ctx);
        return {ErrorCode::Object, "read-only property", type->name + "." + p.name};
    }
    return {ErrorCode::MissingFunction, "unknown property", type->name + "." + std::string(name)};
}

CallResult Registry::get(const ObjectRef& ref, std::string_view name, CallContext ctx) const {
    return access(ref, name, {}, ctx);
}

CallResult Registry::set(const ObjectRef& ref, std::string_view name, Value value, CallContext ctx) const {
    return access(ref, name, {std::move(value)}, ctx);
}

}  // namespace Corona::Reflection
