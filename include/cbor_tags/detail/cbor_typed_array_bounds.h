#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/rfc8746/types.h"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace cbor::tags::rfc8746::detail {

template <typename Dimensions> [[nodiscard]] bool dimension_product(const Dimensions &dimensions, std::size_t &product) {
    product = 1U;
    for (const auto dimension : dimensions) {
        const auto value = static_cast<std::uintmax_t>(dimension);
        if (value == 0U || value > static_cast<std::uintmax_t>(std::numeric_limits<std::size_t>::max())) {
            return false;
        }
        const auto size_value = static_cast<std::size_t>(value);
        if (product > (std::numeric_limits<std::size_t>::max() / size_value)) {
            return false;
        }
        product *= size_value;
    }
    return true;
}

template <typename Payload>
concept HasPayloadSize = requires(const Payload &payload) {
    { payload.size() } -> std::convertible_to<std::size_t>;
};

template <typename Payload>
concept HasPayloadValuesSize = requires(const Payload &payload) {
    { std::ranges::size(payload.values()) } -> std::convertible_to<std::size_t>;
};

template <typename Payload> [[nodiscard]] std::optional<std::size_t> payload_element_count(const Payload &payload) {
    using payload_type = std::remove_cvref_t<Payload>;
    if constexpr (HasPayloadSize<Payload>) {
        return static_cast<std::size_t>(payload.size());
    } else if constexpr (HasPayloadValuesSize<Payload>) {
        return static_cast<std::size_t>(std::ranges::size(payload.values()));
    } else if constexpr (is_homogeneous_array_wrapper<payload_type>::value) {
        return payload_element_count(payload.values());
    } else if constexpr (std::ranges::sized_range<const payload_type>) {
        return static_cast<std::size_t>(std::ranges::size(payload));
    } else {
        return std::nullopt;
    }
}

template <typename T, typed_array_byte_order ByteOrder> [[nodiscard]] constexpr std::uint64_t typed_array_element_byte_size() {
    using value_type = std::remove_cv_t<T>;
    using bit_type   = typename typed_array_traits<value_type, ByteOrder>::bit_type;
    return static_cast<std::uint64_t>(sizeof(bit_type));
}

struct element_count_bounds {
    std::size_t min;
    std::size_t max;
};

template <typename T, typed_array_byte_order ByteOrder>
[[nodiscard]] constexpr status_code bounded_typed_array_payload_size_status(std::uint64_t payload_size, element_count_bounds bounds) {
    const auto [min, max]       = bounds;
    constexpr auto element_size = typed_array_element_byte_size<T, ByteOrder>();
    constexpr auto max_elements = std::numeric_limits<std::uint64_t>::max() / element_size;
    if (std::cmp_greater(min, max_elements)) {
        return status_code::size_limit_exceeded;
    }

    const auto min_bytes = static_cast<std::uint64_t>(min) * element_size;
    if (payload_size < min_bytes) {
        return status_code::size_limit_exceeded;
    }
    if (!std::cmp_greater(max, max_elements)) {
        const auto max_bytes = static_cast<std::uint64_t>(max) * element_size;
        if (payload_size > max_bytes) {
            return status_code::size_limit_exceeded;
        }
    }
    return status_code::success;
}

template <std::size_t Min, std::size_t Max, typename T, typed_array_byte_order ByteOrder>
consteval void validate_static_typed_array_bounds() {
    constexpr auto element_size = typed_array_element_byte_size<T, ByteOrder>();
    static_assert(Min <= (std::numeric_limits<std::uint64_t>::max() / element_size),
                  "bounded_size typed-array minimum byte size overflows uint64_t");
    static_assert(Max <= (std::numeric_limits<std::uint64_t>::max() / element_size),
                  "bounded_size typed-array maximum byte size overflows uint64_t");
}

template <typename Dimensions, typename Array>
[[nodiscard]] bool valid_multi_dimensional_shape(const Dimensions &dimensions, const Array &array) {
    std::size_t expected_count{};
    if (!dimension_product(dimensions, expected_count)) {
        return false;
    }
    const auto observed_count = payload_element_count(array);
    return !observed_count || *observed_count == expected_count;
}

template <typename Dimensions, typename Array>
void validate_multi_dimensional_shape_or_throw(const Dimensions &dimensions, const Array &array) {
    if (!valid_multi_dimensional_shape(dimensions, array)) {
        throw std::invalid_argument("RFC 8746 multi-dimensional array dimensions do not match payload element count");
    }
}

template <typename Dimensions, typename Array>
[[nodiscard]] status_code validate_multi_dimensional_shape_status(const Dimensions &dimensions, const Array &array) {
    return valid_multi_dimensional_shape(dimensions, array) ? status_code::success : status_code::unexpected_group_size;
}

} // namespace cbor::tags::rfc8746::detail
