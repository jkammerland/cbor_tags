#pragma once

#include "cbor_tags/detail/cbor_extension_decode.h"
#include "cbor_tags/rfc8746/types.h"

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace cbor::tags::rfc8746::detail {

template <typename R>
concept TypedArrayPayloadRange =
    std::ranges::view<R> && std::copy_constructible<R> && std::ranges::forward_range<const R> && tags::detail::ByteLikeRange<const R>;

// Bulk materialization creates a vector of the final size before filling it.
// Keep element-wise construction for custom values with stricter requirements.
template <typename T, typename R>
concept BulkCopyableTypedArrayView =
    std::ranges::contiguous_range<const R> && std::ranges::sized_range<const R> &&
    tags::detail::RangeByteLike<std::ranges::range_reference_t<const R>> &&
    !std::is_volatile_v<std::remove_reference_t<std::ranges::range_reference_t<const R>>> && !std::same_as<T, bool> &&
    (std::is_trivially_default_constructible_v<T> || std::same_as<T, float128_t>) && std::is_trivially_move_assignable_v<T>;

template <typename Decoder, typename R>
concept DecodableTypedArrayPayloadRange =
    TypedArrayPayloadRange<R> &&
    ((std::ranges::contiguous_range<const R> && !IsContiguous<typename Decoder::input_buffer_type>) ||
     (requires(Decoder &dec, std::uint64_t length) { R{dec.decode_bstring_payload(length)}; } &&
      (std::ranges::sized_range<const R> ||
       std::same_as<R, std::remove_cvref_t<decltype(std::declval<Decoder &>().decode_bstring_payload(std::uint64_t{}))>>)));

template <TypedArrayPayloadRange R> [[nodiscard]] constexpr bool payload_range_size_matches(const R &payload, std::size_t expected_size) {
    if constexpr (std::ranges::sized_range<const R>) {
        return static_cast<std::size_t>(std::ranges::size(payload)) == expected_size;
    } else {
        return true;
    }
}

// Contiguous input gives spans. Everything else names its own bstr view,
// resumable decoders too since they have no input buffer.
template <typename Decoder> struct typed_array_payload_view {
    using type = typename Decoder::bstr_view_t;
};
template <typename Decoder>
    requires IsContiguous<typename Decoder::input_buffer_type>
struct typed_array_payload_view<Decoder> {
    using type = std::span<const std::byte>;
};

template <typename Decoder> using typed_array_payload_view_t = typename typed_array_payload_view<std::remove_cvref_t<Decoder>>::type;

template <typed_array_byte_order> inline constexpr bool native_matches_byte_order           = false;
template <> inline constexpr bool native_matches_byte_order<typed_array_byte_order::little> = std::endian::native == std::endian::little;
template <> inline constexpr bool native_matches_byte_order<typed_array_byte_order::big>    = std::endian::native == std::endian::big;

template <typename BitType> [[nodiscard]] BitType byteswap_bits(BitType value) noexcept {
    static_assert(std::is_unsigned_v<BitType> || std::same_as<BitType, std::array<std::byte, 16>>);
    if constexpr (std::same_as<BitType, std::array<std::byte, 16>>) {
        std::ranges::reverse(value);
        return value;
    } else {
#if defined(__GNUC__) || defined(__clang__)
        if constexpr (sizeof(BitType) == 2U) {
            return static_cast<BitType>(__builtin_bswap16(static_cast<std::uint16_t>(value)));
        } else if constexpr (sizeof(BitType) == 4U) {
            return static_cast<BitType>(__builtin_bswap32(static_cast<std::uint32_t>(value)));
        } else if constexpr (sizeof(BitType) == 8U) {
            return static_cast<BitType>(__builtin_bswap64(static_cast<std::uint64_t>(value)));
        } else {
            return value;
        }
#elif defined(_MSC_VER)
        if constexpr (sizeof(BitType) == 2U) {
            return static_cast<BitType>(::_byteswap_ushort(static_cast<unsigned short>(value)));
        } else if constexpr (sizeof(BitType) == 4U) {
            return static_cast<BitType>(::_byteswap_ulong(static_cast<unsigned long>(value)));
        } else if constexpr (sizeof(BitType) == 8U) {
            return static_cast<BitType>(::_byteswap_uint64(static_cast<unsigned __int64>(value)));
        } else {
            return value;
        }
#else
        if constexpr (sizeof(BitType) == 2U) {
            return static_cast<BitType>(((value & BitType{0x00FFU}) << 8U) | ((value & BitType{0xFF00U}) >> 8U));
        } else if constexpr (sizeof(BitType) == 4U) {
            return static_cast<BitType>(((value & BitType{0x000000FFU}) << 24U) | ((value & BitType{0x0000FF00U}) << 8U) |
                                        ((value & BitType{0x00FF0000U}) >> 8U) | ((value & BitType{0xFF000000U}) >> 24U));
        } else if constexpr (sizeof(BitType) == 8U) {
            return static_cast<BitType>(
                ((value & BitType{0x00000000000000FFULL}) << 56U) | ((value & BitType{0x000000000000FF00ULL}) << 40U) |
                ((value & BitType{0x0000000000FF0000ULL}) << 24U) | ((value & BitType{0x00000000FF000000ULL}) << 8U) |
                ((value & BitType{0x000000FF00000000ULL}) >> 8U) | ((value & BitType{0x0000FF0000000000ULL}) >> 24U) |
                ((value & BitType{0x00FF000000000000ULL}) >> 40U) | ((value & BitType{0xFF00000000000000ULL}) >> 56U));
        } else {
            return value;
        }
#endif
    }
}

// Volatile elements require individual loads or stores in either byte order.
template <typename T, typename Word>
concept BulkSwappableElement =
    !std::is_volatile_v<T> && (std::is_arithmetic_v<T> || std::same_as<T, float16_t>) &&
    (std::same_as<Word, std::uint16_t> || std::same_as<Word, std::uint32_t> || std::same_as<Word, std::uint64_t>);

// Wire payloads can be unaligned. Fixed-width copies let the compiler vectorize
// the byte swaps without forming typed pointers into the byte string.
template <typename Word> inline void copy_swapped_words(std::byte *destination, const std::byte *source, std::size_t count) noexcept {
    for (std::size_t index = 0; index < count; ++index) {
        Word word{};
        std::memcpy(&word, source + index * sizeof(Word), sizeof(Word));
        word = byteswap_bits(word);
        std::memcpy(destination + index * sizeof(Word), &word, sizeof(Word));
    }
}

template <typename Word> void copy_swapped_payload(std::span<std::byte> destination, std::span<const std::byte> source) noexcept {
    const auto count = source.size() / sizeof(Word);

#if defined(__x86_64__) && defined(__linux__) && (defined(__GNUC__) || defined(__clang__))
    // Four 32-byte vectors amortize dispatch. Compile only the inner loop for AVX2.
    if (source.size() >= 128U && __builtin_cpu_supports("avx2")) {
        const auto copy_avx2 = [](std::byte *out, const std::byte *in, std::size_t words)
                                   __attribute__((target("avx2"))) { copy_swapped_words<Word>(out, in, words); };
        copy_avx2(destination.data(), source.data(), count);
        return;
    }
#endif

    copy_swapped_words<Word>(destination.data(), source.data(), count);
}

template <typed_array_byte_order ByteOrder, typename BitType> [[nodiscard]] BitType native_to_wire_bits(BitType bits) noexcept {
    if constexpr (sizeof(BitType) != 1U && !native_matches_byte_order<ByteOrder> &&
                  (std::is_unsigned_v<BitType> || std::same_as<BitType, std::array<std::byte, 16>>)) {
        return byteswap_bits(bits);
    } else {
        return bits;
    }
}

template <typed_array_byte_order ByteOrder, typename BitType> [[nodiscard]] BitType wire_to_native_bits(BitType bits) noexcept {
    return native_to_wire_bits<ByteOrder>(bits);
}

template <typed_array_byte_order ByteOrder, typename T>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] constexpr auto to_bits(T value) noexcept {
    using value_type = std::remove_cv_t<T>;
    using bit_type   = typename typed_array_traits<value_type, ByteOrder>::bit_type;
    static_assert(sizeof(value_type) == sizeof(bit_type));
    return std::bit_cast<bit_type>(value);
}

template <typed_array_byte_order ByteOrder, typename T>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] T from_endian(std::span<const std::byte> bytes) noexcept {
    using value_type = std::remove_cv_t<T>;
    using bit_type   = typename typed_array_traits<value_type, ByteOrder>::bit_type;
    static_assert(sizeof(value_type) == sizeof(bit_type));

    bit_type wire_bits{};
    std::memcpy(&wire_bits, bytes.data(), sizeof(wire_bits));
    const auto native_bits = wire_to_native_bits<ByteOrder>(wire_bits);
    return std::bit_cast<value_type>(native_bits);
}

template <typed_array_byte_order ByteOrder, typename T>
    requires IsTypedArrayElementFor<T, ByteOrder>
void write_endian_payload_to(std::span<std::byte> output, std::span<const T> values) {
    using value_type = std::remove_cv_t<T>;
    using bit_type   = typename typed_array_traits<value_type, ByteOrder>::bit_type;
    static_assert(sizeof(value_type) == sizeof(bit_type));

    if (values.empty()) {
        return;
    }
    if constexpr (native_matches_byte_order<ByteOrder> && !std::is_volatile_v<T>) {
        std::memcpy(output.data(), values.data(), values.size_bytes());
    } else if constexpr (BulkSwappableElement<T, bit_type>) {
        copy_swapped_payload<bit_type>(output, std::as_bytes(values));
    } else {
        auto *cursor = output.data();
        for (const auto value : values) {
            const auto native_bits = to_bits<ByteOrder>(static_cast<value_type>(value));
            const auto wire_bits   = native_to_wire_bits<ByteOrder>(native_bits);
            std::memcpy(cursor, &wire_bits, sizeof(wire_bits));
            cursor += sizeof(wire_bits);
        }
    }
}

template <typename T, typed_array_byte_order ByteOrder, typename AssignPayload>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] status_code decode_payload_after_tag(auto &dec, std::uint64_t tag, AssignPayload &&assign_payload) {
    using value_type = std::remove_cv_t<T>;

    return tags::detail::decode_tagged_bstr_payload_header(
        dec, typed_array_traits<value_type, ByteOrder>::tag, tag, [&](std::byte payload_additional_info) {
            return std::forward<AssignPayload>(assign_payload)(major_type::ByteString, payload_additional_info);
        });
}

template <typename T, typed_array_byte_order ByteOrder, typename AssignPayload>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] status_code decode_payload(auto &dec, major_type major, std::byte additional_info, AssignPayload &&assign_payload) {
    using value_type = std::remove_cv_t<T>;

    return tags::detail::decode_tagged_bstr_payload_header(
        dec, typed_array_traits<value_type, ByteOrder>::tag, major, additional_info, [&](std::byte payload_additional_info) {
            return std::forward<AssignPayload>(assign_payload)(major_type::ByteString, payload_additional_info);
        });
}

template <typed_array_byte_order ByteOrder, typename T>
    requires IsTypedArrayElementFor<T, ByteOrder>
void read_endian_payload_to(std::span<T> values, std::span<const std::byte> payload) {
    using value_type = std::remove_cv_t<T>;
    using bit_type   = typename typed_array_traits<value_type, ByteOrder>::bit_type;
    static_assert(sizeof(value_type) == sizeof(bit_type));

    if (payload.empty()) {
        return;
    }
    if constexpr (native_matches_byte_order<ByteOrder> && !std::is_volatile_v<T>) {
        std::memcpy(values.data(), payload.data(), payload.size());
    } else if constexpr (BulkSwappableElement<T, bit_type>) {
        copy_swapped_payload<bit_type>(std::as_writable_bytes(values), payload);
    } else {
        for (auto &value : values) {
            value   = from_endian<ByteOrder, value_type>(payload.first(sizeof(T)));
            payload = payload.subspan(sizeof(T));
        }
    }
}

template <typename T, typed_array_byte_order ByteOrder>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] std::vector<std::remove_cv_t<T>> copy_values(std::span<const std::byte> payload) {
    using value_type = std::remove_cv_t<T>;
    std::vector<value_type> values(payload.size() / sizeof(value_type));
    read_endian_payload_to<ByteOrder>(std::span{values}, payload);
    return values;
}

template <typename T, typed_array_byte_order ByteOrder, typename PayloadRange>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] std::vector<std::remove_cv_t<T>> materialize_values(PayloadRange &&payload, std::size_t payload_size) {
    using value_type = std::remove_cv_t<T>;

    if constexpr (native_matches_byte_order<ByteOrder> && std::ranges::contiguous_range<PayloadRange>) {
        std::vector<value_type> values(payload_size / sizeof(value_type));
        if (payload_size != 0U) {
            std::memcpy(values.data(), std::ranges::data(payload), payload_size);
        }
        return values;
    } else if constexpr (std::ranges::contiguous_range<PayloadRange>) {
        return copy_values<value_type, ByteOrder>(
            std::span<const std::byte>{reinterpret_cast<const std::byte *>(std::ranges::data(payload)), payload_size});
    } else {
        std::vector<std::byte> payload_bytes;
        payload_bytes.reserve(payload_size);
        for (auto byte_value : payload) {
            payload_bytes.push_back(static_cast<std::byte>(byte_value));
        }
        return copy_values<value_type, ByteOrder>(std::span<const std::byte>{payload_bytes});
    }
}

} // namespace cbor::tags::rfc8746::detail
