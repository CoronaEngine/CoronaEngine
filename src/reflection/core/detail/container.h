#pragma once

#include "invoker.h"

namespace Corona::Reflection::detail {

// Store the element type separately until the registration batch has type IDs.
struct ContainerDraft {
    std::type_index element;
    TypeInfo info;
};

template <class T>
struct Container {};

template <class T>
struct Container<std::vector<T>> {
    using Element = T;
    static constexpr TypeKind kind = TypeKind::List;
};

template <class T>
struct Container<std::map<std::string, T>> {
    using Element = T;
    static constexpr TypeKind kind = TypeKind::Map;
};

template <class T>
struct Container<std::optional<T>> {
    using Element = T;
    static constexpr TypeKind kind = TypeKind::Optional;
};

template <class C>
void collect_containers(std::vector<ContainerDraft>& drafts) {
    using Shape = Container<C>;
    if constexpr (requires { typename Shape::Element; }) {
        using T = typename Shape::Element;
        for (const auto& draft : drafts)
            if (draft.info.native == typeid(C)) return;
        collect_containers<T>(drafts);
        auto& info = drafts.emplace_back(ContainerDraft{typeid(T), {}}).info;
        if constexpr (requires { typename WeakResult<T>::Target; }) {
            using Object = typename WeakResult<T>::Target;
            static_assert(!std::is_const_v<Object>, "reflected objects must be mutable");
            drafts.back().element = typeid(Object);
            info.wrap_element = &FunctionDraft::wrap<Object>;
        }
        info.native = typeid(C);
        info.kind = Shape::kind;
        info.pack = [](const Elements& elements) -> Value {
            C result;
            if constexpr (Shape::kind == TypeKind::Optional) {
                if (!elements.items.empty()) result.emplace(elements.items.front().get<T>());
            } else if constexpr (Shape::kind == TypeKind::List) {
                result.reserve(elements.items.size());
                for (const auto& item : elements.items) result.push_back(item.get<T>());
            } else {
                for (size_t i = 0; i < elements.items.size(); ++i)
                    result.emplace(elements.keys[i], elements.items[i].get<T>());
            }
            return result;
        };
        info.unpack = [](const Value& value) {
            const auto& source = value.get<C>();
            Elements result;
            if constexpr (Shape::kind == TypeKind::Optional) {
                if (source) result.items.emplace_back(*source);
            } else if constexpr (Shape::kind == TypeKind::List) {
                result.items.reserve(source.size());
                for (const auto& item : source) result.items.emplace_back(item);
            } else {
                result.items.reserve(source.size());
                result.keys.reserve(source.size());
                for (const auto& [key, item] : source) {
                    result.keys.push_back(key);
                    result.items.emplace_back(item);
                }
            }
            return result;
        };
    }
}

template <class R, class... Args>
void collect_signature(std::vector<ContainerDraft>& drafts, std::type_identity<std::tuple<Args...>>) {
    collect_containers<std::remove_cvref_t<R>>(drafts);
    (collect_containers<std::remove_cvref_t<Args>>(drafts), ...);
}

}  // namespace Corona::Reflection::detail
