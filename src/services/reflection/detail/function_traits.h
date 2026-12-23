#pragma once

#include <tuple>
#include <type_traits>

namespace Corona::Reflection::detail {

template <class F>
struct Traits;

template <class R, class... A>
struct Traits<R (*)(A...)> {
    using Result = R;
    using Args = std::tuple<A...>;
    using Owner = void;
    static constexpr bool is_const = false;
    static constexpr bool supported =
        !std::is_reference_v<R> && !std::is_pointer_v<R> &&
        ((!std::is_pointer_v<std::remove_cvref_t<A>> &&
          (!std::is_reference_v<A> ||
           (std::is_lvalue_reference_v<A> && std::is_const_v<std::remove_reference_t<A>>))) &&
         ...);
};

template <class R, class... A>
struct Traits<R (*)(A...) noexcept> : Traits<R (*)(A...)> {};

template <class C, class R, class... A>
struct Traits<R (C::*)(A...)> : Traits<R (*)(A...)> {
    using Owner = C;
};

template <class C, class R, class... A>
struct Traits<R (C::*)(A...) const> : Traits<R (C::*)(A...)> {
    static constexpr bool is_const = true;
};

template <class C, class R, class... A>
struct Traits<R (C::*)(A...) noexcept> : Traits<R (C::*)(A...)> {};

template <class C, class R, class... A>
struct Traits<R (C::*)(A...) const noexcept> : Traits<R (C::*)(A...) const> {};

}  // namespace Corona::Reflection::detail
