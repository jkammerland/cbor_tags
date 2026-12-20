#pragma once

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace cbor::tags {
enum class status_code : std::uint8_t;
}

namespace cbor::tags::detail {

// A customization with a deduced return type can itself call another codec.
// Check its constraints with the complete original transcoder during probing.
template <typename Self, typename Codec> struct owner_probe_options {
    using is_options  = void;
    using return_type = typename Self::expected_type;
};

template <typename Self, typename Options> struct customization_target : std::type_identity<Self> {};
template <typename Self, typename Original, typename Codec>
struct customization_target<Self, owner_probe_options<Original, Codec>> : std::type_identity<Original> {};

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

// Exclude the codec registering a typed tag, including mixins derived from it.
template <typename T, typename Owner = void>
concept HasEncodedCborTagObserver = !std::derived_from<T, Owner> && requires(T &observer, std::uint64_t tag) {
    { observer.observe_encoded_cbor_tag(tag) } -> std::same_as<void>;
};

template <typename T, typename Iterator>
concept HasEncodedCborItemObserver = requires(T &observer, Iterator cursor, Iterator end) {
    { observer.observe_encoded_cbor_item(static_cast<Iterator &&>(cursor), static_cast<Iterator &&>(end)) } -> std::same_as<void>;
};

template <typename T, typename Owner = void>
concept HasDecodedCborTagObserver = !std::derived_from<T, Owner> && requires(T &observer, std::uint64_t tag) {
    { observer.observe_decoded_cbor_tag(tag) } -> std::same_as<status_code>;
};

// A graph codec can defer assigning an index until a first-byte codec
// has had a chance to register a typed entry for the same tag.
template <typename T>
concept DefersDecodedTag = HasDecodedCborTagObserver<T> && requires(T &observer, std::uint64_t tag, std::size_t end) {
    { observer.defer_decoded_cbor_tag(tag, end) } -> std::same_as<status_code>;
    { observer.finish_decoded_cbor_tag() } -> std::same_as<status_code>;
};

struct tag_observer_access {
    template <typename Decoder> static constexpr void record(Decoder &decoder) { ++decoder.observed_tags_; }

    // A codec that owns the registration still owes the other codecs a notification.
    template <typename Codec, typename Encoder> static void encoded(Encoder &encoder, std::uint64_t tag) {
        encoder.template notify_tag_observers<Codec>(tag);
    }

    template <typename Codec, typename Decoder> static status_code decoded(Decoder &decoder, std::uint64_t tag) {
        if (decoder.reread_tag_end_ == decoder.current_offset())
            return {};

        return decoder.template notify_tag_observer<Codec>(tag);
    }

    template <typename Decoder> static auto offset(const Decoder &decoder) noexcept { return decoder.current_offset(); }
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
