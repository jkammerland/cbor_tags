#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/detail/cbor_extension_decode.h"
#include "cbor_tags/detail/cbor_typed_array_payload.h"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

namespace cbor::tags::detail {

// Associative insertion cannot preserve a typed array's order and duplicates.
template <typename R>
concept TypedArraySequenceRange = std::ranges::forward_range<R> && (!requires { typename std::remove_cvref_t<R>::key_type; });

template <typename R>
concept TypedArrayWritableRange =
    TypedArraySequenceRange<R> && std::same_as<std::ranges::range_reference_t<R>, std::ranges::range_value_t<R> &>;

template <typename R>
concept TypedArrayBackAppendableRange = requires(R &range, std::ranges::range_value_t<R> value) {
    range.clear();
    range.push_back(value);
};

template <typename R>
concept TypedArrayAfterAppendableRange = requires(R &range, std::ranges::range_value_t<R> value) {
    range.clear();
    range.before_begin();
    { range.insert_after(range.before_begin(), value) } -> std::same_as<decltype(range.before_begin())>;
};

template <typename R>
concept TypedArrayAppendableRange = TypedArrayBackAppendableRange<R> || TypedArrayAfterAppendableRange<R>;

// The exact overload must accept this receiver. A const descriptor may
// expose only a narrower overload even when the mutable type accepts size_t.
template <typename R>
concept TypedArrayCountResizableRange = std::ranges::contiguous_range<R> && requires(R &range) {
    { static_cast<void (std::remove_cvref_t<R>::*)(std::size_t)>(&std::remove_cvref_t<R>::resize) } -> std::invocable<R &, std::size_t>;
    range.resize(std::size_t{});
};

template <typename R>
concept TypedArrayDestinationRange = TypedArrayWritableRange<R>;

template <typename R>
concept TypedArrayCapacityLimitedRange = requires(R &range) {
    { range.full() } -> std::convertible_to<bool>;
    static_cast<std::uint64_t>(range.capacity());
};

// The ordinary decoder passes a converted size, the resumable decoder a named count.
template <typename Range, typename Count>
concept ReservableTypedArrayRange = requires(Range &range, Count &&count) { range.reserve(std::forward<Count>(count)); };

template <typename R> [[nodiscard]] constexpr std::uint64_t typed_array_range_size(R &range) {
    return static_cast<std::uint64_t>(std::ranges::distance(range));
}

// Validate the declared destination extent before consuming or changing values.
template <TypedArrayDestinationRange R> [[nodiscard]] status_code typed_array_destination_size_status(R &range, std::uint64_t count) {
    if constexpr (TypedArrayAppendableRange<R>) {
        if constexpr (HasMaxSize<R>) {
            if (std::cmp_greater(count, range.max_size())) {
                return status_code::size_limit_exceeded;
            }
        }
        // Full/capacity sequences can overwrite their oldest elements on
        // push_back. Reject excess values before touching a circular buffer.
        if constexpr (TypedArrayCapacityLimitedRange<R>) {
            if (count > static_cast<std::uint64_t>(range.capacity())) {
                return status_code::size_limit_exceeded;
            }
        }
    } else if (count != typed_array_range_size(range)) {
        return status_code::unexpected_group_size;
    }
    return status_code::success;
}

template <rfc8746::typed_array_byte_order ByteOrder, typename Decoder, TypedArrayDestinationRange R>
[[nodiscard]] status_code decode_typed_array_range(Decoder &dec, R &range, std::uint64_t byte_count) {
    using value_type  = std::ranges::range_value_t<R>;
    const auto count  = byte_count / sizeof(value_type);
    auto       status = typed_array_destination_size_status(range, count);
    if (status != status_code::success) {
        return status;
    }

    status = require_extension_payload_bytes(dec, byte_count);
    if (status != status_code::success) {
        return status;
    }

    // A complete contiguous input can be copied straight into existing storage.
    constexpr bool resize_contiguous = TypedArrayCountResizableRange<R>;
    if constexpr (IsContiguous<typename Decoder::input_buffer_type> && std::ranges::contiguous_range<R> &&
                  (!TypedArrayAppendableRange<R> || resize_contiguous)) {
        if constexpr (TypedArrayAppendableRange<R>) {
            range.resize(static_cast<std::size_t>(count));
            if (typed_array_range_size(range) != count)
                return status_code::unexpected_group_size;
        }
        return consume_extension_bstring_payload(dec, byte_count, [&](auto &&payload) {
            if (byte_count == 0U) {
                return status_code::success;
            }
            const auto *bytes = reinterpret_cast<const std::byte *>(std::ranges::data(payload));
            rfc8746::detail::read_endian_payload_to<ByteOrder>(std::span{std::ranges::data(range), static_cast<std::size_t>(count)},
                                                               {bytes, static_cast<std::size_t>(byte_count)});
            return status_code::success;
        });
    } else {
        if constexpr (TypedArrayAppendableRange<R>) {
            // Unsized input must not trigger allocation from its header alone.
            if constexpr (IsContiguous<typename Decoder::input_buffer_type> ||
                          std::ranges::sized_range<const typename Decoder::input_buffer_type>) {
                if constexpr (ReservableTypedArrayRange<R, std::size_t>) {
                    range.reserve(static_cast<std::size_t>(count));
                }
            }
            range.clear();
        }

        auto consume_values = [&](auto write_value) {
            for (std::uint64_t index = 0; index < count; ++index) {
                // Commit only complete elements; a truncated element consumes
                // its available bytes without writing a destination element.
                std::array<std::byte, sizeof(value_type)> bytes{};
                for (auto &byte : bytes) {
                    if (decoder_at_end(dec)) {
                        return status_code::incomplete;
                    }
                    byte = static_cast<std::byte>(dec.read_uint8());
                }
                write_value(rfc8746::detail::from_endian<ByteOrder, value_type>(bytes));
            }
            return status_code::success;
        };

        if constexpr (TypedArrayBackAppendableRange<R>) {
            return consume_values([&](value_type value) { range.push_back(value); });
        } else if constexpr (TypedArrayAfterAppendableRange<R>) {
            auto cursor = range.before_begin();
            return consume_values([&](value_type value) { cursor = range.insert_after(cursor, value); });
        } else {
            auto cursor = std::ranges::begin(range);
            return consume_values([&](value_type value) {
                *cursor = value;
                ++cursor;
            });
        }
    }
}

} // namespace cbor::tags::detail
