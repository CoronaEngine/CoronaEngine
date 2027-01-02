#pragma once

#include "../type_info.h"
#include "function_traits.h"

namespace Corona::Reflection::detail {

using Invoker = std::function<Value(void*, const std::vector<Value>&)>;
// Local to a registration batch. Runtime instances are distinguished by TypeId.
struct RuntimeInstance { virtual ~RuntimeInstance() = default; };

template <class T>
struct WeakResult {};
template <class T>
struct WeakResult<std::weak_ptr<T>> { using Target = T; };

struct FunctionDraft {
    FunctionInfo info;
    std::string runtime_result;
    std::type_index owner{typeid(void)}, result{typeid(Value)};
    std::vector<Parameter> params;
    Invoker invoke;
    size_t named{};
    Value (*wrap_object)(const Value&, TypeId){};

    static Value wrap_owned(const Value& result, TypeId type) {
        ObjectRef ref;
        ref.type_ = type;
        ref.owner_ = result.get<std::shared_ptr<RuntimeInstance>>();
        ref.object_ = ref.owner_;
        return ref;
    }

    template <class T>
    static Value wrap(const Value& result, TypeId type) {
        ObjectRef ref;
        ref.type_ = type;
        ref.object_ = result.get<std::weak_ptr<T>>();
        return ref;
    }
};

template <class A>
const auto& unpack(const Value& value) {
    if constexpr (std::is_same_v<A, Value>)
        return value;
    else
        return value.get<A>();
}

template <class F, size_t... I>
FunctionDraft bind_function(std::string name, F fn, std::index_sequence<I...>) {
    using T = Traits<F>;
    using C = typename T::Owner;
    using R = typename T::Result;
    using Args = typename T::Args;
    FunctionDraft draft;
    draft.info.name = std::move(name);
    draft.info.is_const = T::is_const;
    draft.owner = typeid(C);
    if constexpr (requires { typename WeakResult<R>::Target; }) {
        using Target = typename WeakResult<R>::Target;
        static_assert(!std::is_const_v<Target>, "reflected objects must be mutable");
        draft.result = typeid(Target);
        draft.wrap_object = &FunctionDraft::wrap<Target>;
    } else {
        draft.result = typeid(R);
    }
    draft.params = {Parameter{"", typeid(std::tuple_element_t<I, Args>)}...};
    if constexpr (T::supported) {
        if (fn) draft.invoke = [fn]([[maybe_unused]] void* object, [[maybe_unused]] const std::vector<Value>& values) -> Value {
            auto call = [&]() -> R {
                if constexpr (std::is_void_v<C>) {
                    return fn(unpack<std::remove_cvref_t<std::tuple_element_t<I, Args>>>(values[I])...);
                } else {
                    return (static_cast<C*>(object)->*fn)(
                        unpack<std::remove_cvref_t<std::tuple_element_t<I, Args>>>(values[I])...);
                }
            };
            if constexpr (std::is_void_v<R>) {
                call();
                return Value::void_result();
            } else
                return call();
        };
    }
    return draft;
}

template <class F>
FunctionDraft bind_function(std::string name, F fn) {
    using Args = typename Traits<F>::Args;
    return bind_function(std::move(name), fn, std::make_index_sequence<std::tuple_size_v<Args>>{});
}

}  // namespace Corona::Reflection::detail
