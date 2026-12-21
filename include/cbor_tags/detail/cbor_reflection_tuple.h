#pragma once

#include <array>
#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

namespace cbor::tags {

namespace detail {

template <bool CheckNoexcept, typename T> constexpr auto aggregate_fields(T &&object);

template <typename T> struct tuple_field {
    using type = std::remove_cv_t<T>;

    static constexpr T &&forward(T &field) noexcept { return std::forward<T>(field); }
};

// A C array cannot be moved as a unit. Convert directly into the tuple's
// std::array so each element moves only once, including in nested arrays.
template <typename T, std::size_t N> struct tuple_field<T[N]> {
    using element = tuple_field<T>;
    using type    = std::array<typename element::type, N>;

    T (&values)[N];

    static constexpr tuple_field forward(T (&field)[N]) noexcept { return {field}; }

    constexpr operator type() const
        noexcept(std::is_nothrow_constructible_v<typename element::type, decltype(element::forward(values[0]))>) {
        return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            return type{typename element::type(element::forward(values[Is]))...};
        }(std::make_index_sequence<N>{});
    }
};

// Query the same construction used for rvalues without building an intermediate tuple.
template <bool CheckNoexcept, typename... Fields> constexpr auto materialize_fields(Fields &&...fields) {
    using result = std::tuple<typename tuple_field<Fields>::type...>;

    if constexpr (CheckNoexcept) {
        return std::bool_constant<noexcept(result{tuple_field<Fields>::forward(fields)...})>{};
    } else {
        return result{tuple_field<Fields>::forward(fields)...};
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
