#pragma once

#include "cbor_tags/detail/cbor_range_concepts.h"
#include "cbor_tags/detail/cbor_variant_traits.h"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

// Recognize Boost's fixed array without making Boost a dependency.
namespace boost {
template <typename T, std::size_t N> class array;
}

namespace cbor::tags {

enum class status_code : std::uint8_t;

/** CBOR major type encoded in the high three bits of an initial byte. */
enum class major_type : std::uint8_t {
    UnsignedInteger = 0,
    NegativeInteger = 1,
    ByteString      = 2,
    TextString      = 3,
    Array           = 4,
    Map             = 5,
    Tag             = 6,
    Simple          = 7
};

/** Options supplying the result type and group wrapping policy for an encoder or decoder. */
template <typename T>
concept IsOptions = requires(T) {
    typename T::is_options;
    typename T::return_type;
    { T::wrap_groups } -> std::convertible_to<bool>;
};

namespace detail {

template <typename T>
concept HasStrictIntegerDecodeOption = requires {
    { T::strict_integer_decode } -> std::convertible_to<bool>;
};

template <typename T, bool HasOption = HasStrictIntegerDecodeOption<T>> struct strict_integer_decode_option : std::false_type {};

template <typename T> struct strict_integer_decode_option<T, true> : std::bool_constant<static_cast<bool>(T::strict_integer_decode)> {};

template <typename T> inline constexpr bool strict_integer_decode_option_v = strict_integer_decode_option<T>::value;

template <typename T>
concept HasInputOutputAliasCheckOption = requires {
    { T::check_input_output_aliasing } -> std::convertible_to<bool>;
};

template <typename T, bool HasOption = HasInputOutputAliasCheckOption<T>> struct input_output_alias_check_option : std::true_type {};

template <typename T>
struct input_output_alias_check_option<T, true> : std::bool_constant<static_cast<bool>(T::check_input_output_aliasing)> {};

template <typename T> inline constexpr bool input_output_alias_check_option_v = input_output_alias_check_option<T>::value;

template <typename T>
concept CodecStatusResult = requires(T result) {
    { result.has_value() } -> std::convertible_to<bool>;
    { result.error() } -> std::convertible_to<status_code>;
};

template <typename T>
concept HasEncodedCborTagObserver = requires(T &observer, std::uint64_t tag) {
    { observer.observe_encoded_cbor_tag(tag) } -> std::same_as<void>;
};

template <typename T>
concept HasDecodedCborTagObserver = requires(T &observer, std::uint64_t tag) {
    { observer.observe_decoded_cbor_tag(tag) } -> std::same_as<status_code>;
};

} // namespace detail

template <typename T>
concept IsCborBufferByte =
    std::same_as<std::remove_cvref_t<T>, std::byte> ||
    (std::integral<std::remove_cvref_t<T>> && sizeof(std::remove_cvref_t<T>) == 1 && !std::same_as<std::remove_cvref_t<T>, bool>);

/**
 * A byte range that models both `std::ranges::common_range` and `std::ranges::bidirectional_range` when const.
 * The decoder accepts unsized input. If the range supplies a size, it must match the available bytes.
 */
template <typename T>
concept CborInputBuffer =
    std::ranges::range<std::remove_cvref_t<T>> && std::ranges::range<const std::remove_cvref_t<T>> &&
    std::ranges::common_range<const std::remove_cvref_t<T>> && IsCborBufferByte<std::ranges::range_value_t<std::remove_cvref_t<T>>> &&
    (std::ranges::contiguous_range<const std::remove_cvref_t<T>> || std::ranges::bidirectional_range<const std::remove_cvref_t<T>>);

template <typename T> constexpr auto cbor_tag(const T &obj);

/** Specialize for a class to supply its CBOR tag number without constructing an instance. */
template <typename T> constexpr auto cbor_tag() {
    struct Anonymous {};
    return Anonymous{};
}

// Probe for a customization separately from its return type to diagnose incompatible results.
template <typename T, typename Class>
concept HasRawTranscodeFreeFunction = requires(T t, Class c) { transcode(t, std::forward<Class>(c)); };

template <typename T, typename Class>
concept HasRawEncodeFreeFunction = requires(T t, Class c) { encode(t, std::forward<Class>(c)); };

template <typename T, typename Class>
concept HasRawDecodeFreeFunction = requires(T t, Class c) { decode(t, std::forward<Class>(c)); };

template <typename T, typename Class>
concept HasTranscodeFreeFunction = HasRawTranscodeFreeFunction<T, Class> && requires(T t, Class c) {
    { transcode(t, std::forward<Class>(c)) } -> detail::CodecStatusResult;
};

template <typename T, typename Class>
concept HasEncodeFreeFunction = HasRawEncodeFreeFunction<T, Class> && requires(T t, Class c) {
    { encode(t, std::forward<Class>(c)) } -> detail::CodecStatusResult;
};

template <typename T, typename Class>
concept HasDecodeFreeFunction = HasRawDecodeFreeFunction<T, Class> && requires(T t, Class c) {
    { decode(t, std::forward<Class>(c)) } -> detail::CodecStatusResult;
};

template <typename T>
concept IsContiguous = requires(T) { requires std::ranges::contiguous_range<T>; };

struct float16_t;

struct negative;

struct integer;

struct simple;

template <typename T> struct as_indefinite;
template <typename T> struct as_named_map;
template <typename T> struct as_named_group;
template <typename T> struct as_named_extension;
template <typename T, std::size_t Min, std::size_t Max> struct bounded_size;
template <typename T> struct dynamic_bounded_size;

/** Reads only a text string header. The size counts bytes and is zero for an indefinite string. */
struct as_text_any {
    std::uint64_t size{};
    bool          indefinite{};
};

/** Reads only a byte string header. The size counts bytes and is zero for an indefinite string. */
struct as_bstr_any {
    std::uint64_t size{};
    bool          indefinite{};
};

/** Reads only an array header. The size counts elements and is zero for an indefinite array. */
struct as_array_any {
    std::uint64_t size{};
    bool          indefinite{};
};

/** Reads only a map header. The size counts key-value pairs and is zero for an indefinite map. */
struct as_map_any {
    std::uint64_t size{};
    bool          indefinite{};
};

/** Consumes a break marker. The caller checks that the current indefinite item can end here. */
struct indefinite_break {};

/** Reads any tag number and leaves the tagged value for the next decode. */
struct as_tag_any {
    std::uint64_t tag;
};

struct array_as_map;
struct map_as_array;

template <typename T>
concept IsTextHeader = std::is_same_v<T, as_text_any>;

template <typename T>
concept IsBinaryHeader = std::is_same_v<T, as_bstr_any>;

template <typename T>
concept IsArrayHeader = std::is_same_v<T, as_array_any>;

template <typename T>
concept IsMapHeader = std::is_same_v<T, as_map_any>;

template <typename T>
concept IsTagHeader = std::is_same_v<T, as_tag_any>;

template <typename T>
concept IsAnyHeader = IsArrayHeader<T> || IsMapHeader<T> || IsTagHeader<T> || IsTextHeader<T> || IsBinaryHeader<T>;

template <typename T>
concept IsIndefiniteBreak = std::is_same_v<T, indefinite_break>;

// The half-precision wrapper can choose its own in-memory layout.
template <typename T>
concept IsFloat16 = std::is_same_v<T, float16_t>;

template <typename T>
concept IsFloat32 = std::is_same_v<T, float> && requires(T t) { sizeof(t) == 4; };

template <typename T>
concept IsFloat64 = std::is_same_v<T, double> && requires(T t) { sizeof(t) == 8; };

template <typename T>
concept IsBool = std::is_same_v<T, bool>;

template <typename T>
concept IsNull = std::is_same_v<T, std::nullptr_t>;

template <typename T>
concept IsSimple = IsFloat16<T> || IsFloat32<T> || IsFloat64<T> || IsBool<T> || IsNull<T> || std::is_same_v<T, simple>;

template <typename T>
concept IsEnum = std::is_enum_v<T>;

template <typename T>
concept IsUnsigned = (std::is_unsigned_v<T> && std::is_integral_v<T> && !IsSimple<T>);

template <typename T>
concept IsEnumUnsigned = IsEnum<T> && IsUnsigned<std::underlying_type_t<T>>;

template <typename T>
concept IsUnsignedOrEnum = IsUnsigned<T> || IsEnumUnsigned<T>;

template <typename T>
concept IsSigned = ((std::is_signed_v<T> && std::is_integral_v<T> && !IsSimple<T>) || std::is_same_v<T, integer>);

template <typename T>
concept IsEnumSigned = IsEnum<T> && IsSigned<std::underlying_type_t<T>>;

template <typename T>
concept IsSignedOrEnum = IsSigned<T> || IsEnumSigned<T>;

template <typename T>
concept IsNegative = std::is_same_v<T, negative>;

template <typename T>
concept IsInteger = IsUnsigned<T> || IsSigned<T> || IsNegative<T>;

template <typename T>
concept IsView = std::ranges::view<T>;

template <typename T>
concept IsBasicStringView = requires {
    typename std::remove_cvref_t<T>::traits_type;
    requires std::same_as<std::remove_cvref_t<T>, std::basic_string_view<typename std::remove_cvref_t<T>::value_type,
                                                                         typename std::remove_cvref_t<T>::traits_type>>;
};

template <typename T>
concept IsConstView = IsView<T> && (IsBasicStringView<T> || requires {
                          typename std::remove_cvref_t<T>::element_type;
                          requires std::is_const_v<typename std::remove_cvref_t<T>::element_type>;
                      });

template <typename T>
concept IsConstBinaryView = IsConstView<T> && std::is_same_v<typename T::value_type, std::byte>;

template <typename T>
concept IsConstTextView = IsConstView<T> && std::is_same_v<typename T::value_type, char>;

template <typename T> struct indefinite_value_type {
    using type = void;
};

template <typename T> struct indefinite_value_type<as_indefinite<T>> {
    using type = T;
};

template <typename T> using indefinite_value_t = std::remove_cvref_t<typename indefinite_value_type<std::remove_cvref_t<T>>::type>;

template <typename T>
concept IsIndefiniteWrapper = !std::is_same_v<typename indefinite_value_type<std::remove_cvref_t<T>>::type, void>;

template <typename T> struct named_map_value_type {
    using type = void;
};

template <typename T> struct named_map_value_type<as_named_map<T>> {
    using type = T;
};

template <typename T> using named_map_value_t = std::remove_cvref_t<typename named_map_value_type<std::remove_cvref_t<T>>::type>;

template <typename T>
concept IsNamedMapWrapper = !std::is_same_v<typename named_map_value_type<std::remove_cvref_t<T>>::type, void>;

template <typename T> struct named_group_value_type {
    using type = void;
};

template <typename T> struct named_group_value_type<as_named_group<T>> {
    using type = T;
};

template <typename T> using named_group_value_t = std::remove_cvref_t<typename named_group_value_type<std::remove_cvref_t<T>>::type>;

template <typename T>
concept IsNamedGroupWrapper = !std::is_same_v<typename named_group_value_type<std::remove_cvref_t<T>>::type, void>;

template <typename T> struct named_extension_value_type {
    using type = void;
};

template <typename T> struct named_extension_value_type<as_named_extension<T>> {
    using type = T;
};

template <typename T>
using named_extension_value_t = std::remove_cvref_t<typename named_extension_value_type<std::remove_cvref_t<T>>::type>;

template <typename T>
concept IsNamedExtensionWrapper = !std::is_same_v<typename named_extension_value_type<std::remove_cvref_t<T>>::type, void>;

template <typename T>
concept IsNamedWrapper = IsNamedMapWrapper<T> || IsNamedGroupWrapper<T> || IsNamedExtensionWrapper<T>;

namespace detail {

template <typename T> inline constexpr bool is_bounded_size_v = false;

template <typename T, std::size_t Min, std::size_t Max> inline constexpr bool is_bounded_size_v<bounded_size<T, Min, Max>> = true;

template <typename T> inline constexpr bool is_dynamic_bounded_size_v = false;

template <typename T> inline constexpr bool is_dynamic_bounded_size_v<dynamic_bounded_size<T>> = true;

} // namespace detail

template <typename T>
concept IsBoundedSizeWrapper = detail::is_bounded_size_v<std::remove_cvref_t<T>>;

template <typename T>
concept IsDynamicBoundedSizeWrapper = detail::is_dynamic_bounded_size_v<std::remove_cvref_t<T>>;

template <typename T>
concept IsAnyBoundedSizeWrapper = IsBoundedSizeWrapper<T> || IsDynamicBoundedSizeWrapper<T>;

template <typename T>
concept IsTextChar = std::is_integral_v<std::remove_cv_t<T>> && sizeof(std::remove_cv_t<T>) == 1 &&
                     (std::same_as<std::remove_cv_t<T>, char> || std::is_signed_v<std::remove_cv_t<T>>);

template <typename T>
concept IsTextStringBase =
    IsTextHeader<std::remove_cvref_t<T>> || IsConstTextView<std::remove_cvref_t<T>> || requires(std::remove_cvref_t<T> t) {
        requires IsTextChar<typename std::remove_cvref_t<T>::value_type>;
        { t.substr(0, 1) };
    };

template <typename T>
concept IsBinaryStringBase = IsBinaryHeader<std::remove_cvref_t<T>> ||
                             std::is_same_v<std::remove_cvref_t<std::ranges::range_value_t<std::remove_cvref_t<T>>>, std::byte> ||
                             IsConstBinaryView<std::remove_cvref_t<T>>;

template <typename T>
concept IsStringBase = IsTextStringBase<T> || IsBinaryStringBase<T>;

template <typename T>
concept IsByteLike = detail::RangeByteLike<T>;

template <typename T>
concept IsByteLikeRange = detail::ByteLikeRange<T>;

template <typename T>
concept IsTuplePairLike = detail::TuplePairLike<T>;

template <typename T>
concept IsMemberPairLike = detail::MemberPairLike<T>;

template <typename T>
concept IsPairLike = detail::PairLike<T>;

template <typename T>
concept IsPairLikeRange = detail::PairLikeRange<T>;

template <class T> constexpr bool is_optional_v = detail::is_optional_v<T>;

namespace detail {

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

} // namespace detail

template <typename T>
concept IsRangeOfCborValuesBase =
    detail::RangeOfCborValuesBase<T, IsStringBase<std::remove_cvref_t<T>>, is_optional_v<std::remove_cvref_t<T>>>;

/** A fixed-capacity array or writable span, including spans whose extent is set at runtime. */
template <typename T>
concept IsFixedArray = requires {
    typename T::value_type;
    typename T::size_type;
} && (detail::is_fixed_array_span_v<T> || detail::is_static_array<T>::value);

template <typename T>
concept CborFixedOutputBuffer = IsFixedArray<std::remove_cvref_t<T>> && requires(std::remove_cvref_t<T> buffer) {
    { buffer[typename std::remove_cvref_t<T>::size_type{}] } -> std::assignable_from<typename std::remove_cvref_t<T>::value_type>;
};

template <typename T>
concept CborAppendOutputBuffer = requires(std::remove_cvref_t<T> &buffer, typename std::remove_cvref_t<T>::value_type byte) {
    buffer.push_back(byte);
    buffer.insert(buffer.end(), &byte, &byte + 1);
};

namespace detail {
template <typename T> struct is_segment_output_buffer : std::false_type {};
} // namespace detail

template <typename T>
concept CborByteOutputBuffer =
    requires {
        typename std::remove_cvref_t<T>::value_type;
        typename std::remove_cvref_t<T>::size_type;
    } && (!std::is_const_v<std::remove_reference_t<T>>) && IsCborBufferByte<typename std::remove_cvref_t<T>::value_type> &&
    (CborFixedOutputBuffer<T> || CborAppendOutputBuffer<T>);

template <typename T>
concept CborSegmentOutputBuffer =
    requires {
        typename std::remove_cvref_t<T>::value_type;
        typename std::remove_cvref_t<T>::size_type;
    } && (!std::is_const_v<std::remove_reference_t<T>>) && IsCborBufferByte<typename std::remove_cvref_t<T>::value_type> &&
    detail::is_segment_output_buffer<std::remove_cvref_t<T>>::value;

/** Writable CBOR output backed by fixed storage, an appendable byte container or a sequence of segments. */
template <typename T>
concept CborOutputBuffer = CborByteOutputBuffer<T> || CborSegmentOutputBuffer<T>;

template <typename T>
concept IsMapBase = IsMapHeader<std::remove_cvref_t<T>> || detail::MapLikeContainer<T, IsRangeOfCborValuesBase<std::remove_cvref_t<T>>>;

template <typename T>
concept IsArrayBase =
    IsArrayHeader<std::remove_cvref_t<T>> || (IsRangeOfCborValuesBase<std::remove_cvref_t<T>> && !IsMapBase<std::remove_cvref_t<T>>);

template <typename T>
concept IsIndefiniteTextString = IsIndefiniteWrapper<T> && IsTextStringBase<indefinite_value_t<T>>;

template <typename T>
concept IsIndefiniteBinaryString = IsIndefiniteWrapper<T> && IsBinaryStringBase<indefinite_value_t<T>>;

template <typename T>
concept IsIndefiniteMap = IsIndefiniteWrapper<T> && IsMapBase<indefinite_value_t<T>>;

template <typename T>
concept IsIndefiniteArray = IsIndefiniteWrapper<T> && IsArrayBase<indefinite_value_t<T>>;

template <typename T>
concept IsTextString = IsTextStringBase<T> || IsIndefiniteTextString<T>;

template <typename T>
concept IsBinaryString = IsBinaryStringBase<T> || IsIndefiniteBinaryString<T>;

template <typename T>
concept IsString = IsTextString<T> || IsBinaryString<T>;

template <typename T>
concept IsRangeOfCborValues = IsRangeOfCborValuesBase<T>;

template <typename T>
concept IsMap = IsMapBase<T> || IsIndefiniteMap<T>;

template <typename T>
concept IsArray = IsArrayBase<T> || IsIndefiniteArray<T>;

template <typename T>
concept IsMultiMap = IsMap<T> && requires(T t) {
    { t.equal_range(std::declval<typename T::key_type>()) } -> std::same_as<std::pair<typename T::iterator, typename T::iterator>>;
    requires !requires {
        { t.insert_or_assign(std::declval<typename T::key_type>(), std::declval<typename T::mapped_type>()) };
    };
};

template <typename T>
concept IsTuple = requires {
    requires(!IsFixedArray<std::remove_cvref_t<T>>);
    typename std::tuple_size<std::remove_cvref_t<T>>::type;
    typename std::tuple_element_t<0, std::remove_cvref_t<T>>;
};

namespace detail {

struct FalseType {};

} // namespace detail

template <std::uint64_t T> struct static_tag;
template <IsUnsigned T> struct dynamic_tag;

template <typename T>
concept HasDynamicTag = std::is_same_v<T, dynamic_tag<typename T::value_type>> || requires(T t) {
    { t.cbor_tag } -> std::convertible_to<std::uint64_t>;
    requires std::is_same_v<decltype(t.cbor_tag), dynamic_tag<typename decltype(t.cbor_tag)::value_type>>;
};

template <typename T> struct is_static_tag_t : std::false_type {};

template <std::uint64_t T> struct is_static_tag_t<static_tag<T>> : std::true_type {};

template <typename T>
concept is_dynamic_tag_t = std::is_same_v<T, dynamic_tag<uint8_t>> || std::is_same_v<T, dynamic_tag<uint16_t>> ||
                           std::is_same_v<T, dynamic_tag<uint32_t>> || std::is_same_v<T, dynamic_tag<uint64_t>>;

template <typename T>
concept HasStaticTag = requires {
    { T::cbor_tag } -> std::convertible_to<std::uint64_t>;
    requires is_static_tag_t<decltype(T::cbor_tag)>::value;
    requires(!HasDynamicTag<T>);
};

template <typename T>
concept HasInlineTag = requires {
    requires IsUnsigned<decltype(T::cbor_tag)>;
    { T::cbor_tag } -> std::convertible_to<std::uint64_t>;
    requires(!HasDynamicTag<T>);
    requires(!HasStaticTag<T>);
};

/** Declare `Access` as a friend to let the library invoke private codec hooks and read private tag metadata. */
struct Access {
  private:
    template <typename T, typename Class>
    static constexpr bool has_transcode = requires(T &transcoder, Class &obj) { obj.transcode(transcoder); };

    template <typename T, typename Class> static constexpr bool has_encode = requires(T &encoder, Class &obj) { obj.encode(encoder); };

    template <typename T, typename Class> static constexpr bool has_decode = requires(T &decoder, Class &obj) { obj.decode(decoder); };

    template <typename T> static constexpr bool has_object_tag = requires(const T &obj) { obj.cbor_tag; };

    template <typename T> static constexpr bool has_type_tag = requires { T::cbor_tag; };

    template <typename T, typename Class>
    static constexpr bool has_resumable_decode = requires(T &decoder, Class &obj) { obj.resumable_decode(decoder); };

    template <typename T, typename Class>
    static constexpr bool has_resumable_encode = requires(T &encoder, const Class &obj) { obj.resumable_encode(encoder); };

    template <typename T, typename Class>
    static constexpr bool has_resumable_transcode = requires(T &codec, Class &obj) { obj.resumable_transcode(codec); };

  public:
    template <typename T, typename Class> static constexpr auto resumable_decode(T &decoder, Class &obj) {
        if constexpr (has_resumable_decode<T, Class>)
            return obj.resumable_decode(decoder);
        else
            return detail::FalseType{};
    }

    template <typename T, typename Class> static constexpr auto resumable_encode(T &encoder, const Class &obj) {
        if constexpr (has_resumable_encode<T, Class>)
            return obj.resumable_encode(encoder);
        else
            return detail::FalseType{};
    }

    template <typename T, typename Class> static constexpr auto resumable_transcode(T &codec, Class &obj) {
        if constexpr (has_resumable_transcode<T, Class>)
            return obj.resumable_transcode(codec);
        else
            return detail::FalseType{};
    }

    template <typename T, typename Class> static constexpr auto transcode(T &transcoder, Class &&obj) {
        if constexpr (has_transcode<T, Class>) {
            return obj.transcode(transcoder);
        } else {
            return detail::FalseType{};
        }
    }

    template <typename T, typename Class> static constexpr auto encode(T &encoder, Class &&obj) {
        if constexpr (has_encode<T, Class>) {
            return obj.encode(encoder);
        } else {
            return detail::FalseType{};
        }
    }

    template <typename T, typename Class> static constexpr auto decode(T &decoder, Class &&obj) {
        if constexpr (has_decode<T, Class>) {
            return obj.decode(decoder);
        } else {
            return detail::FalseType{};
        }
    }

    template <typename T> static constexpr auto cbor_tag(const T &obj) {
        if constexpr (has_object_tag<T>) {
            return obj.cbor_tag;
        } else {
            return detail::FalseType{};
        }
    }

    template <typename T> static constexpr auto cbor_tag() {
        if constexpr (has_type_tag<T>) {
            if constexpr (is_static_tag_t<decltype(T::cbor_tag)>::value) {
                return decltype(T::cbor_tag){};
            } else if constexpr (HasInlineTag<T>) {
                return T::cbor_tag;
            } else {
                return detail::FalseType{};
            }
        } else if constexpr (has_tag_without_object<T>) {
            return cbor_tag<T>();
        } else if constexpr (has_default_object_tag<T>) {
            return cbor_tag(T{});
        } else {
            return detail::FalseType{};
        }
    }

  private:
    // These probes need both Access::cbor_tag overloads in scope.
    template <typename T> static constexpr bool has_tag_without_object = requires { cbor_tag<T>(); };

    template <typename T> static constexpr bool has_default_object_tag = requires { cbor_tag(T{}); };
};

// Clang 22/23 can assert when normalizing a concept-id that contains the codec's template-template pack.
// Double negation makes that use one atomic constraint.
#if defined(__clang__) && !defined(__apple_build_version__) && (__clang_major__ == 22 || __clang_major__ == 23)
#define CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(...) (!!(__VA_ARGS__))
#else
#define CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(...) (__VA_ARGS__)
#endif

template <typename T, typename Class>
concept HasRawTranscodeMethod =
    !std::same_as<std::remove_cvref_t<decltype(Access::transcode(std::declval<T &>(), std::declval<Class &>()))>, detail::FalseType>;

template <typename T, typename Class>
concept HasRawEncodeMethod =
    !std::same_as<std::remove_cvref_t<decltype(Access::encode(std::declval<T &>(), std::declval<Class &>()))>, detail::FalseType>;

template <typename T, typename Class>
concept HasRawDecodeMethod =
    !std::same_as<std::remove_cvref_t<decltype(Access::decode(std::declval<T &>(), std::declval<Class &>()))>, detail::FalseType>;

template <typename T, typename Class>
concept HasTranscodeMethod = requires(T t, Class c) {
    { Access::transcode(t, c) } -> detail::CodecStatusResult;
};

template <typename T, typename Class>
concept HasEncodeMethod = requires(T t, Class c) {
    { Access::encode(t, c) } -> detail::CodecStatusResult;
};

template <typename T, typename Class>
concept HasDecodeMethod = requires(T t, Class c) {
    { Access::decode(t, c) } -> detail::CodecStatusResult;
};

template <typename T, typename Class>
concept HasIncompatibleEncodingCustomization =
    std::is_class_v<Class> && (!std::same_as<std::remove_cvref_t<T>, std::remove_cvref_t<Class>>) &&
    ((HasRawTranscodeMethod<T, Class> && !HasTranscodeMethod<T, Class>) || (HasRawEncodeMethod<T, Class> && !HasEncodeMethod<T, Class>) ||
     (HasRawTranscodeFreeFunction<T, Class> && !HasTranscodeFreeFunction<T, Class>) ||
     (HasRawEncodeFreeFunction<T, Class> && !HasEncodeFreeFunction<T, Class>));

template <typename T, typename Class>
concept HasIncompatibleDecodingCustomization =
    std::is_class_v<Class> && (!std::same_as<std::remove_cvref_t<T>, std::remove_cvref_t<Class>>) &&
    ((HasRawTranscodeMethod<T, Class> && !HasTranscodeMethod<T, Class>) || (HasRawDecodeMethod<T, Class> && !HasDecodeMethod<T, Class>) ||
     (HasRawTranscodeFreeFunction<T, Class> && !HasTranscodeFreeFunction<T, Class>) ||
     (HasRawDecodeFreeFunction<T, Class> && !HasDecodeFreeFunction<T, Class>));

template <typename T>
concept HasTagNonConstructible = requires(T) {
    { cbor::tags::cbor_tag<T>() } -> std::convertible_to<std::uint64_t>;
};

/** An unqualified `cbor_tag(value)` supplies the tag number through argument-dependent lookup. */
template <typename T>
concept HasTagFreeFunction = requires(T t) {
    { cbor_tag(t) } -> std::convertible_to<std::uint64_t>;
};

/** The class supplies its tag number through an accessible `cbor_tag` data member. */
template <typename T>
concept HasTagMember = requires(T t) {
    { Access::cbor_tag(t) } -> std::convertible_to<std::uint64_t>;
};

template <typename T>
concept IsTagOnlyTuple = IsTuple<T> && std::tuple_size_v<std::remove_cvref_t<T>> == 1 &&
                         (is_static_tag_t<std::remove_cvref_t<std::tuple_element_t<0, std::remove_cvref_t<T>>>>::value ||
                          is_dynamic_tag_t<std::remove_cvref_t<std::tuple_element_t<0, std::remove_cvref_t<T>>>>);

template <typename T>
concept IsTaggedTuple = IsTuple<T> && std::tuple_size_v<std::remove_cvref_t<T>> >= 2 &&
                        (is_static_tag_t<std::remove_cvref_t<std::tuple_element_t<0, std::remove_cvref_t<T>>>>::value ||
                         is_dynamic_tag_t<std::remove_cvref_t<std::tuple_element_t<0, std::remove_cvref_t<T>>>>);

template <typename T>
concept IsUntaggedTuple = IsTuple<T> && !IsTaggedTuple<T> && !IsTagOnlyTuple<T> && !IsAnyHeader<T>;

namespace detail {

template <typename T> inline constexpr auto class_tag_source_count = HasTagMember<T> + HasTagFreeFunction<T> + HasTagNonConstructible<T>;

// Check for conflicting tags only when using class metadata. A codec may encode the entire item itself.
template <typename T> consteval void check_class_tag_sources() {
    static_assert(class_tag_source_count<std::remove_cvref_t<T>> <= 1,
                  "provide at most one cbor_tag source (a data member, an ADL function, or a cbor_tag<T>() specialization)");
}

} // namespace detail

/** A class with exactly one source of automatic CBOR tag metadata. */
template <typename T>
concept IsClassWithTagOverload = std::is_class_v<T> && detail::class_tag_source_count<std::remove_cv_t<T>> == 1;

template <typename T>
concept IsTag = HasDynamicTag<T> || HasStaticTag<T> || HasInlineTag<T> || IsTaggedTuple<T> || IsTagHeader<T> || IsClassWithTagOverload<T>;

template <typename T>
concept IsOptional = requires(T t) {
    typename T::value_type;
    t.has_value();
    t.value();
    { t.reset() } -> std::same_as<void>;
    T{};
};

template <typename T> struct is_variant : std::bool_constant<detail::VariantLike<std::remove_cvref_t<T>>> {};

template <typename T>
concept IsVariant = is_variant<std::remove_cvref_t<T>>::value;

/** Recursively unwraps `std::optional` and `bounded_size`, using the first alternative to represent a variant. */
template <typename T> struct unwrap_type {
    using type = T;
};

template <typename T> struct unwrap_type<std::optional<T>> {
    using type = typename unwrap_type<T>::type;
};

template <typename T>
    requires IsVariant<T>
struct unwrap_type<T> {
    using type = typename unwrap_type<detail::variant_alternative_t<0, T>>::type;
};

template <typename T, std::size_t Min, std::size_t Max> struct unwrap_type<bounded_size<T, Min, Max>> {
    using type = typename unwrap_type<std::remove_cvref_t<T>>::type;
};

template <typename T> using unwrap_type_t = typename unwrap_type<T>::type;

template <typename... T> constexpr bool contains_signed_integer = (... || IsSigned<unwrap_type_t<T>>);
template <typename... T> constexpr bool contains_unsigned       = (... || IsUnsigned<unwrap_type_t<T>>);
template <typename... T> constexpr bool contains_negative       = (... || IsNegative<unwrap_type_t<T>>);

namespace detail {

template <typename Variant, std::size_t... Is> consteval bool variant_contains_signed_integer_impl(std::index_sequence<Is...>) {
    return contains_signed_integer<variant_alternative_t<Is, Variant>...>;
}

template <typename Variant, std::size_t... Is> consteval bool variant_contains_unsigned_or_negative_impl(std::index_sequence<Is...>) {
    return contains_unsigned<variant_alternative_t<Is, Variant>...> || contains_negative<variant_alternative_t<Is, Variant>...>;
}

} // namespace detail

template <typename T> struct variant_contains_integer : std::false_type {};

template <typename T>
    requires IsVariant<T>
struct variant_contains_integer<T>
    : std::bool_constant<detail::variant_contains_signed_integer_impl<T>(std::make_index_sequence<detail::variant_size_v<T>>{})> {};

template <typename T> struct variant_contains_unsigned_or_negative : std::false_type {};

template <typename T>
    requires IsVariant<T>
struct variant_contains_unsigned_or_negative<T>
    : std::bool_constant<detail::variant_contains_unsigned_or_negative_impl<T>(std::make_index_sequence<detail::variant_size_v<T>>{})> {};

template <typename T>
concept IsVariantWithSignedInteger = IsVariant<T> && variant_contains_integer<T>::value;

template <typename T>
concept IsVariantWithUnsignedInteger = IsVariant<T> && variant_contains_unsigned_or_negative<T>::value;

template <typename T>
concept IsVariantWithOnlySignedInteger = IsVariantWithSignedInteger<T> && !IsVariantWithUnsignedInteger<T>;

template <typename T>
concept IsVariantWithOnlyUnsignedInteger = IsVariantWithUnsignedInteger<T> && !IsVariantWithSignedInteger<T>;

template <typename T>
concept IsVariantWithoutIntegers = !IsVariantWithSignedInteger<T> && !IsVariantWithUnsignedInteger<T>;

template <typename T>
concept IsStrictVariant = IsVariantWithOnlySignedInteger<T> || IsVariantWithOnlyUnsignedInteger<T> || IsVariantWithoutIntegers<T>;

template <typename T, typename C>
concept IsClassWithEncodingOverload = std::is_class_v<C> && (HasTranscodeMethod<T, C> || HasEncodeMethod<T, C> ||
                                                             HasTranscodeFreeFunction<T, C> || HasEncodeFreeFunction<T, C>);

template <typename T, typename C>
concept IsClassWithDecodingOverload = std::is_class_v<C> && (HasTranscodeMethod<T, C> || HasDecodeMethod<T, C> ||
                                                             HasTranscodeFreeFunction<T, C> || HasDecodeFreeFunction<T, C>);

template <typename T>
concept IsAggregate = std::is_aggregate_v<T> && !IsVariant<T> && !IsFixedArray<T> && !IsAnyHeader<T> && !IsIndefiniteBreak<T> &&
                      !IsString<T> && !IsNamedWrapper<T> && !IsAnyBoundedSizeWrapper<T>;

// Container and variant checks recurse through IsCborMajor.
template <typename T> struct AllTypesAreCborMajor;
template <typename T, bool Map = IsMap<T>> struct ContainsCborMajor;

template <typename T>
concept ContainsCborMajorConcept = ContainsCborMajor<T>::value;

template <typename T>
concept AllTypesAreCborMajorConcept = AllTypesAreCborMajor<T>::value;

/** Recognizes types that participate in CBOR major type dispatch, including nested containers and variants. */
template <typename T>
concept IsCborMajor =
    IsAnyHeader<T> || IsIndefiniteBreak<T> || IsUnsigned<T> || IsNegative<T> || IsSigned<T> || IsTextString<T> || IsBinaryString<T> ||
    (IsArray<T> && ContainsCborMajorConcept<T>) || (IsMap<T> && ContainsCborMajorConcept<T>) || IsTag<T> || IsSimple<T> ||
    (IsVariant<T> && AllTypesAreCborMajorConcept<T>) || (IsOptional<T> && ContainsCborMajorConcept<T>) || IsNamedMapWrapper<T> ||
    (IsAnyBoundedSizeWrapper<T> && ContainsCborMajorConcept<T>) || IsEnum<T> || (IsClassWithTagOverload<T>);

namespace detail {

template <typename Variant, std::size_t... Is> consteval bool all_variant_alternatives_are_cbor_major(std::index_sequence<Is...>) {
    return (IsCborMajor<variant_alternative_t<Is, Variant>> && ...);
}

} // namespace detail

template <typename T>
    requires IsVariant<T>
struct AllTypesAreCborMajor<T> {
    static constexpr bool value = detail::all_variant_alternatives_are_cbor_major<T>(std::make_index_sequence<detail::variant_size_v<T>>{});
};

template <typename T> struct ContainsCborMajor<T, false> {
    static constexpr bool value = [] {
        if constexpr (IsAnyHeader<T>) {
            return true;
        } else if constexpr (detail::HasValueType<T>) {
            return IsCborMajor<typename T::value_type>;
        } else {
            return false;
        }
    }();
};

template <typename T> struct ContainsCborMajor<T, true> {
    static constexpr bool value = [] {
        if constexpr (IsAnyHeader<T>) {
            return true;
        } else if constexpr (detail::HasMapTypes<T>) {
            return IsCborMajor<typename T::key_type> && IsCborMajor<typename T::mapped_type>;
        } else {
            return false;
        }
    }();
};

template <typename T>
    requires IsAnyBoundedSizeWrapper<T>
struct ContainsCborMajor<T, false> {
    using bounded_type          = std::remove_cvref_t<T>;
    using wrapped_type          = std::remove_cvref_t<typename bounded_type::value_type>;
    static constexpr bool value = IsCborMajor<wrapped_type>;
};

template <typename T>
    requires IsIndefiniteWrapper<T>
struct ContainsCborMajor<T, false> {
    static constexpr bool value = ContainsCborMajor<indefinite_value_t<T>>::value;
};

template <typename T>
    requires IsIndefiniteWrapper<T>
struct ContainsCborMajor<T, true> {
    static constexpr bool value = ContainsCborMajor<indefinite_value_t<T>, IsMap<indefinite_value_t<T>>>::value;
};

/** Holds a reference to a caller-owned buffer and a position. Its call operator performs no I/O. */
template <typename Buffer>
    requires CborInputBuffer<Buffer> && requires { typename std::remove_cvref_t<Buffer>::size_type; }
struct CborStream {
    Buffer                                         &buffer;
    typename std::remove_cvref_t<Buffer>::size_type head{};

    constexpr explicit CborStream(Buffer &buffer) : buffer(buffer) {}

    template <typename... Args> void operator()(const Args &...) {}
};

template <typename T, typename... Args>
concept IsBracesContructible = requires(Args... args) { T{args...}; };

// Aggregate arity probes use these conversions in unevaluated expressions.
struct any {
    template <class T>
        requires(is_optional_v<T> || std::default_initializable<T>)
    constexpr operator T() const {
        if constexpr (is_optional_v<T>) {
            return T{typename T::value_type{}};
        } else {
            return T{};
        }
    }

    template <class T>
        requires(!is_optional_v<T> && !std::default_initializable<T>)
    operator T() const;
};

struct any_ref {
    template <class T> operator T &() const;
};

/** A tag number fixed at compile time. Decoding checks the number and leaves the tagged value unread. */
template <std::uint64_t N> struct static_tag {
    static constexpr std::uint64_t cbor_tag = N;

    constexpr operator std::uint64_t() const { return cbor_tag; }

    template <std::uint64_t M> constexpr auto operator<=>(const static_tag<M> &) const {
        if constexpr (N < M) {
            return std::strong_ordering::less;
        } else if constexpr (N > M) {
            return std::strong_ordering::greater;
        } else {
            return std::strong_ordering::equal;
        }
    }
};

/** A tag number supplied at runtime. Decoding checks the supplied number. Use `as_tag_any` to read an unknown tag. */
template <IsUnsigned T> struct dynamic_tag {
    using value_type = T;
    value_type cbor_tag;

    constexpr operator value_type() const { return cbor_tag; }
};

template <typename T>
concept HasReserve = requires(T t) {
    { t.reserve(std::declval<typename T::size_type>()) };
};

template <typename T> struct always_false : std::false_type {};

namespace detail {

template <typename T> struct iterator_type {
    using type = std::ranges::iterator_t<const std::remove_cvref_t<T>>;
};

template <char... Chars> constexpr std::uint64_t parse_decimal() {
    std::uint64_t result = 0;
    ((result = result * 10 + (Chars - '0')), ...);
    return result;
}

template <char C> constexpr std::uint64_t hex_to_int() {
    if (C >= '0' && C <= '9')
        return C - '0';
    if (C >= 'a' && C <= 'f')
        return C - 'a' + 10;
    if (C >= 'A' && C <= 'F')
        return C - 'A' + 10;
    return 0; // Invalid hex character
}

template <char... Chars> constexpr std::uint64_t parse_hex() {
    std::uint64_t result = 0;
    ((result = (result << 4) | hex_to_int<Chars>()), ...);
    return result;
}

} // namespace detail

namespace literals {

/** Builds a static tag from decimal digits, e.g. `100_tag`. */
template <char... Chars> constexpr auto operator""_tag() { return static_tag<detail::parse_decimal<Chars...>()>{}; }

/** Builds a static tag from hexadecimal digits, e.g. `0xFF_hex_tag`. */
template <char... Chars> constexpr auto operator""_hex_tag() { return static_tag<detail::parse_hex<Chars...>()>{}; }

} // namespace literals

template <typename T, typename... Ts> static constexpr bool contains() { return (std::is_same_v<T, Ts> || ...); }

} // namespace cbor::tags
