#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_segments.h"
#include "cbor_tags/codec.h"
#include "cbor_tags/detail/cbor_extension_decode.h"
#include "cbor_tags/detail/cbor_extension_encode.h"
#include "cbor_tags/detail/cbor_resumable_typed_array.h"
#include "cbor_tags/detail/cbor_typed_array_range.h"
#include "cbor_tags/extensions/cddl_traits.h"

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace cbor::tags::codec {
template <typename Self> struct typed_array;
}

namespace cbor::tags::rfc8746 {

enum class typed_array_byte_order { little, big };

template <typename T, typed_array_byte_order ByteOrder = typed_array_byte_order::little> struct typed_array_traits;

enum class uint8_clamped : std::uint8_t {};

struct float128_t {
    // Native-endian IEEE 754 binary128 bits. Encoders convert this representation
    // to the requested RFC 8746 wire byte order.
    std::array<std::byte, 16> bytes{};

    friend constexpr bool operator==(const float128_t &, const float128_t &) noexcept = default;
};

static_assert(sizeof(float128_t) == 16U);

template <std::uint64_t Tag, typename BitType> struct typed_array_traits_base {
    using bit_type                     = BitType;
    static constexpr std::uint64_t tag = Tag;
};

template <> struct typed_array_traits<std::uint8_t, typed_array_byte_order::little> : typed_array_traits_base<64, std::uint8_t> {};
template <> struct typed_array_traits<std::uint16_t, typed_array_byte_order::big> : typed_array_traits_base<65, std::uint16_t> {};
template <> struct typed_array_traits<std::uint32_t, typed_array_byte_order::big> : typed_array_traits_base<66, std::uint32_t> {};
template <> struct typed_array_traits<std::uint64_t, typed_array_byte_order::big> : typed_array_traits_base<67, std::uint64_t> {};
template <> struct typed_array_traits<uint8_clamped, typed_array_byte_order::little> : typed_array_traits_base<68, std::uint8_t> {};
template <> struct typed_array_traits<std::uint16_t, typed_array_byte_order::little> : typed_array_traits_base<69, std::uint16_t> {};
template <> struct typed_array_traits<std::uint32_t, typed_array_byte_order::little> : typed_array_traits_base<70, std::uint32_t> {};
template <> struct typed_array_traits<std::uint64_t, typed_array_byte_order::little> : typed_array_traits_base<71, std::uint64_t> {};

template <> struct typed_array_traits<std::int8_t, typed_array_byte_order::little> : typed_array_traits_base<72, std::uint8_t> {};
template <> struct typed_array_traits<std::int16_t, typed_array_byte_order::big> : typed_array_traits_base<73, std::uint16_t> {};
template <> struct typed_array_traits<std::int32_t, typed_array_byte_order::big> : typed_array_traits_base<74, std::uint32_t> {};
template <> struct typed_array_traits<std::int64_t, typed_array_byte_order::big> : typed_array_traits_base<75, std::uint64_t> {};
template <> struct typed_array_traits<std::int16_t, typed_array_byte_order::little> : typed_array_traits_base<77, std::uint16_t> {};
template <> struct typed_array_traits<std::int32_t, typed_array_byte_order::little> : typed_array_traits_base<78, std::uint32_t> {};
template <> struct typed_array_traits<std::int64_t, typed_array_byte_order::little> : typed_array_traits_base<79, std::uint64_t> {};

template <> struct typed_array_traits<float16_t, typed_array_byte_order::big> : typed_array_traits_base<80, std::uint16_t> {};
template <> struct typed_array_traits<float, typed_array_byte_order::big> : typed_array_traits_base<81, std::uint32_t> {};
template <> struct typed_array_traits<double, typed_array_byte_order::big> : typed_array_traits_base<82, std::uint64_t> {};
template <> struct typed_array_traits<float128_t, typed_array_byte_order::big> : typed_array_traits_base<83, std::array<std::byte, 16>> {};
template <> struct typed_array_traits<float16_t, typed_array_byte_order::little> : typed_array_traits_base<84, std::uint16_t> {};
template <> struct typed_array_traits<float, typed_array_byte_order::little> : typed_array_traits_base<85, std::uint32_t> {};
template <> struct typed_array_traits<double, typed_array_byte_order::little> : typed_array_traits_base<86, std::uint64_t> {};
template <>
struct typed_array_traits<float128_t, typed_array_byte_order::little> : typed_array_traits_base<87, std::array<std::byte, 16>> {};

static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == sizeof(std::uint32_t),
              "RFC 8746 float typed arrays require IEEE 754 binary32 float");
static_assert(std::numeric_limits<double>::is_iec559 && sizeof(double) == sizeof(std::uint64_t),
              "RFC 8746 double typed arrays require IEEE 754 binary64 double");

inline constexpr std::uint64_t multi_dimensional_array_tag              = 40;
inline constexpr std::uint64_t homogeneous_array_tag                    = 41;
inline constexpr std::uint64_t multi_dimensional_column_major_array_tag = 1040;

enum class multi_dimensional_layout { row_major, column_major };

template <typename T>
concept IsRFC8746DimensionArray =
    IsArray<std::remove_cvref_t<T>> && IsUnsigned<std::remove_cv_t<std::ranges::range_value_t<std::remove_cvref_t<T>>>>;

template <typename Array>
    requires IsArray<std::remove_cvref_t<Array>>
class homogeneous_array {
  public:
    using array_type                              = Array;
    static constexpr std::uint64_t cbor_array_tag = homogeneous_array_tag;
    static constexpr std::uint64_t cbor_tag       = cbor_array_tag;

    homogeneous_array() = default;
    explicit homogeneous_array(Array values) : values_(std::move(values)) {}

    [[nodiscard]] Array       &values() noexcept { return values_; }
    [[nodiscard]] const Array &values() const noexcept { return values_; }

  private:
    Array values_{};
};

template <typename Array>
    requires IsArray<std::remove_cvref_t<Array>>
class homogeneous_array_ref {
  public:
    using array_type                              = std::remove_cvref_t<Array>;
    static constexpr std::uint64_t cbor_array_tag = homogeneous_array_tag;

    constexpr explicit homogeneous_array_ref(const array_type &values) noexcept : values_(&values) {}

    [[nodiscard]] constexpr const array_type &values() const noexcept { return *values_; }

  private:
    const array_type *values_;
};

template <typename Array>
    requires IsArray<std::remove_cvref_t<Array>>
[[nodiscard]] constexpr auto as_homogeneous_array(const Array &values) noexcept {
    return homogeneous_array_ref<Array>{values};
}

template <typename Array>
    requires(!std::is_lvalue_reference_v<Array &&> && IsArray<std::remove_cvref_t<Array>>)
void as_homogeneous_array(Array &&values) = delete;

template <typename Dimensions, typename Array, multi_dimensional_layout Layout = multi_dimensional_layout::row_major>
    requires IsRFC8746DimensionArray<Dimensions>
class multi_dimensional_array {
  public:
    using dimensions_type = Dimensions;
    using array_type      = Array;

    static constexpr std::uint64_t cbor_array_tag =
        Layout == multi_dimensional_layout::row_major ? multi_dimensional_array_tag : multi_dimensional_column_major_array_tag;
    static constexpr std::uint64_t cbor_tag = cbor_array_tag;

    multi_dimensional_array() = default;
    multi_dimensional_array(Dimensions dimensions, Array values) : dimensions_(std::move(dimensions)), values_(std::move(values)) {}

    [[nodiscard]] Dimensions       &dimensions() noexcept { return dimensions_; }
    [[nodiscard]] const Dimensions &dimensions() const noexcept { return dimensions_; }
    [[nodiscard]] Array            &values() noexcept { return values_; }
    [[nodiscard]] const Array      &values() const noexcept { return values_; }

  private:
    Dimensions dimensions_{};
    Array      values_{};
};

template <typename Dimensions, typename Array>
using multi_dimensional_column_major_array = multi_dimensional_array<Dimensions, Array, multi_dimensional_layout::column_major>;

template <typename Dimensions, typename Array, multi_dimensional_layout Layout = multi_dimensional_layout::row_major>
    requires IsRFC8746DimensionArray<std::remove_cvref_t<Dimensions>>
class multi_dimensional_array_ref {
  public:
    using dimensions_type = std::remove_cvref_t<Dimensions>;
    using array_type      = std::remove_cvref_t<Array>;

    static constexpr std::uint64_t cbor_array_tag =
        Layout == multi_dimensional_layout::row_major ? multi_dimensional_array_tag : multi_dimensional_column_major_array_tag;

    constexpr multi_dimensional_array_ref(const dimensions_type &dimensions, const array_type &values) noexcept
        : dimensions_(&dimensions), values_(&values) {}

    [[nodiscard]] constexpr const dimensions_type &dimensions() const noexcept { return *dimensions_; }
    [[nodiscard]] constexpr const array_type      &values() const noexcept { return *values_; }

  private:
    const dimensions_type *dimensions_;
    const array_type      *values_;
};

template <typename T, typed_array_byte_order ByteOrder>
concept IsTypedArrayElementFor = requires {
    typename typed_array_traits<std::remove_cv_t<T>, ByteOrder>::bit_type;
    { typed_array_traits<std::remove_cv_t<T>, ByteOrder>::tag } -> std::convertible_to<std::uint64_t>;
};

template <typename T>
concept IsTypedArrayElement = IsTypedArrayElementFor<T, typed_array_byte_order::little>;

namespace detail {

template <typename R>
concept TypedArrayPayloadRange =
    std::ranges::view<R> && std::copy_constructible<R> && std::ranges::forward_range<const R> && tags::detail::ByteLikeRange<const R>;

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

template <typed_array_byte_order ByteOrder>
inline constexpr bool native_matches_byte_order =
    (std::endian::native == std::endian::little && ByteOrder == typed_array_byte_order::little) ||
    (std::endian::native == std::endian::big && ByteOrder == typed_array_byte_order::big);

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
    if constexpr (native_matches_byte_order<ByteOrder>) {
        std::memcpy(output.data(), values.data(), values.size_bytes());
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

template <typename T, typed_array_byte_order ByteOrder>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] std::vector<std::remove_cv_t<T>> copy_values(std::span<const std::byte> payload) {
    using value_type = std::remove_cv_t<T>;
    using bit_type   = typename typed_array_traits<value_type, ByteOrder>::bit_type;

    std::vector<value_type> values(payload.size() / sizeof(value_type));
    if (payload.empty()) {
        return values;
    }
    if constexpr (native_matches_byte_order<ByteOrder>) {
        std::memcpy(values.data(), payload.data(), payload.size());
    } else {
        auto *cursor = payload.data();
        for (auto &value : values) {
            bit_type wire_bits{};
            std::memcpy(&wire_bits, cursor, sizeof(wire_bits));
            const auto native_bits = wire_to_native_bits<ByteOrder>(wire_bits);
            value                  = std::bit_cast<value_type>(native_bits);
            cursor += sizeof(wire_bits);
        }
    }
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

} // namespace detail

template <typename T, typed_array_byte_order ByteOrder = typed_array_byte_order::little>
    requires IsTypedArrayElementFor<T, ByteOrder>
class typed_array {
  public:
    using value_type                              = std::remove_cv_t<T>;
    using container_type                          = std::vector<value_type>;
    static constexpr auto          byte_order     = ByteOrder;
    static constexpr std::uint64_t cbor_array_tag = typed_array_traits<value_type, ByteOrder>::tag;
    static constexpr std::uint64_t cbor_tag       = cbor_array_tag;

    typed_array() = default;
    explicit typed_array(container_type values) : values_(std::move(values)) {}
    typed_array(std::initializer_list<value_type> values) : values_(values) {}

    [[nodiscard]] container_type             &values() noexcept { return values_; }
    [[nodiscard]] const container_type       &values() const noexcept { return values_; }
    [[nodiscard]] std::span<const value_type> span() const noexcept { return std::span<const value_type>{values_}; }

  private:
    container_type values_{};
};

template <typename T, typed_array_byte_order ByteOrder = typed_array_byte_order::little>
    requires IsTypedArrayElementFor<T, ByteOrder>
class typed_array_ref {
  public:
    using value_type                              = std::remove_cv_t<T>;
    static constexpr auto          byte_order     = ByteOrder;
    static constexpr std::uint64_t cbor_array_tag = typed_array_traits<value_type, ByteOrder>::tag;

    constexpr explicit typed_array_ref(std::span<const value_type> values) noexcept : values_(values) {}

    [[nodiscard]] constexpr std::span<const value_type> values() const noexcept { return values_; }

  private:
    std::span<const value_type> values_{};
};

namespace detail {

template <typename R, typed_array_byte_order ByteOrder>
concept TypedArrayRangeFor = tags::detail::TypedArraySequenceRange<R> && IsTypedArrayElementFor<std::ranges::range_value_t<R>, ByteOrder> &&
                             (std::same_as<std::ranges::range_reference_t<R>, std::ranges::range_value_t<R> &> ||
                              std::same_as<std::ranges::range_reference_t<R>, const std::ranges::range_value_t<R> &>);

template <typename R>
concept TypedArrayConstEquivalentRange =
    std::ranges::forward_range<const R> && std::same_as<std::ranges::range_reference_t<R>, std::ranges::range_reference_t<const R>> &&
    (std::ranges::contiguous_range<R> == std::ranges::contiguous_range<const R>) &&
    (std::ranges::sized_range<R> == std::ranges::sized_range<const R>);

// Simple descriptors and reference bindings remain usable in constant expressions.
template <typename Storage, bool Mutable = !std::is_reference_v<Storage> && !std::is_const_v<Storage> &&
                                           (!TypedArrayConstEquivalentRange<Storage> || tags::detail::TypedArrayAppendableRange<Storage>)>
class typed_array_range_storage {
  public:
    constexpr explicit typed_array_range_storage(Storage values) noexcept(std::is_nothrow_constructible_v<Storage, Storage &&>)
        : values_(std::forward<Storage>(values)) {}

    [[nodiscard]] constexpr decltype(auto) get() noexcept {
        if constexpr (std::is_reference_v<Storage>) {
            return values_.get();
        } else {
            return (values_);
        }
    }

    [[nodiscard]] constexpr decltype(auto) get() const noexcept {
        if constexpr (std::is_reference_v<Storage>) {
            return values_.get();
        } else {
            return (values_);
        }
    }

  private:
    using stored_type = std::conditional_t<std::is_reference_v<Storage>, std::reference_wrapper<std::remove_reference_t<Storage>>, Storage>;
    stored_type values_;
};

// Stateful iteration, changed const capabilities, and growable views need mutable
// descriptor access while preserving the selected borrowed-element constness.
template <typename Storage> class typed_array_range_storage<Storage, true> {
  public:
    constexpr explicit typed_array_range_storage(Storage values) noexcept(std::is_nothrow_constructible_v<Storage, Storage &&>)
        : values_(std::forward<Storage>(values)) {}

    [[nodiscard]] constexpr Storage &get() noexcept { return values_; }
    [[nodiscard]] constexpr Storage &get() const noexcept { return values_; }

  private:
    mutable Storage values_;
};

// Retain the sequence itself so decoding can reuse its storage and allocator.
// Borrowed view descriptors are stored by value; owning sequences by reference.
template <typename Storage, typed_array_byte_order ByteOrder> class typed_array_range_ref {
  public:
    using value_type                              = std::ranges::range_value_t<Storage>;
    using range_type                              = Storage;
    static constexpr auto          byte_order     = ByteOrder;
    static constexpr std::uint64_t cbor_array_tag = typed_array_traits<value_type, ByteOrder>::tag;
    static constexpr std::uint64_t cbor_tag       = cbor_array_tag;

    constexpr explicit typed_array_range_ref(Storage values) noexcept(std::is_nothrow_constructible_v<Storage, Storage &&>)
        : values_(std::forward<Storage>(values)) {}

    [[nodiscard]] constexpr decltype(auto) values() noexcept { return values_.get(); }
    [[nodiscard]] constexpr decltype(auto) values() const noexcept { return values_.get(); }

    // Explicit read-only annotations keep the existing snapshot/lifetime rules.
    constexpr operator typed_array_ref<value_type, ByteOrder>() const
        requires(std::ranges::contiguous_range<Storage> && std::ranges::sized_range<Storage>)
    {
        return typed_array_ref<value_type, ByteOrder>{
            std::span<const value_type>{std::ranges::data(values()), std::ranges::size(values())}};
    }

  private:
    typed_array_range_storage<Storage> values_;
};

// A const span still exposes mutable elements. A view whose const iteration
// exposes const elements must retain that read-only boundary when copied.
template <typename R>
using typed_array_descriptor_t =
    std::conditional_t<std::is_const_v<std::remove_reference_t<R>> && !tags::detail::TypedArrayWritableRange<R>,
                       const std::remove_cvref_t<R>, std::remove_cvref_t<R>>;

template <typename R>
using typed_array_stored_range_t =
    std::conditional_t<std::ranges::view<std::remove_cvref_t<R>> && std::ranges::borrowed_range<std::remove_cvref_t<R>> &&
                           std::copy_constructible<std::remove_cvref_t<R>>,
                       typed_array_descriptor_t<R>, R>;

template <typed_array_byte_order ByteOrder, typename R> [[nodiscard]] constexpr auto make_typed_array_range_ref(R &&values) {
    using value_type = std::ranges::range_value_t<R>;
    if constexpr (!tags::detail::TypedArrayDestinationRange<R> && std::ranges::contiguous_range<R> && std::ranges::sized_range<R>) {
        return typed_array_ref<value_type, ByteOrder>{std::span<const value_type>{std::ranges::data(values), std::ranges::size(values)}};
    } else {
        return typed_array_range_ref<typed_array_stored_range_t<R>, ByteOrder>{std::forward<R>(values)};
    }
}

} // namespace detail

template <IsTypedArrayElement T, std::size_t Extent>
[[nodiscard]] constexpr auto as_typed_array(std::span<const T, Extent> values) noexcept {
    return typed_array_ref<std::remove_cv_t<T>>{std::span<const std::remove_cv_t<T>>{values.data(), values.size()}};
}

template <IsTypedArrayElement T, std::size_t Extent>
    requires(!std::is_const_v<T>)
[[nodiscard]] constexpr auto as_typed_array(std::span<T, Extent> values) noexcept {
    return detail::make_typed_array_range_ref<typed_array_byte_order::little>(std::move(values));
}

template <IsTypedArrayElement T, typename Allocator>
[[nodiscard]] constexpr auto as_typed_array(std::vector<T, Allocator> &values) noexcept {
    return detail::make_typed_array_range_ref<typed_array_byte_order::little>(values);
}

template <IsTypedArrayElement T, typename Allocator>
[[nodiscard]] constexpr auto as_typed_array(const std::vector<T, Allocator> &values) noexcept {
    return as_typed_array(std::span<const T>{values.data(), values.size()});
}

template <IsTypedArrayElement T, typename Allocator> void as_typed_array(std::vector<T, Allocator> &&values)       = delete;
template <IsTypedArrayElement T, typename Allocator> void as_typed_array(const std::vector<T, Allocator> &&values) = delete;

template <typename T, std::size_t Extent>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
[[nodiscard]] constexpr auto as_typed_array_be(std::span<const T, Extent> values) noexcept {
    return typed_array_ref<std::remove_cv_t<T>, typed_array_byte_order::big>{
        std::span<const std::remove_cv_t<T>>{values.data(), values.size()}};
}

template <typename T, std::size_t Extent>
    requires(!std::is_const_v<T> && IsTypedArrayElementFor<T, typed_array_byte_order::big>)
[[nodiscard]] constexpr auto as_typed_array_be(std::span<T, Extent> values) noexcept {
    return detail::make_typed_array_range_ref<typed_array_byte_order::big>(std::move(values));
}

template <typename T, typename Allocator>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
[[nodiscard]] constexpr auto as_typed_array_be(std::vector<T, Allocator> &values) noexcept {
    return detail::make_typed_array_range_ref<typed_array_byte_order::big>(values);
}

template <typename T, typename Allocator>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
[[nodiscard]] constexpr auto as_typed_array_be(const std::vector<T, Allocator> &values) noexcept {
    return as_typed_array_be(std::span<const T>{values.data(), values.size()});
}

template <typename T, typename Allocator>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
void as_typed_array_be(std::vector<T, Allocator> &&values) = delete;

template <typename T, typename Allocator>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
void as_typed_array_be(const std::vector<T, Allocator> &&values) = delete;

template <typename R>
    requires detail::TypedArrayRangeFor<R, typed_array_byte_order::little>
[[nodiscard]] constexpr auto as_typed_array(R &values) {
    return detail::make_typed_array_range_ref<typed_array_byte_order::little>(values);
}

template <typename R>
    requires detail::TypedArrayRangeFor<R, typed_array_byte_order::big>
[[nodiscard]] constexpr auto as_typed_array_be(R &values) {
    return detail::make_typed_array_range_ref<typed_array_byte_order::big>(values);
}

template <typename R>
    requires(!std::is_lvalue_reference_v<R> && detail::TypedArrayRangeFor<R, typed_array_byte_order::little> && std::ranges::view<R> &&
             std::ranges::borrowed_range<R>)
[[nodiscard]] constexpr auto as_typed_array(R &&values) {
    return detail::make_typed_array_range_ref<typed_array_byte_order::little>(std::forward<R>(values));
}

template <typename R>
    requires(!std::is_lvalue_reference_v<R> && detail::TypedArrayRangeFor<R, typed_array_byte_order::big> && std::ranges::view<R> &&
             std::ranges::borrowed_range<R>)
[[nodiscard]] constexpr auto as_typed_array_be(R &&values) {
    return detail::make_typed_array_range_ref<typed_array_byte_order::big>(std::forward<R>(values));
}

template <typename R>
    requires(!std::is_lvalue_reference_v<R> && detail::TypedArrayRangeFor<R, typed_array_byte_order::little> &&
             !(std::ranges::view<R> && std::ranges::borrowed_range<R>))
void as_typed_array(R &&values) = delete;

template <typename R>
    requires(!std::is_lvalue_reference_v<R> && detail::TypedArrayRangeFor<R, typed_array_byte_order::big> &&
             !(std::ranges::view<R> && std::ranges::borrowed_range<R>))
void as_typed_array_be(R &&values) = delete;

template <typename T, detail::TypedArrayPayloadRange ByteRange, typed_array_byte_order ByteOrder = typed_array_byte_order::little>
    requires IsTypedArrayElementFor<T, ByteOrder>
class typed_array_values_view : public std::ranges::view_interface<typed_array_values_view<T, ByteRange, ByteOrder>> {
  public:
    using value_type = std::remove_cv_t<T>;

    class iterator {
      public:
        using value_type        = typed_array_values_view::value_type;
        using difference_type   = std::ptrdiff_t;
        using iterator_category = std::forward_iterator_tag;
        using iterator_concept  = std::forward_iterator_tag;

        iterator() = default;
        constexpr iterator(std::ranges::iterator_t<const ByteRange> current, std::ranges::sentinel_t<const ByteRange> end,
                           std::size_t remaining)
            : current_(std::move(current)), end_(std::move(end)), remaining_(remaining) {}

        [[nodiscard]] value_type operator*() const {
            std::array<std::byte, sizeof(value_type)> bytes{};
            auto                                      it = current_;
            for (auto &byte : bytes) {
                if (it == end_) {
                    throw std::out_of_range("RFC 8746 typed-array payload range is shorter than its declared element count");
                }
                byte = static_cast<std::byte>(*it);
                ++it;
            }
            return detail::from_endian<ByteOrder, value_type>(std::span<const std::byte>{bytes});
        }

        constexpr iterator &operator++() {
            for (std::size_t i = 0; i < sizeof(value_type); ++i) {
                if (current_ == end_) {
                    throw std::out_of_range("RFC 8746 typed-array payload range is shorter than its declared element count");
                }
                ++current_;
            }
            --remaining_;
            return *this;
        }

        constexpr iterator operator++(int) {
            auto copy = *this;
            ++(*this);
            return copy;
        }

        friend constexpr bool operator==(const iterator &lhs, const iterator &rhs) noexcept {
            return lhs.current_ == rhs.current_ && lhs.remaining_ == rhs.remaining_;
        }
        friend constexpr bool operator!=(const iterator &lhs, const iterator &rhs) noexcept { return !(lhs == rhs); }
        friend constexpr bool operator==(const iterator &it, std::default_sentinel_t) noexcept { return it.remaining_ == 0U; }
        friend constexpr bool operator==(std::default_sentinel_t, const iterator &it) noexcept { return it == std::default_sentinel; }

      private:
        std::ranges::iterator_t<const ByteRange> current_{};
        std::ranges::sentinel_t<const ByteRange> end_{};
        std::size_t                              remaining_{};
    };

    constexpr typed_array_values_view()
        requires std::default_initializable<ByteRange>
    = default;
    constexpr typed_array_values_view(ByteRange payload, std::size_t value_count)
        : payload_(std::move(payload)), value_count_(validate_value_count(payload_, value_count)) {}

    [[nodiscard]] constexpr iterator begin() const {
        return iterator{std::ranges::begin(payload_), std::ranges::end(payload_), value_count_};
    }
    [[nodiscard]] constexpr std::default_sentinel_t end() const noexcept { return {}; }
    [[nodiscard]] constexpr std::size_t             size() const noexcept { return value_count_; }

  private:
    [[nodiscard]] static constexpr std::size_t validate_value_count(const ByteRange &payload, std::size_t value_count) {
        if (value_count > (std::numeric_limits<std::size_t>::max() / sizeof(value_type))) {
            throw std::invalid_argument("RFC 8746 typed-array element count exceeds the addressable payload size");
        }
        if constexpr (std::ranges::sized_range<const ByteRange>) {
            if (static_cast<std::size_t>(std::ranges::size(payload)) != value_count * sizeof(value_type)) {
                throw std::invalid_argument("RFC 8746 typed-array payload size does not match its declared element count");
            }
        }
        return value_count;
    }

    ByteRange   payload_;
    std::size_t value_count_{};
};

template <typename T, detail::TypedArrayPayloadRange ByteRange = std::span<const std::byte>,
          typed_array_byte_order ByteOrder = typed_array_byte_order::little>
    requires IsTypedArrayElementFor<T, ByteOrder>
class typed_array_view {
  public:
    using value_type                              = std::remove_cv_t<T>;
    using payload_range_type                      = ByteRange;
    static constexpr auto          byte_order     = ByteOrder;
    static constexpr std::uint64_t cbor_array_tag = typed_array_traits<value_type, ByteOrder>::tag;
    static constexpr std::uint64_t cbor_tag       = cbor_array_tag;

    constexpr typed_array_view() = default;
    constexpr explicit typed_array_view(ByteRange payload)
        : payload_(std::move(payload)), payload_size_(validate_payload_size(payload_, payload_size(payload_))) {}
    constexpr typed_array_view(ByteRange payload, std::size_t expected_payload_size)
        : payload_(std::move(payload)), payload_size_(validate_payload_size(payload_, expected_payload_size)) {}

    [[nodiscard]] constexpr const ByteRange &payload_range() const noexcept { return payload_; }

    [[nodiscard]] constexpr std::span<const std::byte> payload_bytes() const noexcept
        requires std::ranges::contiguous_range<const ByteRange> && std::ranges::sized_range<const ByteRange>
    {
        auto values = std::span{std::ranges::data(payload_), static_cast<std::size_t>(std::ranges::size(payload_))};
        return std::as_bytes(values);
    }

    [[nodiscard]] constexpr std::size_t size() const noexcept { return payload_size_ / sizeof(value_type); }

    [[nodiscard]] constexpr auto values() const { return typed_array_values_view<value_type, ByteRange, ByteOrder>{payload_, size()}; }

    [[nodiscard]] std::vector<value_type> copy_values() const {
        std::vector<value_type> output;
        output.reserve(size());
        for (auto value : values()) {
            output.push_back(value);
        }
        return output;
    }

  private:
    template <typename Self> friend struct cbor::tags::codec::typed_array;

    struct decoded_payload_t {};

    constexpr typed_array_view(decoded_payload_t, ByteRange payload, std::size_t payload_size)
        : payload_(std::move(payload)), payload_size_(payload_size) {}

    [[nodiscard]] static constexpr typed_array_view from_decoded_payload(ByteRange payload, std::size_t payload_size) {
        return typed_array_view{decoded_payload_t{}, std::move(payload), payload_size};
    }

    [[nodiscard]] static constexpr std::size_t validate_payload_size(const ByteRange &payload, std::size_t expected_payload_size) {
        const auto actual_payload_size = payload_size(payload);
        if (actual_payload_size != expected_payload_size || (actual_payload_size % sizeof(value_type)) != 0U) {
            throw std::invalid_argument("RFC 8746 typed-array payload size is inconsistent with the supplied byte range");
        }
        return actual_payload_size;
    }

    [[nodiscard]] static constexpr std::size_t payload_size(const ByteRange &payload) {
        if constexpr (std::ranges::sized_range<const ByteRange>) {
            return static_cast<std::size_t>(std::ranges::size(payload));
        } else {
            return static_cast<std::size_t>(std::ranges::distance(payload));
        }
    }

    ByteRange   payload_{};
    std::size_t payload_size_{};
};

namespace detail {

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

} // namespace detail

template <IsTypedArrayElement T, typename Decoder>
using typed_array_view_for = typed_array_view<T, detail::typed_array_payload_view_t<Decoder>>;

template <typename T, typename Decoder>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
using typed_array_view_be_for = typed_array_view<T, detail::typed_array_payload_view_t<Decoder>, typed_array_byte_order::big>;

template <typename T>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
using typed_array_be = typed_array<T, typed_array_byte_order::big>;

template <typename T, detail::TypedArrayPayloadRange ByteRange = std::span<const std::byte>>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
using typed_array_view_be = typed_array_view<T, ByteRange, typed_array_byte_order::big>;

template <typename T> struct is_typed_array_wrapper : std::false_type {};
template <typename T, typed_array_byte_order ByteOrder> struct is_typed_array_wrapper<typed_array<T, ByteOrder>> : std::true_type {};
template <typename T, typed_array_byte_order ByteOrder> struct is_typed_array_wrapper<typed_array_ref<T, ByteOrder>> : std::true_type {};
template <typename R, typed_array_byte_order ByteOrder>
struct is_typed_array_wrapper<detail::typed_array_range_ref<R, ByteOrder>> : std::true_type {};
template <typename T, detail::TypedArrayPayloadRange ByteRange, typed_array_byte_order ByteOrder>
struct is_typed_array_wrapper<typed_array_view<T, ByteRange, ByteOrder>> : std::true_type {};

template <typename T> struct is_typed_array_encode_wrapper : std::false_type {};
template <typename T, typed_array_byte_order ByteOrder> struct is_typed_array_encode_wrapper<typed_array<T, ByteOrder>> : std::true_type {};
template <typename T, typed_array_byte_order ByteOrder>
struct is_typed_array_encode_wrapper<typed_array_ref<T, ByteOrder>> : std::true_type {};
template <typename R, typed_array_byte_order ByteOrder>
struct is_typed_array_encode_wrapper<detail::typed_array_range_ref<R, ByteOrder>> : std::true_type {};

template <typename T>
concept TypedArrayEncodeTarget = is_typed_array_encode_wrapper<std::remove_cvref_t<T>>::value;

template <typename T>
concept MutableTypedArrayRangeTarget = is_typed_array_wrapper<std::remove_cvref_t<T>>::value && requires {
    typename std::remove_cvref_t<T>::range_type;
} && tags::detail::TypedArrayDestinationRange<typename std::remove_cvref_t<T>::range_type>;

template <typename T>
concept OwnedTypedArrayTarget =
    is_typed_array_wrapper<std::remove_cvref_t<T>>::value && requires { typename std::remove_cvref_t<T>::container_type; };

template <typename T>
concept TypedArrayViewTarget =
    is_typed_array_wrapper<std::remove_cvref_t<T>>::value && requires { typename std::remove_cvref_t<T>::payload_range_type; };

template <typename Decoder, typename T>
concept DecodableTypedArrayViewTargetFor =
    TypedArrayViewTarget<T> && detail::DecodableTypedArrayPayloadRange<Decoder, typename std::remove_cvref_t<T>::payload_range_type>;

template <typename T> struct is_homogeneous_array_wrapper : std::false_type {};
template <typename Array> struct is_homogeneous_array_wrapper<homogeneous_array<Array>> : std::true_type {};
template <typename Array> struct is_homogeneous_array_wrapper<homogeneous_array_ref<Array>> : std::true_type {};

template <typename T>
concept IsRFC8746ArrayPayload = IsArray<std::remove_cvref_t<T>> || is_typed_array_wrapper<std::remove_cvref_t<T>>::value ||
                                is_homogeneous_array_wrapper<std::remove_cvref_t<T>>::value;

template <typename T>
concept IsRFC8746EncodableArrayPayload = IsArray<std::remove_cvref_t<T>> || is_typed_array_encode_wrapper<std::remove_cvref_t<T>>::value ||
                                         is_homogeneous_array_wrapper<std::remove_cvref_t<T>>::value;

template <typename Dimensions, typename Array>
    requires(IsRFC8746DimensionArray<Dimensions> && IsRFC8746EncodableArrayPayload<Array>)
[[nodiscard]] constexpr auto as_multi_dimensional_array(const Dimensions &dimensions, const Array &values) noexcept {
    return multi_dimensional_array_ref<Dimensions, Array>{dimensions, values};
}

template <typename Dimensions, typename Array>
    requires(!std::is_lvalue_reference_v<Dimensions &&> && IsRFC8746DimensionArray<std::remove_cvref_t<Dimensions>> &&
             IsRFC8746EncodableArrayPayload<Array>)
void as_multi_dimensional_array(Dimensions &&dimensions, const Array &values) = delete;

template <typename Dimensions, typename Array>
    requires(IsRFC8746DimensionArray<Dimensions> && !std::is_lvalue_reference_v<Array &&> &&
             IsRFC8746EncodableArrayPayload<std::remove_cvref_t<Array>>)
void as_multi_dimensional_array(const Dimensions &dimensions, Array &&values) = delete;

template <typename Dimensions, typename Array>
    requires(IsRFC8746DimensionArray<Dimensions> && IsRFC8746EncodableArrayPayload<Array>)
[[nodiscard]] constexpr auto as_multi_dimensional_column_major_array(const Dimensions &dimensions, const Array &values) noexcept {
    return multi_dimensional_array_ref<Dimensions, Array, multi_dimensional_layout::column_major>{dimensions, values};
}

template <typename Dimensions, typename Array>
    requires(!std::is_lvalue_reference_v<Dimensions &&> && IsRFC8746DimensionArray<std::remove_cvref_t<Dimensions>> &&
             IsRFC8746EncodableArrayPayload<Array>)
void as_multi_dimensional_column_major_array(Dimensions &&dimensions, const Array &values) = delete;

template <typename Dimensions, typename Array>
    requires(IsRFC8746DimensionArray<Dimensions> && !std::is_lvalue_reference_v<Array &&> &&
             IsRFC8746EncodableArrayPayload<std::remove_cvref_t<Array>>)
void as_multi_dimensional_column_major_array(const Dimensions &dimensions, Array &&values) = delete;

namespace detail {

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
    { payload.values().size() } -> std::convertible_to<std::size_t>;
};

template <typename Payload> [[nodiscard]] std::optional<std::size_t> payload_element_count(const Payload &payload) {
    using payload_type = std::remove_cvref_t<Payload>;
    if constexpr (HasPayloadSize<Payload>) {
        return static_cast<std::size_t>(payload.size());
    } else if constexpr (HasPayloadValuesSize<Payload>) {
        return static_cast<std::size_t>(payload.values().size());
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

template <typename T, typed_array_byte_order ByteOrder>
[[nodiscard]] constexpr status_code bounded_typed_array_payload_size_status(std::uint64_t payload_size, std::size_t min, std::size_t max) {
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

} // namespace detail

} // namespace cbor::tags::rfc8746

namespace cbor::tags::cddl {

// Register the RFC 8746 wrappers with the public CDDL extension traits.
template <typename T, rfc8746::typed_array_byte_order ByteOrder> struct tagged_bstr_array_traits<rfc8746::typed_array<T, ByteOrder>> {
    static constexpr std::uint64_t tag               = rfc8746::typed_array_traits<std::remove_cv_t<T>, ByteOrder>::tag;
    static constexpr std::uint64_t element_byte_size = rfc8746::detail::typed_array_element_byte_size<T, ByteOrder>();
};

template <typename T, rfc8746::typed_array_byte_order ByteOrder> struct tagged_bstr_array_traits<rfc8746::typed_array_ref<T, ByteOrder>> {
    static constexpr std::uint64_t tag               = rfc8746::typed_array_traits<std::remove_cv_t<T>, ByteOrder>::tag;
    static constexpr std::uint64_t element_byte_size = rfc8746::detail::typed_array_element_byte_size<T, ByteOrder>();
};

template <typename R, rfc8746::typed_array_byte_order ByteOrder>
struct tagged_bstr_array_traits<rfc8746::detail::typed_array_range_ref<R, ByteOrder>> {
    using value_type                                 = std::ranges::range_value_t<R>;
    static constexpr std::uint64_t tag               = rfc8746::typed_array_traits<value_type, ByteOrder>::tag;
    static constexpr std::uint64_t element_byte_size = rfc8746::detail::typed_array_element_byte_size<value_type, ByteOrder>();
};

template <typename T, rfc8746::detail::TypedArrayPayloadRange ByteRange, rfc8746::typed_array_byte_order ByteOrder>
struct tagged_bstr_array_traits<rfc8746::typed_array_view<T, ByteRange, ByteOrder>> {
    static constexpr std::uint64_t tag               = rfc8746::typed_array_traits<std::remove_cv_t<T>, ByteOrder>::tag;
    static constexpr std::uint64_t element_byte_size = rfc8746::detail::typed_array_element_byte_size<T, ByteOrder>();
};

template <typename Array> struct homogeneous_array_traits<rfc8746::homogeneous_array<Array>> {
    static_assert(IsArray<std::remove_cvref_t<Array>>, "RFC 8746 homogeneous_array CDDL requires a CBOR array payload type");

    using array_type                   = Array;
    static constexpr std::uint64_t tag = rfc8746::homogeneous_array<Array>::cbor_array_tag;
};

template <typename Array> struct homogeneous_array_traits<rfc8746::homogeneous_array_ref<Array>> {
    static_assert(IsArray<std::remove_cvref_t<Array>>, "RFC 8746 homogeneous_array_ref CDDL requires a CBOR array payload type");

    using array_type                   = typename rfc8746::homogeneous_array_ref<Array>::array_type;
    static constexpr std::uint64_t tag = rfc8746::homogeneous_array_ref<Array>::cbor_array_tag;
};

template <typename Dimensions, typename Array, rfc8746::multi_dimensional_layout Layout>
struct multi_dimensional_array_traits<rfc8746::multi_dimensional_array<Dimensions, Array, Layout>> {
    static_assert(rfc8746::IsRFC8746DimensionArray<Dimensions>,
                  "RFC 8746 multi_dimensional_array CDDL requires dimensions to be a CBOR array of unsigned integers");
    static_assert(rfc8746::IsRFC8746ArrayPayload<Array>,
                  "RFC 8746 multi_dimensional_array CDDL requires an array, typed_array, or homogeneous_array payload type");

    using dimensions_type              = Dimensions;
    using array_type                   = Array;
    static constexpr std::uint64_t tag = rfc8746::multi_dimensional_array<Dimensions, Array, Layout>::cbor_array_tag;
};

template <typename Dimensions, typename Array, rfc8746::multi_dimensional_layout Layout>
struct multi_dimensional_array_traits<rfc8746::multi_dimensional_array_ref<Dimensions, Array, Layout>> {
    static_assert(rfc8746::IsRFC8746DimensionArray<Dimensions>,
                  "RFC 8746 multi_dimensional_array_ref CDDL requires dimensions to be a CBOR array of unsigned integers");
    static_assert(rfc8746::IsRFC8746ArrayPayload<Array>,
                  "RFC 8746 multi_dimensional_array_ref CDDL requires an array, typed_array, or homogeneous_array payload type");

    using dimensions_type              = typename rfc8746::multi_dimensional_array_ref<Dimensions, Array, Layout>::dimensions_type;
    using array_type                   = typename rfc8746::multi_dimensional_array_ref<Dimensions, Array, Layout>::array_type;
    static constexpr std::uint64_t tag = rfc8746::multi_dimensional_array_ref<Dimensions, Array, Layout>::cbor_array_tag;
};

} // namespace cbor::tags::cddl

namespace cbor::tags::codec {

template <typename Self> struct typed_array : base<Self> {
    using base<Self>::decode;
    using base<Self>::encode;

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
    resumable<status_code> resumable_decode(rfc8746::typed_array<T, ByteOrder> &array) {
        return resumable_decode_values<ByteOrder, false>(array.values(), 0, std::numeric_limits<std::uint64_t>::max());
    }

    template <typename R, rfc8746::typed_array_byte_order ByteOrder>
        requires tags::detail::TypedArrayDestinationRange<R>
    resumable<status_code> resumable_decode(rfc8746::detail::typed_array_range_ref<R, ByteOrder> &array) {
        return resumable_decode_values<ByteOrder, true>(array.values(), 0, std::numeric_limits<std::uint64_t>::max());
    }

    template <typename Array, std::size_t Min, std::size_t Max>
        requires(rfc8746::OwnedTypedArrayTarget<Array> || rfc8746::MutableTypedArrayRangeTarget<Array>)
    resumable<status_code> resumable_decode(bounded_size<Array, Min, Max> &bounded) {
        using array_type = std::remove_cvref_t<Array>;
        rfc8746::detail::validate_static_typed_array_bounds<Min, Max, typename array_type::value_type, array_type::byte_order>();
        return resumable_decode_bounded(bounded.value(), Min, Max);
    }

    template <typename Array>
        requires(rfc8746::OwnedTypedArrayTarget<Array> || rfc8746::MutableTypedArrayRangeTarget<Array>)
    resumable<status_code> resumable_decode(dynamic_bounded_size<Array> &bounded) {
        return resumable_decode_bounded(bounded.value(), bounded.min_size(), bounded.max_size());
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
    resumable<status_code> resumable_encode(const rfc8746::typed_array<T, ByteOrder> &array) {
        return resumable_encode_values<ByteOrder>(array.values());
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
    resumable<status_code> resumable_encode(const rfc8746::typed_array_ref<T, ByteOrder> &array) {
        // Keep the descriptor in the coroutine while payload transfer is suspended.
        auto values = array.values();
        co_return co_await resumable_encode_values<ByteOrder>(values);
    }

    template <typename R, rfc8746::typed_array_byte_order ByteOrder>
    resumable<status_code> resumable_encode(const rfc8746::detail::typed_array_range_ref<R, ByteOrder> &array) {
        return resumable_encode_values<ByteOrder>(array.values());
    }

    template <typename Array, std::size_t Min, std::size_t Max>
        requires rfc8746::TypedArrayEncodeTarget<Array>
    resumable<status_code> resumable_encode(const bounded_size<Array, Min, Max> &bounded) {
        using array_type = std::remove_cvref_t<Array>;
        rfc8746::detail::validate_static_typed_array_bounds<Min, Max, typename array_type::value_type, array_type::byte_order>();
        return resumable_encode_bounded(bounded.value(), Min, Max);
    }

    template <typename Array>
        requires rfc8746::TypedArrayEncodeTarget<Array>
    resumable<status_code> resumable_encode(const dynamic_bounded_size<Array> &bounded) {
        return resumable_encode_bounded(bounded.value(), bounded.min_size(), bounded.max_size());
    }

    template <typename Array, std::size_t Min, std::size_t Max>
        requires rfc8746::TypedArrayEncodeTarget<Array>
    void encode(const bounded_size<Array, Min, Max> &bounded) {
        using array_type = std::remove_cvref_t<Array>;
        rfc8746::detail::validate_static_typed_array_bounds<Min, Max, typename array_type::value_type, array_type::byte_order>();
        require_bounded_typed_array_element_count(bounded.value(), Min, Max);
        encode(bounded.value());
    }

    template <typename Array>
        requires rfc8746::TypedArrayEncodeTarget<Array>
    void encode(const dynamic_bounded_size<Array> &bounded) {
        require_bounded_typed_array_element_count(bounded.value(), bounded.min_size(), bounded.max_size());
        encode(bounded.value());
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
        requires rfc8746::IsTypedArrayElementFor<T, ByteOrder>
    void encode(const rfc8746::typed_array<T, ByteOrder> &array) {
        encode_owned_values<T, ByteOrder>(array.span());
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
        requires rfc8746::IsTypedArrayElementFor<T, ByteOrder>
    void encode(const rfc8746::typed_array_ref<T, ByteOrder> &array) {
        encode_borrowed_values<T, ByteOrder>(array.values());
    }

    template <typename R, rfc8746::typed_array_byte_order ByteOrder>
    void encode(const rfc8746::detail::typed_array_range_ref<R, ByteOrder> &array) {
        using value_type = std::ranges::range_value_t<R>;
        auto &values     = array.values();
        if constexpr (std::ranges::contiguous_range<R> && std::ranges::sized_range<R>) {
            encode_borrowed_values<value_type, ByteOrder>(
                std::span<const value_type>{std::ranges::data(values), std::ranges::size(values)});
        } else {
            // Non-contiguous sequences stream stack-local representations into
            // owned output bytes, preserving order without a payload temporary.
            auto      &enc   = static_cast<Self &>(*this);
            const auto count = tags::detail::typed_array_range_size(values);
            if (count > std::numeric_limits<std::uint64_t>::max() / sizeof(value_type)) {
                throw tags::detail::encode_status_exception{status_code::size_limit_exceeded};
            }
            enc.encode(static_tag<rfc8746::typed_array_traits<value_type, ByteOrder>::tag>{});
            tags::detail::encode_extension_bstr_header(enc, count * sizeof(value_type));
            for (const auto value : values) {
                const auto bits = rfc8746::detail::native_to_wire_bits<ByteOrder>(rfc8746::detail::to_bits<ByteOrder>(value));
                tags::detail::append_extension_owned_bytes(enc, std::as_bytes(std::span{&bits, 1}));
            }
        }
    }

    template <typename Array> void encode(const rfc8746::homogeneous_array<Array> &array) {
        encode_homogeneous_array_payload(array.values());
    }

    template <typename Array> void encode(const rfc8746::homogeneous_array_ref<Array> &array) {
        encode_homogeneous_array_payload(array.values());
    }

    template <typename Dimensions, typename Array, rfc8746::multi_dimensional_layout Layout>
    void encode(const rfc8746::multi_dimensional_array<Dimensions, Array, Layout> &array) {
        encode_multi_dimensional_array_payload<Layout>(array.dimensions(), array.values());
    }

    template <typename Dimensions, typename Array, rfc8746::multi_dimensional_layout Layout>
    void encode(const rfc8746::multi_dimensional_array_ref<Dimensions, Array, Layout> &array) {
        encode_multi_dimensional_array_payload<Layout>(array.dimensions(), array.values());
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
        requires rfc8746::IsTypedArrayElementFor<T, ByteOrder>
    [[nodiscard]] status_code decode(rfc8746::typed_array<T, ByteOrder> &array, major_type major, std::byte additional_info) {
        using value_type = std::remove_cv_t<T>;
        auto &dec        = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload<value_type, ByteOrder>(
            dec, major, additional_info, [&](major_type payload_major, std::byte payload_info) {
                return decode_typed_array_payload<T, ByteOrder>(array, payload_major, payload_info);
            });
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
        requires rfc8746::IsTypedArrayElementFor<T, ByteOrder>
    [[nodiscard]] status_code decode(rfc8746::typed_array<T, ByteOrder> &array, std::uint64_t tag) {
        using value_type = std::remove_cv_t<T>;
        auto &dec        = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload_after_tag<value_type, ByteOrder>(
            dec, tag, [&](major_type payload_major, std::byte payload_info) {
                return decode_typed_array_payload<T, ByteOrder>(array, payload_major, payload_info);
            });
    }

    template <typename T, rfc8746::detail::TypedArrayPayloadRange ByteRange, rfc8746::typed_array_byte_order ByteOrder>
        requires(rfc8746::IsTypedArrayElementFor<T, ByteOrder> && rfc8746::detail::DecodableTypedArrayPayloadRange<Self, ByteRange>)
    [[nodiscard]] status_code decode(rfc8746::typed_array_view<T, ByteRange, ByteOrder> &view, major_type major,
                                     std::byte additional_info) {
        using value_type = std::remove_cv_t<T>;
        auto &dec        = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload<value_type, ByteOrder>(
            dec, major, additional_info, [&](major_type payload_major, std::byte payload_info) {
                return decode_typed_array_view_payload<T, ByteRange, ByteOrder>(view, payload_major, payload_info);
            });
    }

    template <typename T, rfc8746::detail::TypedArrayPayloadRange ByteRange, rfc8746::typed_array_byte_order ByteOrder>
        requires(rfc8746::IsTypedArrayElementFor<T, ByteOrder> && rfc8746::detail::DecodableTypedArrayPayloadRange<Self, ByteRange>)
    [[nodiscard]] status_code decode(rfc8746::typed_array_view<T, ByteRange, ByteOrder> &view, std::uint64_t tag) {
        using value_type = std::remove_cv_t<T>;
        auto &dec        = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload_after_tag<value_type, ByteOrder>(
            dec, tag, [&](major_type payload_major, std::byte payload_info) {
                return decode_typed_array_view_payload<T, ByteRange, ByteOrder>(view, payload_major, payload_info);
            });
    }

    template <typename R, rfc8746::typed_array_byte_order ByteOrder>
        requires tags::detail::TypedArrayDestinationRange<R>
    [[nodiscard]] status_code decode(rfc8746::detail::typed_array_range_ref<R, ByteOrder> &array, major_type major,
                                     std::byte additional_info) {
        auto &dec = static_cast<Self &>(*this);
        return rfc8746::detail::decode_payload<std::ranges::range_value_t<R>, ByteOrder>(
            dec, major, additional_info, [&](major_type payload_major, std::byte payload_info) {
                return decode_mutable_typed_array_payload(array, payload_major, payload_info, 0, std::numeric_limits<std::size_t>::max());
            });
    }

    template <typename R, rfc8746::typed_array_byte_order ByteOrder>
        requires tags::detail::TypedArrayDestinationRange<R>
    [[nodiscard]] status_code decode(rfc8746::detail::typed_array_range_ref<R, ByteOrder> &array, std::uint64_t tag) {
        auto &dec = static_cast<Self &>(*this);
        return rfc8746::detail::decode_payload_after_tag<std::ranges::range_value_t<R>, ByteOrder>(
            dec, tag, [&](major_type payload_major, std::byte payload_info) {
                return decode_mutable_typed_array_payload(array, payload_major, payload_info, 0, std::numeric_limits<std::size_t>::max());
            });
    }

    template <rfc8746::MutableTypedArrayRangeTarget Array, std::size_t Min, std::size_t Max>
    [[nodiscard]] status_code decode(bounded_size<Array, Min, Max> &bounded, major_type major, std::byte additional_info) {
        using array_type = std::remove_cvref_t<Array>;
        rfc8746::detail::validate_static_typed_array_bounds<Min, Max, typename array_type::value_type, array_type::byte_order>();
        auto &dec = static_cast<Self &>(*this);
        return rfc8746::detail::decode_payload<typename array_type::value_type, array_type::byte_order>(
            dec, major, additional_info, [&](major_type payload_major, std::byte payload_info) {
                return decode_mutable_typed_array_payload(bounded.value(), payload_major, payload_info, Min, Max);
            });
    }

    template <rfc8746::MutableTypedArrayRangeTarget Array, std::size_t Min, std::size_t Max>
    [[nodiscard]] status_code decode(bounded_size<Array, Min, Max> &bounded, std::uint64_t tag) {
        using array_type = std::remove_cvref_t<Array>;
        rfc8746::detail::validate_static_typed_array_bounds<Min, Max, typename array_type::value_type, array_type::byte_order>();
        auto &dec = static_cast<Self &>(*this);
        return rfc8746::detail::decode_payload_after_tag<typename array_type::value_type, array_type::byte_order>(
            dec, tag, [&](major_type payload_major, std::byte payload_info) {
                return decode_mutable_typed_array_payload(bounded.value(), payload_major, payload_info, Min, Max);
            });
    }

    template <rfc8746::MutableTypedArrayRangeTarget Array>
    [[nodiscard]] status_code decode(dynamic_bounded_size<Array> &bounded, major_type major, std::byte additional_info) {
        using array_type = std::remove_cvref_t<Array>;
        auto &dec        = static_cast<Self &>(*this);
        return rfc8746::detail::decode_payload<typename array_type::value_type, array_type::byte_order>(
            dec, major, additional_info, [&](major_type payload_major, std::byte payload_info) {
                return decode_mutable_typed_array_payload(bounded.value(), payload_major, payload_info, bounded.min_size(),
                                                          bounded.max_size());
            });
    }

    template <rfc8746::MutableTypedArrayRangeTarget Array>
    [[nodiscard]] status_code decode(dynamic_bounded_size<Array> &bounded, std::uint64_t tag) {
        using array_type = std::remove_cvref_t<Array>;
        auto &dec        = static_cast<Self &>(*this);
        return rfc8746::detail::decode_payload_after_tag<typename array_type::value_type, array_type::byte_order>(
            dec, tag, [&](major_type payload_major, std::byte payload_info) {
                return decode_mutable_typed_array_payload(bounded.value(), payload_major, payload_info, bounded.min_size(),
                                                          bounded.max_size());
            });
    }

    template <rfc8746::OwnedTypedArrayTarget Array, std::size_t Min, std::size_t Max>
    [[nodiscard]] status_code decode(bounded_size<Array, Min, Max> &bounded, major_type major, std::byte additional_info) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;
        rfc8746::detail::validate_static_typed_array_bounds<Min, Max, value_type, array_type::byte_order>();
        auto &dec = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload<value_type, array_type::byte_order>(
            dec, major, additional_info, [&](major_type payload_major, std::byte payload_info) {
                return decode_bounded_owned_typed_array_payload(bounded.value(), payload_major, payload_info, Min, Max);
            });
    }

    template <rfc8746::OwnedTypedArrayTarget Array, std::size_t Min, std::size_t Max>
    [[nodiscard]] status_code decode(bounded_size<Array, Min, Max> &bounded, std::uint64_t tag) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;
        rfc8746::detail::validate_static_typed_array_bounds<Min, Max, value_type, array_type::byte_order>();
        auto &dec = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload_after_tag<value_type, array_type::byte_order>(
            dec, tag, [&](major_type payload_major, std::byte payload_info) {
                return decode_bounded_owned_typed_array_payload(bounded.value(), payload_major, payload_info, Min, Max);
            });
    }

    template <typename Array, std::size_t Min, std::size_t Max>
        requires rfc8746::DecodableTypedArrayViewTargetFor<Self, Array>
    [[nodiscard]] status_code decode(bounded_size<Array, Min, Max> &bounded, major_type major, std::byte additional_info) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;
        rfc8746::detail::validate_static_typed_array_bounds<Min, Max, value_type, array_type::byte_order>();
        auto &dec = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload<value_type, array_type::byte_order>(
            dec, major, additional_info, [&](major_type payload_major, std::byte payload_info) {
                return decode_bounded_typed_array_view_payload(bounded.value(), payload_major, payload_info, Min, Max);
            });
    }

    template <typename Array, std::size_t Min, std::size_t Max>
        requires rfc8746::DecodableTypedArrayViewTargetFor<Self, Array>
    [[nodiscard]] status_code decode(bounded_size<Array, Min, Max> &bounded, std::uint64_t tag) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;
        rfc8746::detail::validate_static_typed_array_bounds<Min, Max, value_type, array_type::byte_order>();
        auto &dec = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload_after_tag<value_type, array_type::byte_order>(
            dec, tag, [&](major_type payload_major, std::byte payload_info) {
                return decode_bounded_typed_array_view_payload(bounded.value(), payload_major, payload_info, Min, Max);
            });
    }

    template <rfc8746::OwnedTypedArrayTarget Array>
    [[nodiscard]] status_code decode(dynamic_bounded_size<Array> &bounded, major_type major, std::byte additional_info) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;
        auto &dec        = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload<value_type, array_type::byte_order>(
            dec, major, additional_info, [&](major_type payload_major, std::byte payload_info) {
                return decode_bounded_owned_typed_array_payload(bounded.value(), payload_major, payload_info, bounded.min_size(),
                                                                bounded.max_size());
            });
    }

    template <rfc8746::OwnedTypedArrayTarget Array>
    [[nodiscard]] status_code decode(dynamic_bounded_size<Array> &bounded, std::uint64_t tag) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;
        auto &dec        = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload_after_tag<value_type, array_type::byte_order>(
            dec, tag, [&](major_type payload_major, std::byte payload_info) {
                return decode_bounded_owned_typed_array_payload(bounded.value(), payload_major, payload_info, bounded.min_size(),
                                                                bounded.max_size());
            });
    }

    template <typename Array>
        requires rfc8746::DecodableTypedArrayViewTargetFor<Self, Array>
    [[nodiscard]] status_code decode(dynamic_bounded_size<Array> &bounded, major_type major, std::byte additional_info) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;
        auto &dec        = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload<value_type, array_type::byte_order>(
            dec, major, additional_info, [&](major_type payload_major, std::byte payload_info) {
                return decode_bounded_typed_array_view_payload(bounded.value(), payload_major, payload_info, bounded.min_size(),
                                                               bounded.max_size());
            });
    }

    template <typename Array>
        requires rfc8746::DecodableTypedArrayViewTargetFor<Self, Array>
    [[nodiscard]] status_code decode(dynamic_bounded_size<Array> &bounded, std::uint64_t tag) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;
        auto &dec        = static_cast<Self &>(*this);

        return rfc8746::detail::decode_payload_after_tag<value_type, array_type::byte_order>(
            dec, tag, [&](major_type payload_major, std::byte payload_info) {
                return decode_bounded_typed_array_view_payload(bounded.value(), payload_major, payload_info, bounded.min_size(),
                                                               bounded.max_size());
            });
    }

    template <typename Array>
    [[nodiscard]] status_code decode(rfc8746::homogeneous_array<Array> &array, major_type major, std::byte additional_info) {
        static_assert(IsArray<std::remove_cvref_t<Array>>, "RFC 8746 rfc8746::homogeneous_array payload must decode as a CBOR array");

        auto &dec = static_cast<Self &>(*this);
        return decode_extension_tag_payload(rfc8746::homogeneous_array<Array>::cbor_array_tag, major, additional_info,
                                            [&] { return dec.decode(array.values()); });
    }

    template <typename Array> [[nodiscard]] status_code decode(rfc8746::homogeneous_array<Array> &array, std::uint64_t tag) {
        static_assert(IsArray<std::remove_cvref_t<Array>>, "RFC 8746 rfc8746::homogeneous_array payload must decode as a CBOR array");

        auto &dec = static_cast<Self &>(*this);
        return decode_extension_tag_payload(rfc8746::homogeneous_array<Array>::cbor_array_tag, tag,
                                            [&] { return dec.decode(array.values()); });
    }

    template <typename Dimensions, typename Array, rfc8746::multi_dimensional_layout Layout>
    [[nodiscard]] status_code decode(rfc8746::multi_dimensional_array<Dimensions, Array, Layout> &array, major_type major,
                                     std::byte additional_info) {
        static_assert(rfc8746::IsRFC8746DimensionArray<Dimensions>,
                      "RFC 8746 rfc8746::multi_dimensional_array dimensions must decode as a CBOR array of unsigned integers");
        static_assert(rfc8746::IsRFC8746ArrayPayload<Array>, "RFC 8746 rfc8746::multi_dimensional_array payload must decode as an array, "
                                                             "rfc8746::typed_array, or rfc8746::homogeneous_array");

        auto &dec = static_cast<Self &>(*this);
        return decode_extension_tag_payload(
            rfc8746::multi_dimensional_array<Dimensions, Array, Layout>::cbor_array_tag, major, additional_info, [&] {
                const auto status = dec.decode(wrap_as_array{array.dimensions(), array.values()});
                if (status != status_code::success) {
                    return status;
                }
                return rfc8746::detail::validate_multi_dimensional_shape_status(array.dimensions(), array.values());
            });
    }

    template <typename Dimensions, typename Array, rfc8746::multi_dimensional_layout Layout>
    [[nodiscard]] status_code decode(rfc8746::multi_dimensional_array<Dimensions, Array, Layout> &array, std::uint64_t tag) {
        static_assert(rfc8746::IsRFC8746DimensionArray<Dimensions>,
                      "RFC 8746 rfc8746::multi_dimensional_array dimensions must decode as a CBOR array of unsigned integers");
        static_assert(rfc8746::IsRFC8746ArrayPayload<Array>, "RFC 8746 rfc8746::multi_dimensional_array payload must decode as an array, "
                                                             "rfc8746::typed_array, or rfc8746::homogeneous_array");

        auto &dec = static_cast<Self &>(*this);
        return decode_extension_tag_payload(rfc8746::multi_dimensional_array<Dimensions, Array, Layout>::cbor_array_tag, tag, [&] {
            const auto status = dec.decode(wrap_as_array{array.dimensions(), array.values()});
            if (status != status_code::success) {
                return status;
            }
            return rfc8746::detail::validate_multi_dimensional_shape_status(array.dimensions(), array.values());
        });
    }

  private:
    // Owning arrays take any length, like ordinary decoding. Other destinations
    // must fit the payload before anything is written.
    template <rfc8746::typed_array_byte_order ByteOrder, bool CheckDestination, typename R>
    resumable<status_code> resumable_decode_values(R &values, std::uint64_t min, std::uint64_t max) {
        using value_type = std::ranges::range_value_t<R>;
        return tags::detail::resumable_decode_typed_array<rfc8746::typed_array_traits<value_type, ByteOrder>::tag,
                                                          rfc8746::detail::native_matches_byte_order<ByteOrder>, CheckDestination>(
            static_cast<Self &>(*this), values, min, max,
            [](std::span<const std::byte> bytes) { return rfc8746::detail::from_endian<ByteOrder, value_type>(bytes); });
    }

    template <typename Array> resumable<status_code> resumable_decode_bounded(Array &array, std::uint64_t min, std::uint64_t max) {
        using array_type = std::remove_cvref_t<Array>;
        return resumable_decode_values<array_type::byte_order, rfc8746::MutableTypedArrayRangeTarget<array_type>>(array.values(), min, max);
    }

    template <rfc8746::typed_array_byte_order ByteOrder, typename Range> resumable<status_code> resumable_encode_values(Range &values) {
        using value_type = std::ranges::range_value_t<Range>;
        return tags::detail::resumable_encode_typed_array<rfc8746::typed_array_traits<value_type, ByteOrder>::tag>(
            static_cast<Self &>(*this), values, [](std::span<std::byte> output, std::span<const value_type> input) {
                rfc8746::detail::write_endian_payload_to<ByteOrder>(output, input);
            });
    }

    // Checked before the header goes out, so nothing is written on a miss
    template <typename Array> resumable<status_code> resumable_encode_bounded(const Array &array, std::size_t min, std::size_t max) {
        if (tags::detail::bounded_size_status(typed_array_element_count(array), min, max) != status_code::success) {
            return status_code::size_limit_exceeded;
        }
        return resumable_encode(array);
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
    [[nodiscard]] static std::uint64_t typed_array_element_count(const rfc8746::typed_array<T, ByteOrder> &array) {
        return static_cast<std::uint64_t>(array.span().size());
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
    [[nodiscard]] static std::uint64_t typed_array_element_count(const rfc8746::typed_array_ref<T, ByteOrder> &array) {
        return static_cast<std::uint64_t>(array.values().size());
    }

    template <typename R, rfc8746::typed_array_byte_order ByteOrder>
    [[nodiscard]] static std::uint64_t typed_array_element_count(const rfc8746::detail::typed_array_range_ref<R, ByteOrder> &array) {
        return tags::detail::typed_array_range_size(array.values());
    }

    template <typename Array> static void require_bounded_typed_array_element_count(const Array &array, std::size_t min, std::size_t max) {
        const auto size = typed_array_element_count(array);
        if (tags::detail::bounded_size_status(size, min, max) != status_code::success) {
            throw tags::detail::encode_status_exception{status_code::size_limit_exceeded};
        }
    }

    template <rfc8746::MutableTypedArrayRangeTarget Array>
    [[nodiscard]] status_code decode_mutable_typed_array_payload(Array &array, major_type major, std::byte info, std::size_t min,
                                                                 std::size_t max) {
        using value_type          = typename Array::value_type;
        constexpr auto byte_order = Array::byte_order;
        if (major != major_type::ByteString || info == std::byte{31}) {
            return status_code::no_match_for_bstr_on_buffer;
        }

        std::uint64_t byte_count{};
        auto          status = decode_payload_size(info, byte_count);
        if (status != status_code::success) {
            return status;
        }
        status = rfc8746::detail::bounded_typed_array_payload_size_status<value_type, byte_order>(byte_count, min, max);
        if (status != status_code::success) {
            return status;
        }
        if (byte_count % sizeof(value_type) != 0U) {
            return status_code::unexpected_group_size;
        }

        auto &dec = static_cast<Self &>(*this);
        return tags::detail::decode_typed_array_range<rfc8746::detail::native_matches_byte_order<byte_order>>(
            dec, array.values(), byte_count,
            [](std::span<const std::byte> bytes) { return rfc8746::detail::from_endian<byte_order, value_type>(bytes); });
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
        requires rfc8746::IsTypedArrayElementFor<T, ByteOrder>
    [[nodiscard]] status_code decode_typed_array_payload(rfc8746::typed_array<T, ByteOrder> &array, major_type payload_major,
                                                         std::byte payload_info) {
        using value_type = std::remove_cv_t<T>;
        if (payload_major != major_type::ByteString || payload_info == std::byte{31}) {
            return status_code::no_match_for_bstr_on_buffer;
        }

        auto         &dec = static_cast<Self &>(*this);
        std::uint64_t payload_size_u64{};
        auto          status = decode_payload_size(payload_info, payload_size_u64);
        if (status != status_code::success) {
            return status;
        }

        const auto payload_size = static_cast<std::size_t>(payload_size_u64);
        if constexpr (IsContiguous<typename Self::input_buffer_type>) {
            return tags::detail::consume_extension_bstring_payload(dec, payload_size_u64, [&](auto &&raw_payload) {
                if ((payload_size % sizeof(value_type)) != 0U) {
                    return status_code::unexpected_group_size;
                }
                array.values() = rfc8746::detail::materialize_values<value_type, ByteOrder>(
                    std::forward<decltype(raw_payload)>(raw_payload), payload_size);
                return status_code::success;
            });
        } else {
            std::vector<std::byte> raw_payload;
            status = tags::detail::decode_extension_bstring_payload_into(dec, payload_size_u64, raw_payload);
            if (status != status_code::success) {
                return status;
            }
            if ((payload_size % sizeof(value_type)) != 0U) {
                return status_code::unexpected_group_size;
            }
            array.values() = rfc8746::detail::materialize_values<value_type, ByteOrder>(std::move(raw_payload), payload_size);
            return status_code::success;
        }
    }

    template <typename Value, rfc8746::typed_array_byte_order ByteOrder, bool MaterializeNonContiguousPayload, typename Consume>
    [[nodiscard]] status_code decode_bounded_typed_array_bytes(major_type payload_major, std::byte payload_info, std::size_t min,
                                                               std::size_t max, Consume &&consume) {
        if (payload_major != major_type::ByteString || payload_info == std::byte{31}) {
            return status_code::no_match_for_bstr_on_buffer;
        }

        auto         &dec = static_cast<Self &>(*this);
        std::uint64_t payload_size_u64{};
        auto          status = decode_payload_size(payload_info, payload_size_u64);
        if (status != status_code::success) {
            return status;
        }
        status = rfc8746::detail::bounded_typed_array_payload_size_status<Value, ByteOrder>(payload_size_u64, min, max);
        if (status != status_code::success) {
            return status;
        }

        constexpr auto element_size = rfc8746::detail::typed_array_element_byte_size<Value, ByteOrder>();
        if ((payload_size_u64 % element_size) != 0U) {
            return status_code::unexpected_group_size;
        }

        const auto payload_size = static_cast<std::size_t>(payload_size_u64);
        if constexpr (MaterializeNonContiguousPayload && !IsContiguous<typename Self::input_buffer_type>) {
            std::vector<std::byte> raw_payload;
            status = tags::detail::decode_extension_bstring_payload_into(dec, payload_size_u64, raw_payload);
            if (status != status_code::success) {
                return status;
            }
            return std::forward<Consume>(consume)(std::move(raw_payload), payload_size);
        } else {
            return tags::detail::consume_extension_bstring_payload(dec, payload_size_u64, [&](auto &&raw_payload) {
                return std::forward<Consume>(consume)(std::forward<decltype(raw_payload)>(raw_payload), payload_size);
            });
        }
    }

    template <rfc8746::OwnedTypedArrayTarget Array>
    [[nodiscard]] status_code decode_bounded_owned_typed_array_payload(Array &array, major_type payload_major, std::byte payload_info,
                                                                       std::size_t min, std::size_t max) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;

        return decode_bounded_typed_array_bytes<value_type, array_type::byte_order, true>(
            payload_major, payload_info, min, max, [&](auto &&raw_payload, std::size_t payload_size) {
                array.values() = rfc8746::detail::materialize_values<value_type, array_type::byte_order>(
                    std::forward<decltype(raw_payload)>(raw_payload), payload_size);
                return status_code::success;
            });
    }

    template <typename Array>
        requires rfc8746::DecodableTypedArrayViewTargetFor<Self, Array>
    [[nodiscard]] status_code decode_bounded_typed_array_view_payload(Array &view, major_type payload_major, std::byte payload_info,
                                                                      std::size_t min, std::size_t max) {
        using array_type = std::remove_cvref_t<Array>;
        using value_type = typename array_type::value_type;
        using byte_range = typename array_type::payload_range_type;

        if constexpr (std::ranges::contiguous_range<const byte_range> && !IsContiguous<typename Self::input_buffer_type>) {
            return status_code::contiguous_view_on_non_contiguous_data;
        } else {
            return decode_bounded_typed_array_bytes<value_type, array_type::byte_order, false>(
                payload_major, payload_info, min, max, [&](auto &&raw_payload, std::size_t payload_size) {
                    auto payload = byte_range{std::forward<decltype(raw_payload)>(raw_payload)};
                    if (!rfc8746::detail::payload_range_size_matches(payload, payload_size)) {
                        return status_code::unexpected_group_size;
                    }
                    view = array_type::from_decoded_payload(std::move(payload), payload_size);
                    return status_code::success;
                });
        }
    }

    template <typename T, rfc8746::detail::TypedArrayPayloadRange ByteRange, rfc8746::typed_array_byte_order ByteOrder>
        requires(rfc8746::IsTypedArrayElementFor<T, ByteOrder> && rfc8746::detail::DecodableTypedArrayPayloadRange<Self, ByteRange>)
    [[nodiscard]] status_code decode_typed_array_view_payload(rfc8746::typed_array_view<T, ByteRange, ByteOrder> &view,
                                                              major_type payload_major, std::byte payload_info) {
        using value_type = std::remove_cv_t<T>;
        if (payload_major != major_type::ByteString || payload_info == std::byte{31}) {
            return status_code::no_match_for_bstr_on_buffer;
        }

        if constexpr (std::ranges::contiguous_range<const ByteRange> && !IsContiguous<typename Self::input_buffer_type>) {
            return status_code::contiguous_view_on_non_contiguous_data;
        } else {
            auto         &dec = static_cast<Self &>(*this);
            std::uint64_t payload_size_u64{};
            auto          status = decode_payload_size(payload_info, payload_size_u64);
            if (status != status_code::success) {
                return status;
            }

            const auto payload_size = static_cast<std::size_t>(payload_size_u64);
            return tags::detail::consume_extension_bstring_payload(dec, payload_size_u64, [&](auto &&raw_payload) {
                if ((payload_size % sizeof(value_type)) != 0U) {
                    return status_code::unexpected_group_size;
                }
                auto payload = ByteRange{std::forward<decltype(raw_payload)>(raw_payload)};
                if (!rfc8746::detail::payload_range_size_matches(payload, payload_size)) {
                    return status_code::unexpected_group_size;
                }
                view = rfc8746::typed_array_view<value_type, ByteRange, ByteOrder>::from_decoded_payload(std::move(payload), payload_size);
                return status_code::success;
            });
        }
    }

    [[nodiscard]] status_code decode_payload_size(std::byte payload_info, std::uint64_t &payload_size_u64) {
        auto      &dec    = static_cast<Self &>(*this);
        const auto status = tags::detail::decode_unsigned_argument(dec, payload_info, payload_size_u64);
        if (status != status_code::success) {
            return status;
        }
        if constexpr (std::numeric_limits<std::size_t>::max() < std::numeric_limits<std::uint64_t>::max()) {
            const auto payload_size_limit = static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
            if (payload_size_u64 > payload_size_limit) {
                return status_code::size_limit_exceeded;
            }
        }
        return status_code::success;
    }

    template <typename Payload> void encode_homogeneous_array_payload(const Payload &payload) {
        static_assert(IsArray<std::remove_cvref_t<Payload>>, "RFC 8746 rfc8746::homogeneous_array payload must encode as a CBOR array");

        auto &enc = static_cast<Self &>(*this);
        enc.encode(static_tag<rfc8746::homogeneous_array_tag>{});
        enc.encode(payload);
    }

    template <rfc8746::multi_dimensional_layout Layout, typename Dimensions, typename Array>
    void encode_multi_dimensional_array_payload(const Dimensions &dimensions, const Array &array) {
        static_assert(rfc8746::IsRFC8746DimensionArray<Dimensions>,
                      "RFC 8746 rfc8746::multi_dimensional_array dimensions must encode as a CBOR array of unsigned integers");
        static_assert(rfc8746::IsRFC8746EncodableArrayPayload<Array>, "RFC 8746 rfc8746::multi_dimensional_array payload must encode as an "
                                                                      "array, rfc8746::typed_array, or rfc8746::homogeneous_array");

        rfc8746::detail::validate_multi_dimensional_shape_or_throw(dimensions, array);

        auto &enc = static_cast<Self &>(*this);
        if constexpr (Layout == rfc8746::multi_dimensional_layout::row_major) {
            enc.encode(static_tag<rfc8746::multi_dimensional_array_tag>{});
        } else {
            enc.encode(static_tag<rfc8746::multi_dimensional_column_major_array_tag>{});
        }
        enc.encode(wrap_as_array{dimensions, array});
    }

    template <typename Fn>
    [[nodiscard]] status_code decode_extension_tag_payload(std::uint64_t expected_tag, major_type major, std::byte additional_info,
                                                           Fn &&decode_payload) {
        auto &dec = static_cast<Self &>(*this);
        return tags::detail::decode_tagged_payload(dec, expected_tag, major, additional_info, std::forward<Fn>(decode_payload));
    }

    template <typename Fn>
    [[nodiscard]] status_code decode_extension_tag_payload(std::uint64_t expected_tag, std::uint64_t tag, Fn &&decode_payload) {
        return tags::detail::decode_tagged_payload(expected_tag, tag, std::forward<Fn>(decode_payload));
    }

    void append_owned_payload_data(std::span<const std::byte> payload) {
        auto &enc = static_cast<Self &>(*this);
        tags::detail::append_extension_owned_bytes(enc, payload);
    }

    void encode_owned_payload(std::span<const std::byte> payload) {
        auto &enc = static_cast<Self &>(*this);
        tags::detail::encode_extension_bstr_payload(enc, payload);
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
        requires rfc8746::IsTypedArrayElementFor<T, ByteOrder>
    void encode_converted_payload(std::span<const T> values) {
        auto &enc = static_cast<Self &>(*this);
        tags::detail::encode_extension_bstr_header(enc, static_cast<std::uint64_t>(values.size_bytes()));
        tags::detail::append_extension_generated_bytes(enc, values.size_bytes(), [values](std::span<std::byte> payload) {
            rfc8746::detail::write_endian_payload_to<ByteOrder>(payload, values);
        });
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
        requires rfc8746::IsTypedArrayElementFor<T, ByteOrder>
    void encode_owned_values(std::span<const T> values) {
        using value_type = std::remove_cv_t<T>;
        auto &enc        = static_cast<Self &>(*this);

        if constexpr (rfc8746::detail::native_matches_byte_order<ByteOrder>) {
            enc.encode(static_tag<rfc8746::typed_array_traits<value_type, ByteOrder>::tag>{});
            encode_owned_payload(std::as_bytes(values));
        } else {
            enc.encode(static_tag<rfc8746::typed_array_traits<value_type, ByteOrder>::tag>{});
            encode_converted_payload<T, ByteOrder>(values);
        }
    }

    template <typename T, rfc8746::typed_array_byte_order ByteOrder>
        requires rfc8746::IsTypedArrayElementFor<T, ByteOrder>
    void encode_borrowed_values(std::span<const T> values) {
        using value_type = std::remove_cv_t<T>;
        auto &enc        = static_cast<Self &>(*this);

        if constexpr (rfc8746::detail::native_matches_byte_order<ByteOrder>) {
            enc.encode(static_tag<rfc8746::typed_array_traits<value_type, ByteOrder>::tag>{});
            enc.encode(as_bstr_range(std::as_bytes(values)));
        } else {
            enc.encode(static_tag<rfc8746::typed_array_traits<value_type, ByteOrder>::tag>{});
            encode_converted_payload<T, ByteOrder>(values);
        }
    }
};

} // namespace cbor::tags::codec

namespace cbor::tags {

// Ordinary view decoding only assigns the view once the whole payload is there,
// so retrying it is safe. Views don't encode.
template <typename T, rfc8746::detail::TypedArrayPayloadRange ByteRange, rfc8746::typed_array_byte_order ByteOrder, typename Self>
struct resumable_retry_traits<rfc8746::typed_array_view<T, ByteRange, ByteOrder>, codec::typed_array<Self>> {
    static constexpr bool encode = false;
    static constexpr bool decode = true;
};

// Same with bounds, they're checked before the payload
template <rfc8746::TypedArrayViewTarget Array, std::size_t Min, std::size_t Max, typename Self>
struct resumable_retry_traits<bounded_size<Array, Min, Max>, codec::typed_array<Self>> {
    static constexpr bool encode = false;
    static constexpr bool decode = true;
};

template <rfc8746::TypedArrayViewTarget Array, typename Self>
struct resumable_retry_traits<dynamic_bounded_size<Array>, codec::typed_array<Self>> {
    static constexpr bool encode = false;
    static constexpr bool decode = true;
};

} // namespace cbor::tags

namespace cbor::tags::rfc8746 {

template <typed_array_byte_order ByteOrder = typed_array_byte_order::little, typename T>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] byte_segments encode_typed_array_borrowed_segments(std::span<const T> values) {
    // The returned payload segment borrows from values and must not outlive the
    // referenced element storage. Use encode_typed_array_segments_copy for owned
    // portable output, including byte-order conversion.
    if constexpr (detail::native_matches_byte_order<ByteOrder>) {
        return encode_tagged_bstr_segments(typed_array_traits<std::remove_cv_t<T>, ByteOrder>::tag, std::as_bytes(values));
    } else {
        throw std::logic_error("RFC 8746 typed-array segmented zero-copy encode requires matching native byte order");
    }
}

template <typed_array_byte_order ByteOrder = typed_array_byte_order::little, tags::detail::ByteSegmentsOutputBuffer Segments, typename T>
    requires IsTypedArrayElementFor<T, ByteOrder>
void encode_typed_array_borrowed_segments_into(Segments &segments, std::span<const T> values) {
    // The appended payload segment borrows from values and must not outlive the
    // referenced element storage. Use encode_typed_array_segments_copy for owned
    // portable output, including byte-order conversion.
    if constexpr (detail::native_matches_byte_order<ByteOrder>) {
        encode_tagged_bstr_segments_into(segments, typed_array_traits<std::remove_cv_t<T>, ByteOrder>::tag, std::as_bytes(values));
    } else {
        throw std::logic_error("RFC 8746 typed-array segmented zero-copy encode requires matching native byte order");
    }
}

template <typed_array_byte_order ByteOrder = typed_array_byte_order::little, typename T>
    requires(!std::is_const_v<T> && IsTypedArrayElementFor<T, ByteOrder>)
[[nodiscard]] byte_segments encode_typed_array_borrowed_segments(std::span<T> values) {
    return encode_typed_array_borrowed_segments<ByteOrder>(std::span<const T>{values.data(), values.size()});
}

template <typed_array_byte_order ByteOrder = typed_array_byte_order::little, tags::detail::ByteSegmentsOutputBuffer Segments, typename T>
    requires(!std::is_const_v<T> && IsTypedArrayElementFor<T, ByteOrder>)
void encode_typed_array_borrowed_segments_into(Segments &segments, std::span<T> values) {
    encode_typed_array_borrowed_segments_into<ByteOrder>(segments, std::span<const T>{values.data(), values.size()});
}

template <typed_array_byte_order ByteOrder = typed_array_byte_order::little, typename T>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] byte_segments encode_typed_array_segments_copy(std::span<const T> values) {
    const auto tag_header = tags::detail::encode_cbor_tag_header(typed_array_traits<std::remove_cv_t<T>, ByteOrder>::tag);
    auto       payload    = std::vector<std::byte>(values.size_bytes());
    detail::write_endian_payload_to<ByteOrder>(std::span<std::byte>{payload}, values);
    const auto bstr_header = tags::detail::encode_cbor_bstr_header(payload.size());

    byte_segments segments;
    segments.reserve(3);
    segments.append_owned(tag_header.span());
    segments.append_owned(bstr_header.span());
    segments.append_owned(payload);
    return segments;
}

template <typed_array_byte_order ByteOrder = typed_array_byte_order::little, typename T>
    requires(!std::is_const_v<T> && IsTypedArrayElementFor<T, ByteOrder>)
[[nodiscard]] byte_segments encode_typed_array_segments_copy(std::span<T> values) {
    return encode_typed_array_segments_copy<ByteOrder>(std::span<const T>{values.data(), values.size()});
}

template <typename T>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
[[nodiscard]] byte_segments encode_typed_array_borrowed_segments_be(std::span<const T> values) {
    return encode_typed_array_borrowed_segments<typed_array_byte_order::big>(values);
}

template <typename T>
    requires(!std::is_const_v<T> && IsTypedArrayElementFor<T, typed_array_byte_order::big>)
[[nodiscard]] byte_segments encode_typed_array_borrowed_segments_be(std::span<T> values) {
    return encode_typed_array_borrowed_segments_be(std::span<const T>{values.data(), values.size()});
}

template <typename T>
    requires IsTypedArrayElementFor<T, typed_array_byte_order::big>
[[nodiscard]] byte_segments encode_typed_array_segments_copy_be(std::span<const T> values) {
    return encode_typed_array_segments_copy<typed_array_byte_order::big>(values);
}

template <typename T>
    requires(!std::is_const_v<T> && IsTypedArrayElementFor<T, typed_array_byte_order::big>)
[[nodiscard]] byte_segments encode_typed_array_segments_copy_be(std::span<T> values) {
    return encode_typed_array_segments_copy_be(std::span<const T>{values.data(), values.size()});
}

template <typename T, typed_array_byte_order ByteOrder>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] byte_segments encode_segments(const typed_array_ref<T, ByteOrder> &array) {
    return encode_typed_array_borrowed_segments<ByteOrder>(array.values());
}

template <typename R, typed_array_byte_order ByteOrder>
[[nodiscard]] byte_segments encode_segments(const detail::typed_array_range_ref<R, ByteOrder> &array) {
    using value_type = std::ranges::range_value_t<R>;
    if constexpr (std::ranges::contiguous_range<R> && std::ranges::sized_range<R>) {
        return encode_typed_array_borrowed_segments<ByteOrder>(
            std::span<const value_type>{std::ranges::data(array.values()), std::ranges::size(array.values())});
    } else {
        // Discontiguous source elements cannot form one borrowed byte span.
        byte_segments segments;
        const auto    count = tags::detail::typed_array_range_size(array.values());
        if (count > std::numeric_limits<std::uint64_t>::max() / sizeof(value_type)) {
            throw tags::detail::encode_status_exception{status_code::size_limit_exceeded};
        }
        segments.append_owned(tags::detail::encode_cbor_tag_header(typed_array_traits<value_type, ByteOrder>::tag));
        segments.append_owned(tags::detail::encode_cbor_bstr_header(count * sizeof(value_type)));
        for (const auto value : array.values()) {
            const auto bits = detail::native_to_wire_bits<ByteOrder>(detail::to_bits<ByteOrder>(value));
            segments.append_owned(std::as_bytes(std::span{&bits, 1}));
        }
        return segments;
    }
}

template <typename T, typed_array_byte_order ByteOrder>
    requires IsTypedArrayElementFor<T, ByteOrder>
[[nodiscard]] byte_segments encode_segments(const typed_array<T, ByteOrder> &array) {
    return encode_typed_array_segments_copy<ByteOrder>(array.span());
}

} // namespace cbor::tags::rfc8746
