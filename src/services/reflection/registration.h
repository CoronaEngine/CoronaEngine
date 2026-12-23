#pragma once

#include <deque>
#include <ranges>

#include "detail/invoker.h"
#include "detail/container.h"

namespace Corona::Reflection {

namespace detail {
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
    std::vector<FunctionDraft> methods;
    std::vector<PropertyDraft> properties;
};
}  // namespace detail

class Registration {
   public:
    Registration() = default;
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
        auto& type = types_.back();
        detail::collect_containers<std::remove_cv_t<T>>(containers_);
        type.field_types.emplace_back(typeid(T));
        auto& field = type.info.fields.emplace_back();
        field.name = std::move(name);
        field.read = [member](const Value& v) -> Value { return v.get<C>().*member; };
        if constexpr (std::is_assignable_v<T&, const T&>) {
            field.write = [member](Value& v, const Value& x) {
                C copy = v.get<C>();
                copy.*member = detail::unpack<T>(x);
                v = std::move(copy);
            };
        }
        return select(field);
    }

    // Keep the SDK storage private while exposing a different, registered value type.
    template <class C, class T, class Read, class Write>
    Registration& mapped_field(std::string name, T C::* member, Read read, Write write) {
        using Wire = std::remove_cvref_t<std::invoke_result_t<Read, const T&>>;
        if (!matches<C>(TypeKind::Structure) || !member) {
            error_ = "invalid mapped field " + name;
            return *this;
        }
        auto& type = types_.back();
        detail::collect_containers<Wire>(containers_);
        type.field_types.emplace_back(typeid(Wire));
        auto& field = type.info.fields.emplace_back();
        field.name = std::move(name);
        field.read = [member, read](const Value& v) -> Value { return read(v.get<C>().*member); };
        field.write = [member, write](Value& v, const Value& x) {
            C copy = v.get<C>();
            write(copy.*member, x.get<Wire>());
            v = std::move(copy);
        };
        return select(field);
    }

    template <class C, class T, class Wire = T>
    Registration& optional_field(std::string name, std::optional<T> C::* member,
                                 Wire (*encode)(const T&) = [](const T& x) { return x; },
                                 T (*decode)(const Wire&) = [](const Wire& x) { return x; }) {
        if (!encode || !decode) {
            error_ = "invalid optional field " + name;
            return *this;
        }
        return mapped_field(std::move(name), member,
            [encode](const std::optional<T>& x) -> std::optional<Wire> {
                if (x) return encode(*x);
                return std::nullopt;
            },
            [decode](std::optional<T>& dest, const std::optional<Wire>& value) {
                if (value) dest = decode(*value);
                else dest.reset();
            }).meta("nullable", true);
    }

    template <class F>
    Registration& function(std::string name, F fn) {
        auto& f = functions_.emplace_back(bind(std::move(name), fn));
        return select(f.info, &f);
    }

    Registration& function(std::string name, std::function<Value(const std::vector<Value>&)> fn,
                           std::vector<Parameter> params, bool variadic = false) {
        auto& f = functions_.emplace_back();
        f.info.name = std::move(name);
        f.info.is_variadic = variadic;
        f.params = std::move(params);
        f.named = f.params.size();
        if (fn) f.invoke = [fn = std::move(fn)](void*, const std::vector<Value>& args) {
            return fn(args);
        };
        return select(f.info, &f);
    }

    template <class F>
    Registration& method(std::string name, F fn) {
        if (!matches<typename detail::Traits<F>::Owner>(TypeKind::Object)) {
            error_ = "invalid method " + name;
            return *this;
        }
        auto& f = types_.back().methods.emplace_back(bind(std::move(name), fn));
        return select(f.info, &f);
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
        return select(p.info);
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

    Registration& expose_to_scripts() {
        if (current_)
            current_->scripts = true;
        else
            error_ = "missing declaration";
        return *this;
    }

    Registration& expose_to_editor() {
        if (current_)
            current_->editor = true;
        else
            error_ = "missing declaration";
        return *this;
    }

   private:
    friend class Registry;

    void swap(Registration& other) {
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

    std::vector<detail::ContainerDraft> containers_;
    std::deque<detail::TypeDraft> types_;
    std::deque<detail::FunctionDraft> functions_;
    Declaration* current_{};
    detail::FunctionDraft* function_{};
    std::string error_;

    Registration& select(Declaration& d, detail::FunctionDraft* f = nullptr) {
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
        return select(type.info);
    }
};

}  // namespace Corona::Reflection
