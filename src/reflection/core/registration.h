#pragma once

#include <entt/core/type_info.hpp>

#include <deque>
#include <ranges>

#include "aggregate.h"
#include "detail/invoker.h"
#include "detail/name.h"
#include "detail/container.h"

namespace Corona::Reflection {

namespace detail {
template <auto Fn>
constexpr bool is_reader = Traits<decltype(Fn)>::is_const &&
                           std::tuple_size_v<typename Traits<decltype(Fn)>::Args> == 0 &&
                           !std::is_void_v<typename Traits<decltype(Fn)>::Result>;

template <auto Getter, auto Setter>
consteval bool accessor_pair() {
    constexpr auto name = symbol_name<Setter>();
    return is_reader<Getter> && name.starts_with("set_") && name.substr(4) == symbol_name<Getter>();
}

struct PropertyDraft {
    PropertyInfo info;
    FunctionDraft getter;
    std::optional<FunctionDraft> setter;
};

struct TypeDraft {
    TypeInfo info;
    std::function<bool(const void*)> alive;
    std::type_index type{typeid(void)}, underlying{typeid(void)};
    std::vector<std::type_index> field_types;
    std::vector<std::string> runtime_fields;
    std::vector<FunctionDraft> methods;
    std::vector<PropertyDraft> properties;
};
}  // namespace detail

class Registration {
   public:
    Registration() = default;
    explicit Registration(Access access) : access_(access) {}
    explicit Registration(AccessPolicy policy) : policy_(policy) {}
    Registration(const Registration&) = delete;
    Registration& operator=(const Registration&) = delete;
    Registration(Registration&& other) { swap(other); }
    Registration& operator=(Registration&& other) {
        Registration incoming(std::move(other));
        swap(incoming);
        return *this;
    }

    template <class T>
    Registration& value_type(std::string name) {
        if constexpr (!std::is_copy_constructible_v<T> || std::is_pointer_v<T> ||
                      std::is_member_pointer_v<T> || std::is_reference_v<T> ||
                      std::ranges::view<std::remove_cv_t<T>> || std::is_same_v<T, std::nullptr_t> ||
                      !std::is_same_v<T, std::unwrap_reference_t<T>>) {
            error_ = name + ": value type must own a copy";
            return *this;
        } else {
            return declare<T>(std::move(name), TypeKind::Structure);
        }
    }

    template <class T>
    static std::string type_name() {
        const auto qualified = entt::type_name<T>::value();
        return std::string(qualified.substr(qualified.find_last_of(": ") + 1));
    }

    // Only opt in aggregates whose complete public layout belongs to the API.
    template <class T, class Fields = AggregateFields>
        requires (!std::is_enum_v<T>)
    Registration& reflect(std::string name = type_name<T>(), const Metadata& field_defaults = {}) {
        static_assert(std::is_aggregate_v<T> && std::is_class_v<T> && std::is_copy_constructible_v<T>);
        static_assert(!std::ranges::view<T> && std::is_same_v<T, std::unwrap_reference_t<T>>);
        value_type<T>(std::move(name));
        auto& type = types_.back();
        Fields::template each<T>([&](auto field) {
            add_field<T, Fields>(std::string(field.name), field);
        });
        for (auto& field : type.info.fields)
            field.metadata.insert(field_defaults.begin(), field_defaults.end());
        // Plain PFR records can be copied from an immutable default value.
        // Mapped layouts (e.g. ABI descriptors) require their own initializer.
        if constexpr (std::is_same_v<Fields, AggregateFields> && std::is_default_constructible_v<T>)
            type.info.metadata.emplace("prototype", T{});
        current_ = &type.info;
        return *this;
    }

    template <class T>
    Registration& object_type(std::string name, bool (*alive)(const T&) = nullptr) {
        declare<T>(std::move(name), TypeKind::Object);
        // Only invoked after the handle's full TypeId has been matched by the decoder.
        types_.back().info.borrow_object = [alive](const ObjectRef& ref) -> Value {
            auto ptr = std::static_pointer_cast<T>(ref.object_.lock());
            if (!ptr || (alive && !alive(*ptr))) return {};
            return std::weak_ptr<T>(ptr);
        };
        // SDK handles can become invalid before their owning C++ wrapper expires.
        if (alive) {
            types_.back().alive = [alive](const void* ptr) { return alive(*static_cast<const T*>(ptr)); };
        }
        return *this;
    }

    template <class T>
    Registration& enumeration(std::string name) {
        declare<T>(std::move(name), TypeKind::Enumeration);
        types_.back().info.enum_bits = [](const Value& v) {
            return static_cast<uint64_t>(v.get<T>());
        };
        types_.back().underlying = typeid(std::underlying_type_t<T>);
        return *this;
    }

    template <class E, int First = std::is_signed_v<std::underlying_type_t<E>> ? -128 : 0,
              int Last = First + 255>
        requires std::is_enum_v<E>
    Registration& reflect(std::string name = type_name<E>()) {
        static_assert(!std::is_convertible_v<E, int>, "use enumeration() for unscoped enums");
        static constexpr auto names = detail::enum_names<E, First, Last>();
        enumeration<E>(std::move(name));
        for (size_t i = 0; i < names.size(); ++i)
            if (!names[i].empty())
                value(std::string(names[i]), static_cast<E>(First + static_cast<int>(i)));
        if (types_.back().info.values.empty())
            error_ = "no named enum values in reflection range: " + types_.back().info.name;
        return *this;
    }

    template <class E>
    Registration& value(std::string name, E value) {
        if (!matches<E>(TypeKind::Enumeration) || name.empty() ||
            !types_.back().info.values.emplace(name, value).second)
            error_ = "invalid enum constant " + name;
        return *this;
    }

    template <class C, class T>
    Registration& field(std::string name, T C::* member) {
        if (!matches<C>(TypeKind::Structure) || !member) {
            error_ = "invalid field " + name;
            return *this;
        }
        return add_field<C>(std::move(name), [member](auto& item) -> decltype(auto) { return (item.*member); });
    }

    template <auto Member>
    Registration& field() {
        [this]<class C, class T>(T C::*) {
            dependency<std::remove_cv_t<T>, AggregateFields>();
        }(Member);
        return field(detail::inferred_name<Member>(), Member);
    }

    // Only the listed members participate. A const, nullary value query is
    // a property. Use reflect<&T::query>() for queries with side effects.
    template <auto First, auto... Rest>
    Registration& members() {
        static_assert(std::is_member_function_pointer_v<decltype(First)> &&
                      (std::is_member_function_pointer_v<decltype(Rest)> && ...));
        using Owner = typename detail::Traits<decltype(First)>::Owner;
        static_assert((std::is_same_v<Owner, typename detail::Traits<decltype(Rest)>::Owner> && ...));
        add_member<First, First, Rest...>();
        (add_member<Rest, First, Rest...>(), ...);
        // Modifiers must not silently apply to just the last declaration.
        current_ = nullptr;
        function_ = nullptr;
        return *this;
    }

    template <auto Getter, auto Setter = nullptr>
    Registration& property() {
        using Result = typename detail::Traits<decltype(Getter)>::Result;
        dependency<std::remove_cvref_t<Result>, AggregateFields>();
        return property(detail::inferred_name<Getter>(), Getter, Setter);
    }

    template <auto Fn>
    Registration& reflect() {
        return reflect(detail::inferred_name<Fn>(), Fn);
    }

    // Opt in to reflecting a callable's complete public value layout.
    // Discovery is deferred until commit so explicit type declarations win.
    template <class F>
        requires (std::is_member_function_pointer_v<F> ||
                  (std::is_pointer_v<F> && std::is_function_v<std::remove_pointer_t<F>>))
    Registration& reflect(std::string name, F fn) {
        using Traits = detail::Traits<F>;
        dependency<std::remove_cvref_t<typename Traits::Result>, AggregateFields>();
        [this]<class... Args>(std::type_identity<std::tuple<Args...>>) {
            (dependency<std::remove_cvref_t<Args>, AggregateFields>(), ...);
        }(std::type_identity<typename Traits::Args>{});
        if constexpr (std::is_member_function_pointer_v<F>)
            method(std::move(name), fn);
        else
            function(std::move(name), fn);
        // A later param() replaces each positional fallback in declaration order.
        if (function_ && error_.empty())
            for (size_t i = 0; i < function_->params.size(); ++i)
                function_->params[i].name = "arg" + std::to_string(i);
        return *this;
    }

    // Associate a value constructor with its type, keeping the ordinary named
    // function available to existing callers. Both use the same ABI invoker.
    template <class F>
    Registration& constructor(std::string name, F fn) {
        using Result = typename detail::Traits<F>::Result;
        if (!matches<Result>(TypeKind::Structure) || current_ != &types_.back().info) {
            error_ = "constructor must return the selected structure: " + name;
            return *this;
        }
        current_->metadata.erase("prototype");
        meta("constructor", name);
        return function(std::move(name), fn);
    }

    template <class F>
    Registration& function(std::string name, F fn) {
        auto& f = functions_.emplace_back(bind(std::move(name), fn));
        return select(f.info, DeclarationKind::Function, &f);
    }

    Registration& function(std::string name, std::function<Value(const std::vector<Value>&)> fn,
                           std::vector<Parameter> params, bool variadic = false,
                           std::type_index result = typeid(Value)) {
        auto& f = functions_.emplace_back();
        f.info.name = std::move(name);
        f.info.is_variadic = variadic;
        f.result = result;
        f.params = std::move(params);
        f.named = f.params.size();
        if (fn) f.invoke = [fn = std::move(fn)](void*, const std::vector<Value>& args) {
            return fn(args);
        };
        return select(f.info, DeclarationKind::Function, &f);
    }

    Registration& runtime_enum(std::string name, const std::map<std::string, int64_t>& constants);
    Registration& runtime_struct(std::string name, std::vector<Parameter> fields);

    Registration& runtime_result(std::string type) {
        if (type.empty()) return *this;
        if (!function_ || (function_->result != typeid(ObjectRef) && function_->result != typeid(RuntimeValue))) {
            error_ = "runtime result requires a dynamic type";
            return *this;
        }
        function_->runtime_result = std::move(type);
        if (function_->result == typeid(ObjectRef)) function_->wrap_object = &detail::FunctionDraft::wrap_owned;
        return *this;
    }

    Registration& runtime_object(std::string name, std::string factory,
                                 std::function<Value(const std::vector<Value>&)> create,
                                 std::vector<Parameter> params) {
        declare<detail::RuntimeInstance>(std::move(name), TypeKind::Object);
        meta("constructor", factory);
        function(std::move(factory), std::move(create), std::move(params), false, typeid(detail::RuntimeInstance));
        functions_.back().wrap_object = &detail::FunctionDraft::wrap_owned;
        return *this;
    }

    Registration& runtime_method(std::string name, detail::Invoker call,
                                 std::vector<Parameter> params, std::type_index result) {
        if (!matches<detail::RuntimeInstance>(TypeKind::Object)) {
            error_ = "runtime method requires a runtime type";
            return *this;
        }
        auto& f = types_.back().methods.emplace_back(runtime_member(std::move(name), std::move(call), result));
        f.params = std::move(params);
        f.named = f.params.size();
        return select(f.info, DeclarationKind::Method, &f);
    }

    Registration& runtime_property(std::string name, std::type_index type,
                                   detail::Invoker get, detail::Invoker set, std::string runtime = {}) {
        if (!matches<detail::RuntimeInstance>(TypeKind::Object)) {
            error_ = "runtime property requires a runtime type";
            return *this;
        }
        auto& p = types_.back().properties.emplace_back();
        p.info.name = name;
        p.getter = runtime_member(name, std::move(get), type);
        p.getter.runtime_result = runtime;
        if (type == typeid(ObjectRef)) p.getter.wrap_object = &detail::FunctionDraft::wrap_owned;
        if (set) {
            p.setter = runtime_member(name, std::move(set), typeid(void));
            p.setter->params.push_back({"value", type, {}, std::move(runtime)});
        }
        return select(p.info, DeclarationKind::Property);
    }

    template <class F>
    Registration& method(std::string name, F fn) {
        if (!matches<typename detail::Traits<F>::Owner>(TypeKind::Object)) {
            error_ = "invalid method " + name;
            return *this;
        }
        auto& f = types_.back().methods.emplace_back(bind(std::move(name), fn));
        return select(f.info, DeclarationKind::Method, &f);
    }

    template <class G, class S = std::nullptr_t>
    Registration& property(std::string name, G getter, S setter = nullptr) {
        if (!matches<typename detail::Traits<G>::Owner>(TypeKind::Object)) {
            error_ = "invalid property " + name;
            return *this;
        }
        auto& p = types_.back().properties.emplace_back();
        p.info.name = std::move(name);
        p.getter = bind(p.info.name, getter);
        if constexpr (!std::is_same_v<S, std::nullptr_t>) {
            p.setter = bind(p.info.name, setter);
            if (p.setter->params.size() == 1) p.setter->params[0].name = "value";
        }
        return select(p.info, DeclarationKind::Property);
    }

    Registration& param(std::string name, std::optional<Value> fallback = {}) {
        if (!function_ || function_->named >= function_->params.size()) {
            error_ = "unexpected parameter " + name;
        } else {
            auto& param = function_->params[function_->named++];
            param.name = std::move(name);
            param.default_value = std::move(fallback);
        }
        return *this;
    }

    Registration& meta(std::string key, Value value) {
        if (!current_ || key.empty() || !current_->metadata.emplace(key, std::move(value)).second)
            error_ = "invalid metadata " + key;
        return *this;
    }

    Registration& on_current_thread() {
        if (function_)
            function_->info.thread = std::this_thread::get_id();
        else
            error_ = "thread policy requires a function";
        return *this;
    }

    Registration& internal() {
        if (current_)
            current_->access = Access::Internal;
        else
            error_ = "missing declaration";
        return *this;
    }

   private:
    friend class Registry;

    static detail::FunctionDraft runtime_member(std::string name, detail::Invoker call, std::type_index result) {
        detail::FunctionDraft f;
        f.info.name = std::move(name);
        f.owner = typeid(detail::RuntimeInstance);
        f.invoke = std::move(call);
        f.result = result;
        return f;
    }

    template <auto Fn, auto... Group>
    void add_member() {
        if constexpr (detail::is_reader<Fn>) {
            if constexpr ((detail::accessor_pair<Fn, Group>() || ...)) {
                ([&] {
                    if constexpr (detail::accessor_pair<Fn, Group>()) property<Fn, Group>();
                }(), ...);
            } else {
                property<Fn>();
            }
        } else if constexpr (!(detail::accessor_pair<Group, Fn>() || ...)) {
            reflect<Fn>();
        }
    }

    template <class T, class Fields>
    void dependency() {
        if constexpr (requires { typename detail::Container<T>::Element; }) {
            dependency<typename detail::Container<T>::Element, Fields>();
        } else if constexpr (std::is_enum_v<T> && !std::is_convertible_v<T, int>) {
            pending_.emplace_back(typeid(T), +[](Registration& batch) { batch.reflect<T>(); });
        } else if constexpr (std::is_class_v<T> && std::is_aggregate_v<T> &&
                             !requires { std::tuple_size<T>::value; }) {
            // Tuple-like storage (notably std::array) needs a wire adapter.
            // Its structured bindings do not represent named aggregate fields.
            pending_.emplace_back(typeid(T), +[](Registration& batch) { batch.reflect<T, Fields>(); });
        }
    }

    template <class C, class Fields = void, class Project>
    Registration& add_field(std::string name, Project project) {
        using T = std::remove_reference_t<std::invoke_result_t<Project, C&>>;
        using Adapter = std::conditional_t<std::is_void_v<Fields>, AggregateFields, Fields>;
        using Wire = std::remove_cvref_t<decltype(Adapter::read(std::declval<const T&>()))>;
        if constexpr (!std::is_void_v<Fields>) dependency<Wire, Fields>();
        auto& type = types_.back();
        detail::collect_containers<Wire>(containers_);
        type.field_types.emplace_back(typeid(Wire));
        auto& field = type.info.fields.emplace_back();
        field.name = std::move(name);
        field.read = [project](const Value& v) -> Value { return Adapter::read(project(v.get<C>())); };
        if constexpr (std::is_assignable_v<T&, const T&>) {
            field.write = [project](Value& v, const Value& x) {
                C copy = v.get<C>();
                Adapter::write(project(copy), detail::unpack<Wire>(x));
                v = std::move(copy);
            };
        }
        using Shape = detail::Container<Wire>;
        if constexpr (requires { typename Shape::Element; }) {
            if constexpr (Shape::kind == TypeKind::Optional) field.metadata.emplace("nullable", true);
        }
        return select(field, DeclarationKind::Field);
    }

    void swap(Registration& other) {
        std::swap(access_, other.access_);
        std::swap(policy_, other.policy_);
        pending_.swap(other.pending_);
        containers_.swap(other.containers_);
        types_.swap(other.types_);
        functions_.swap(other.functions_);
        std::swap(current_, other.current_);
        std::swap(function_, other.function_);
        error_.swap(other.error_);
    }
    template <class F>
    detail::FunctionDraft bind(std::string name, F fn) {
        using Traits = detail::Traits<F>;
        detail::collect_signature<typename Traits::Result>(containers_, std::type_identity<typename Traits::Args>{});
        return detail::bind_function(std::move(name), fn);
    }

    Access access_ = Access::Internal;
    AccessPolicy policy_ = nullptr;
    std::deque<std::pair<std::type_index, void (*)(Registration&)>> pending_;
    std::vector<detail::ContainerDraft> containers_;
    std::deque<detail::TypeDraft> types_;
    std::deque<detail::FunctionDraft> functions_;
    Declaration* current_{};
    detail::FunctionDraft* function_{};
    std::string error_;

    Registration& select(Declaration& d, DeclarationKind kind, detail::FunctionDraft* f = nullptr) {
        const bool member = kind != DeclarationKind::Function && kind != DeclarationKind::Type;
        const std::string_view owner = member ? std::string_view(types_.back().info.name) : std::string_view{};
        d.access = policy_ ? policy_(kind, owner, d.name) : access_;
        current_ = &d;
        function_ = f;
        return *this;
    }

    template <class T>
    bool matches(TypeKind kind) const {
        return !types_.empty() && types_.back().type == typeid(T) && types_.back().info.kind == kind;
    }

    template <class T>
    Registration& declare(std::string name, TypeKind kind) {
        auto& type = types_.emplace_back();
        type.info.name = std::move(name);
        type.info.kind = kind;
        type.type = typeid(T);
        return select(type.info, DeclarationKind::Type);
    }
};

}  // namespace Corona::Reflection
