#pragma once

#include <tuple>
#include <type_traits>
#include <utility>

namespace cbor::tags {

namespace detail {

template <typename T> constexpr auto aggregate_fields(T &&object) noexcept;

// The member expression supplies the object's cv-qualification. Its declared
// type distinguishes a borrowed lvalue reference from a named rvalue reference.
template <typename T, typename... Declared, typename... Fields> constexpr auto forward_fields(Fields &...fields) noexcept {
    if constexpr (std::is_lvalue_reference_v<T>) {
        return std::tie(fields...);
    } else {
        return std::forward_as_tuple(std::forward<std::conditional_t<std::is_lvalue_reference_v<Declared>, Fields &, Fields>>(fields)...);
    }
}

// The backends forward value members of rvalues as xvalues. Only lvalue
// references can pass through to the public tuple without materialization.
template <typename... Fields>
using reflected_tuple = std::tuple<std::conditional_t<std::is_lvalue_reference_v<Fields>, Fields, std::remove_cvref_t<Fields>>...>;

template <typename... Fields>
constexpr auto
materialize_fields(std::tuple<Fields...> &&fields) noexcept(std::is_nothrow_constructible_v<reflected_tuple<Fields...>, Fields...>)
    -> reflected_tuple<Fields...> {
    return std::apply([](Fields... members) { return reflected_tuple<Fields...>{std::forward<Fields>(members)...}; }, std::move(fields));
}

} // namespace detail

template <typename T>
constexpr auto to_tuple(T &&object) noexcept(std::is_lvalue_reference_v<T> ||
                                             noexcept(detail::materialize_fields(detail::aggregate_fields(std::forward<T>(object))))) {
    if constexpr (std::is_lvalue_reference_v<T>) {
        return detail::aggregate_fields(object);
    } else {
        return detail::materialize_fields(detail::aggregate_fields(std::forward<T>(object)));
    }
}

} // namespace cbor::tags
