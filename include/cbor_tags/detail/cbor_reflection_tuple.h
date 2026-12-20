#pragma once

#include <tuple>
#include <type_traits>
#include <utility>

namespace cbor::tags {

namespace detail {

template <bool CheckNoexcept, typename T> constexpr auto aggregate_fields(T &&object);

// Query the same construction used for rvalues without building an intermediate tuple.
template <bool CheckNoexcept, typename... Fields> constexpr auto materialize_fields(Fields &&...fields) {
    using result = std::tuple<std::conditional_t<std::is_lvalue_reference_v<Fields>, Fields, std::remove_cv_t<Fields>>...>;

    if constexpr (CheckNoexcept) {
        return std::bool_constant<noexcept(result{std::forward<Fields>(fields)...})>{};
    } else {
        return result{std::forward<Fields>(fields)...};
    }
}

// The member expression supplies the object's cv-qualification. Its declared
// type distinguishes a borrowed lvalue reference from a named rvalue reference.
template <bool CheckNoexcept, typename T, typename... Declared, typename... Fields> constexpr auto forward_fields(Fields &...fields) {
    if constexpr (std::is_lvalue_reference_v<T>) {
        return std::tie(fields...);
    } else {
        return detail::materialize_fields<CheckNoexcept>(
            std::forward<std::conditional_t<std::is_lvalue_reference_v<Declared>, Fields &, Fields>>(fields)...);
    }
}

// Borrowing fields never needs to instantiate their owning tuple constructors.
template <typename T> consteval bool tuple_nothrow() {
    if constexpr (std::is_lvalue_reference_v<T>) {
        return true;
    } else {
        return decltype(detail::aggregate_fields<true>(std::declval<T>()))::value;
    }
}

} // namespace detail

template <typename T> constexpr auto to_tuple(T &&object) noexcept(detail::tuple_nothrow<T>()) {
    return detail::aggregate_fields<false>(std::forward<T>(object));
}

} // namespace cbor::tags
