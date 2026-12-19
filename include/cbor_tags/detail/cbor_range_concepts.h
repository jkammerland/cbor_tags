#pragma once

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>

// Recognize Boost's fixed array without making Boost a dependency.
namespace boost {
template <typename T, std::size_t N> class array;
}

namespace cbor::tags {
template <typename T, std::size_t Min, std::size_t Max> struct bounded_size;
template <typename T> struct dynamic_bounded_size;
} // namespace cbor::tags

namespace cbor::tags::detail {

template <typename T> struct iterator_type {
    using type = std::ranges::iterator_t<const std::remove_cvref_t<T>>;
};

template <typename T>
concept HasValueType = requires { typename T::value_type; };

template <typename T>
concept HasMapTypes = requires {
    typename T::key_type;
    typename T::mapped_type;
};

template <typename T>
concept HasSizeType = requires { typename T::size_type; };

template <typename T>
concept HasAllocator = requires(T &container) { container.get_allocator(); };

template <typename T>
concept HasMaxSize = requires(T &container) { container.max_size(); };

template <typename T>
concept RangeByteLike =
    std::same_as<std::remove_cvref_t<T>, std::byte> ||
    (std::integral<std::remove_cvref_t<T>> && sizeof(std::remove_cvref_t<T>) == 1 && !std::same_as<std::remove_cvref_t<T>, bool>);

template <typename T>
concept ByteLikeRange =
    std::ranges::input_range<std::remove_cvref_t<T>> && RangeByteLike<std::ranges::range_value_t<std::remove_cvref_t<T>>>;

template <std::size_t Index, typename T>
concept HasTupleAccess = requires(T &&value) { std::get<Index>(std::forward<T>(value)); };

template <typename T>
concept TuplePairLike = requires {
    typename std::tuple_size<std::remove_cvref_t<T>>::type;
    requires std::tuple_size_v<std::remove_cvref_t<T>> == 2;
} && HasTupleAccess<0, T> && HasTupleAccess<1, T>;

template <typename T>
concept MemberPairLike = requires(T &&value) {
    std::forward<T>(value).first;
    std::forward<T>(value).second;
};

template <typename T>
concept PairLike = TuplePairLike<T> || MemberPairLike<T>;

template <typename Pair> constexpr decltype(auto) pair_first(Pair &&pair) {
    if constexpr (HasTupleAccess<0, Pair>) {
        return std::get<0>(std::forward<Pair>(pair));
    } else {
        return (std::forward<Pair>(pair).first);
    }
}

template <typename Pair> constexpr decltype(auto) pair_second(Pair &&pair) {
    if constexpr (HasTupleAccess<1, Pair>) {
        return std::get<1>(std::forward<Pair>(pair));
    } else {
        return (std::forward<Pair>(pair).second);
    }
}

template <typename T>
concept PairLikeRange =
    std::ranges::input_range<std::remove_cvref_t<T>> && PairLike<std::ranges::range_reference_t<std::remove_cvref_t<T>>>;

template <class T> constexpr bool is_optional_v                   = false;
template <class T> constexpr bool is_optional_v<std::optional<T>> = true;

template <typename T, bool IsStringBase, bool IsOptional>
concept RangeOfCborValuesBase =
    std::ranges::range<std::remove_cvref_t<T>> && std::is_class_v<std::remove_cvref_t<T>> && !IsStringBase && !IsOptional;

template <typename T, bool IsRangeOfCborValuesBase>
concept MapLikeContainer = IsRangeOfCborValuesBase && requires(std::remove_cvref_t<T> t) {
    typename std::remove_cvref_t<T>::key_type;
    typename std::remove_cvref_t<T>::mapped_type;
    requires PairLike<std::ranges::range_reference_t<std::remove_cvref_t<T>>>;
    t.find(std::declval<typename std::remove_cvref_t<T>::key_type>());
};

template <typename T> inline constexpr bool is_bounded_size_v = false;

template <typename T, std::size_t Min, std::size_t Max> inline constexpr bool is_bounded_size_v<bounded_size<T, Min, Max>> = true;

template <typename T> inline constexpr bool is_dynamic_bounded_size_v = false;

template <typename T> inline constexpr bool is_dynamic_bounded_size_v<dynamic_bounded_size<T>> = true;

template <typename T> struct is_static_array : std::false_type {};

template <typename T, std::size_t N> struct is_static_array<std::array<T, N>> : std::true_type {
    static constexpr std::size_t extent = N;
};

template <typename T, std::size_t N> struct is_static_array<boost::array<T, N>> : std::true_type {
    static constexpr std::size_t extent = N;
};

template <typename T> struct is_fixed_array_span : std::false_type {};

template <typename T, std::size_t Extent> struct is_fixed_array_span<std::span<T, Extent>> : std::bool_constant<!std::is_const_v<T>> {};

template <typename T> constexpr bool is_fixed_array_span_v = is_fixed_array_span<std::remove_cvref_t<T>>::value;

template <typename T> struct is_static_extent_span : std::false_type {};

template <typename T, std::size_t Extent>
struct is_static_extent_span<std::span<T, Extent>> : std::bool_constant<Extent != std::dynamic_extent> {};

template <typename T> constexpr bool is_static_extent_span_v = is_static_extent_span<std::remove_cvref_t<T>>::value;

template <typename T> struct is_segment_output_buffer : std::false_type {};

} // namespace cbor::tags::detail
