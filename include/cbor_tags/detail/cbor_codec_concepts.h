#pragma once

#include <concepts>
#include <cstdint>
#include <type_traits>

namespace cbor::tags {
enum class status_code : std::uint8_t;
}

namespace cbor::tags::detail {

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

struct FalseType {};

// Clang 22/23 can assert when normalizing a concept-id that contains the codec's template-template pack.
// Double negation makes that use one atomic constraint.
#if defined(__clang__) && !defined(__apple_build_version__) && (__clang_major__ == 22 || __clang_major__ == 23)
#define CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(...) (!!(__VA_ARGS__))
#else
#define CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(...) (__VA_ARGS__)
#endif

} // namespace cbor::tags::detail
