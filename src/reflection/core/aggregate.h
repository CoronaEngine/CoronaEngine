#pragma once

#include <boost/pfr/core.hpp>
#include <boost/pfr/core_name.hpp>

#include <string_view>
#include <type_traits>
#include <utility>

namespace Corona::Reflection {

template <class Owner, std::size_t I>
struct AggregateField {
    using Type = std::remove_cv_t<boost::pfr::tuple_element_t<I, Owner>>;
    static constexpr std::string_view name = boost::pfr::get_name<I, Owner>();

    constexpr decltype(auto) operator()(auto& value) const {
        return boost::pfr::get<I>(value);
    }
};

struct AggregateFields {
    template <class T, class Visit>
    static void each(Visit visit) {
        [&]<std::size_t... I>(std::index_sequence<I...>) {
            (visit(AggregateField<T, I>{}), ...);
        }(std::make_index_sequence<boost::pfr::tuple_size_v<T>>{});
    }

    template <class T>
    static const T& read(const T& value) { return value; }

    template <class T>
    static void write(T& dest, const T& value) { dest = value; }
};

}  // namespace Corona::Reflection
