#pragma once

#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/float16_ieee754.h"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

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

template <typename T, typed_array_byte_order ByteOrder>
concept IsTypedArrayElementFor = requires {
    typename typed_array_traits<std::remove_cv_t<T>, ByteOrder>::bit_type;
    { typed_array_traits<std::remove_cv_t<T>, ByteOrder>::tag } -> std::convertible_to<std::uint64_t>;
};

template <typename T>
concept IsTypedArrayElement = IsTypedArrayElementFor<T, typed_array_byte_order::little>;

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

    // Check the source lifetime before converting it to a read-only span.
    template <typename R>
        requires((std::is_lvalue_reference_v<R> || std::ranges::borrowed_range<R>) &&
                 std::convertible_to<R &&, std::span<const value_type>>)
    constexpr explicit typed_array_ref(R &&values) noexcept(std::is_nothrow_constructible_v<std::span<const value_type>, R &&>)
        : values_(std::forward<R>(values)) {}

    [[nodiscard]] constexpr std::span<const value_type> values() const noexcept { return values_; }

  private:
    std::span<const value_type> values_{};
};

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

namespace detail {

// Structural wrappers store object addresses. Converting an lvalue to a
// different array type could create a temporary, so check pointer conversion.
template <typename Source, typename Array>
concept ArrayLvalue = std::is_lvalue_reference_v<Source> && std::convertible_to<std::remove_reference_t<Source> *, const Array *>;

} // namespace detail

template <typename Array>
    requires IsArray<std::remove_cvref_t<Array>>
class homogeneous_array_ref {
  public:
    using array_type                              = std::remove_cvref_t<Array>;
    static constexpr std::uint64_t cbor_array_tag = homogeneous_array_tag;

    template <detail::ArrayLvalue<array_type> Values>
    constexpr explicit homogeneous_array_ref(Values &&values) noexcept : values_(std::addressof(values)) {}

    [[nodiscard]] constexpr const array_type &values() const noexcept { return *values_; }

  private:
    const array_type *values_;
};

template <typename T> struct is_homogeneous_array_wrapper : std::false_type {};
template <typename Array> struct is_homogeneous_array_wrapper<homogeneous_array<Array>> : std::true_type {};
template <typename Array> struct is_homogeneous_array_wrapper<homogeneous_array_ref<Array>> : std::true_type {};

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

    template <detail::ArrayLvalue<dimensions_type> Shape, detail::ArrayLvalue<array_type> Values>
    constexpr multi_dimensional_array_ref(Shape &&dimensions, Values &&values) noexcept
        : dimensions_(std::addressof(dimensions)), values_(std::addressof(values)) {}

    [[nodiscard]] constexpr const dimensions_type &dimensions() const noexcept { return *dimensions_; }
    [[nodiscard]] constexpr const array_type      &values() const noexcept { return *values_; }

  private:
    const dimensions_type *dimensions_;
    const array_type      *values_;
};

} // namespace cbor::tags::rfc8746
