#pragma once

#include "cbor_tags/detail/cbor_item_shape.h"

#include <concepts>
#include <type_traits>

namespace cbor::tags {

// A declaration covers the complete encode or decode call, including nested calls
// and external effects. Codec is void for member/ADL customizations; mixins use
// the Codec<Transcoder> specialization that performs the retried call.
template <typename T, typename Codec = void> struct resumable_retry_traits {
    static constexpr bool encode = false;
    static constexpr bool decode = false;
};

namespace detail {

template <typename Codec, typename T>
concept RetryDecodeRvalue = requires(Codec &codec, T &value) { codec.decode(std::move(value)); };
template <typename Codec, typename T>
concept RetryDecodeDirect = requires(Codec &codec, T &value) { codec.decode(value); };
template <typename Codec, typename T>
concept RetryDecodeHeader = requires(Codec &codec, T &value) { codec.decode(value, major_type{}, std::byte{}); };
template <typename Codec, typename T>
concept RetryDecodeTag = requires(Codec &codec, T &value) { codec.decode(value, std::uint64_t{}); };
template <typename Codec, typename T>
concept RetryEncodeRvalue = requires(Codec &codec, T &value) { codec.encode(std::move(value)); };
template <typename Codec, typename T>
concept RetryEncodeDirect = requires(Codec &codec, T &value) { codec.encode(value); };

template <typename Codec>
concept RetryDecodeObserver = requires(Codec &codec) { codec.observe_decoded_cbor_tag(std::uint64_t{}); };
template <typename Codec>
concept RetryEncodeObserver = requires(Codec &codec) { codec.observe_encoded_cbor_tag(std::uint64_t{}); };

template <typename Traits>
concept HasEncodeRetryFlag = requires { Traits::encode; };
template <typename Traits>
concept HasDecodeRetryFlag = requires { Traits::decode; };

// What a declaration says for one direction, a flag it leaves out is false.
// Only the flag that was asked for gets looked at.
template <typename T, typename Codec, bool Encode> consteval bool resumable_retry_declared() {
    using traits = resumable_retry_traits<std::remove_cvref_t<T>, Codec>;

#if defined(__clang__)
    // A declaration for a file-local type that only ever goes one way makes
    // Clang warn about the flag nobody named, so name both here. Not for the
    // others: naming a flag can be enough to have it worked out, GCC 12 does
    // that, and the flag for the other way may not have an answer
    [[maybe_unused]] constexpr bool named = HasEncodeRetryFlag<traits> || HasDecodeRetryFlag<traits>;
#endif

    if constexpr (Encode) {
        if constexpr (HasEncodeRetryFlag<traits>)
            return static_cast<bool>(traits::encode);
    } else {
        if constexpr (HasDecodeRetryFlag<traits>)
            return static_cast<bool>(traits::decode);
    }

    return false;
}

// Probe each installed mixin separately. A value's declaration must never
// authorize an unrelated codec override, including overrides of built-in types.
template <typename Transcoder, typename T, typename Codec, payload_decode_context Context>
consteval bool resumable_codec_decode_retry_allowed() {
    constexpr bool custom = [] {
        if constexpr (std::is_base_of_v<codec::decoder_base<Transcoder>, Codec>) {
            return codec_payload_mixin_customization<Transcoder>::template accepts_codec<T, Context, Codec>() ||
                   (Context == payload_decode_context::direct && RetryDecodeRvalue<Codec, T>);
        } else if constexpr (Context == payload_decode_context::tag) {
            return RetryDecodeTag<Codec, T>;
        } else if constexpr (Context == payload_decode_context::header) {
            return RetryDecodeHeader<Codec, T>;
        } else {
            return RetryDecodeDirect<Codec, T> || RetryDecodeHeader<Codec, T>;
        }
    }();
    return (!custom && !RetryDecodeObserver<Codec>) || resumable_retry_declared<T, Codec, false>();
}

// The decoder a resumable one is made of, without the installed codecs
template <typename Transcoder> struct decoder_without_codecs;
template <typename Buffer, typename Options, template <typename> typename... Mixins>
struct decoder_without_codecs<decoder<Buffer, Options, Mixins...>> {
    using type = decoder<Buffer, Options, cbor_header_decoder, cbor_indefinite_decoder>;
};

// A codec can accept a value through a conversion even when the exact-form
// probe reports a core overload.
template <typename Transcoder, typename T, payload_decode_context Context> consteval bool resumable_decode_ends_in_codec() {
    using core = typename decoder_without_codecs<Transcoder>::type;
    if constexpr (Context == payload_decode_context::tag) {
        return RetryDecodeTag<Transcoder, T> && !RetryDecodeTag<core, T>;
    } else {
        return RetryDecodeHeader<Transcoder, T> && !RetryDecodeHeader<core, T>;
    }
}

template <typename Codec, typename T, payload_decode_context Context>
concept RetryDecodeCandidate = (Context == payload_decode_context::tag && RetryDecodeTag<Codec, T>) ||
                               (Context != payload_decode_context::tag && RetryDecodeHeader<Codec, T>) ||
                               (Context == payload_decode_context::direct && (RetryDecodeDirect<Codec, T> || RetryDecodeRvalue<Codec, T>));

template <typename Transcoder, typename T, payload_decode_context Context, typename... Codecs>
consteval bool resumable_decode_retry_allowed() {
    constexpr bool declared_where_needed = [] {
        if constexpr (sizeof...(Codecs) == 0 || IsClassWithDecodingOverload<Transcoder, T>)
            return true;
        else
            // A tag observer can opt in for every type without decoding any of them.
            return !resumable_decode_ends_in_codec<Transcoder, T, Context>() ||
                   ((RetryDecodeCandidate<Codecs, T, Context> && resumable_retry_declared<T, Codecs, false>()) || ...);
    }();
    constexpr bool allowed = declared_where_needed &&
                             (!IsClassWithDecodingOverload<Transcoder, T> || resumable_retry_declared<T, void, false>()) &&
                             (resumable_codec_decode_retry_allowed<Transcoder, T, Codecs, Context>() && ...);
    if constexpr (IsEnum<T>) {
        using customization = codec_payload_mixin_customization<Transcoder>;
        if constexpr (!IsClassWithDecodingOverload<Transcoder, T> && !customization::template starts_on_first_byte<T>()) {
            // Built-in enum decoding calls the underlying integer's codec.
            // A whole-enum override instead owns its complete retry contract.
            using underlying    = std::underlying_type_t<T>;
            constexpr auto form = customization::template wants_first_byte<underlying, payload_decode_context::header>()
                                      ? payload_decode_context::direct
                                      : payload_decode_context::header;
            return allowed && ((!customization::template codec_overload_selected<underlying, form, Codecs>() ||
                                resumable_retry_declared<underlying, Codecs, false>()) &&
                               ...);
        }
    }
    return allowed;
}

// Derived codecs provide the encode name even if the core overload wins.
// Check plain mixins first so the probe can safely import that name.
template <typename Transcoder, typename T, typename Codec>
concept CanProbeRvalueEncoder = std::is_base_of_v<codec::encoder_base<Transcoder>, Codec> || RetryEncodeRvalue<Codec, T>;

template <typename Transcoder, typename T, typename Codec> consteval bool resumable_codec_encodes_rvalue() {
    if constexpr (!CanProbeRvalueEncoder<Transcoder, T, Codec>) {
        return false;
    } else {
        // A core overload can beat a conversion into a plain mixin's parameter.
        using probe = payload_encoder_overload_probe<Transcoder, Codec>;
        if constexpr (RetryEncodeRvalue<probe, T>)
            return !std::same_as<decltype(std::declval<probe &>().encode(std::declval<T &&>())), core_payload_overload>;
        else
            return false;
    }
}

template <typename Transcoder, typename T, typename... Codecs> consteval bool resumable_rvalue_encode_retry_allowed() {
    return ((!resumable_codec_encodes_rvalue<Transcoder, T, Codecs>() || resumable_retry_declared<T, Codecs, true>()) && ...);
}

// retry(value) passes an lvalue. Only built-in calls that generate or forward
// temporaries use T&&. A viable but unselected overload cannot own the call.
template <typename Codec, typename T>
concept RetryEncodeArgument = (std::is_rvalue_reference_v<T> && RetryEncodeRvalue<Codec, std::remove_reference_t<T>>) ||
                              (!std::is_rvalue_reference_v<T> && RetryEncodeDirect<Codec, T>);

template <typename Transcoder, typename T, typename Codec> consteval bool resumable_codec_encode_customized() {
    if constexpr (std::is_rvalue_reference_v<T>)
        return resumable_codec_encodes_rvalue<Transcoder, std::remove_reference_t<T>, Codec>();
    else if constexpr (std::is_base_of_v<codec::encoder_base<Transcoder>, Codec> || RetryEncodeDirect<Codec, T>)
        return codec_payload_mixin_customization<Transcoder>::template codec_overload_selected<T &, Codec>();
    else
        return false;
}

template <typename Transcoder, typename T, typename Codec> consteval bool resumable_codec_encode_retry_allowed() {
    return (!resumable_codec_encode_customized<Transcoder, T, Codec>() && !RetryEncodeObserver<Codec>) ||
           resumable_retry_declared<T, Codec, true>();
}

template <typename T> inline constexpr bool    resumable_retry_wrap_array                      = false;
template <typename... T> inline constexpr bool resumable_retry_wrap_array<wrap_as_array<T...>> = true;

// The encoder a resumable one is made of, without the installed codecs
template <typename Transcoder> struct encoder_without_codecs;
template <typename Buffer, typename Options, template <typename> typename... Mixins>
struct encoder_without_codecs<encoder<Buffer, Options, Mixins...>> {
    using type = encoder<Buffer, Options, cbor_header_encoder, cbor_indefinite_encoder, cbor_optional_encoder, cbor_variant_encoder>;
};

// Built-in delegation does not establish a customization's whole-call contract.
// Follow its children until a declared customization takes ownership. Remember
// visited types so recursive application schemas remain finite at compile time.
template <typename Transcoder, typename... Codecs> struct resumable_encode_retry {
    // Whether the encoder writes the type by itself. When it does not, the call
    // that compiles ends in an installed codec: one that takes a base class of
    // the type, or something the type converts to
    template <typename U> static consteval bool written_without_codecs() {
        using core = typename encoder_without_codecs<Transcoder>::type;
        return requires(core &encoder, const U &value) { encoder.encode(value); };
    }

    template <typename Object, typename... Parents> static consteval bool named_fields() {
        using tuple = std::remove_cvref_t<decltype(to_tuple(std::declval<const Object &>()))>;
        return []<std::size_t... I>(std::index_sequence<I...>) {
            return (named_field<std::remove_cvref_t<std::tuple_element_t<I, tuple>>, Parents...>() && ...);
        }(std::make_index_sequence<std::tuple_size_v<tuple>>{});
    }

    template <typename Field, typename... Parents> static consteval bool named_field() {
        if constexpr (IsNamedGroupWrapper<Field>)
            return named_fields<named_group_value_t<Field>, Parents...>();
        else if constexpr (IsNamedExtensionWrapper<Field>)
            return elements<const named_extension_value_t<Field>, true, Parents...>();
        else if constexpr (IsOptional<Field>)
            return allowed<std::string_view &&, false, Parents...>() && allowed<const typename Field::value_type, false, Parents...>();
        else
            return allowed<std::string_view &&, false, Parents...>() && allowed<const Field, false, Parents...>();
    }

    template <typename Tuple, typename... Parents> static consteval bool fields() {
        return []<std::size_t... I>(std::index_sequence<I...>) {
            return (allowed<const std::remove_reference_t<std::tuple_element_t<I, Tuple>>, false, Parents...>() && ...);
        }(std::make_index_sequence<std::tuple_size_v<Tuple>>{});
    }

    // A wrapped multi-field group delegates its header to encode(as_array{...}).
    // Only the payload fields count towards that header.
    template <typename Tuple, typename... Parents> static consteval bool group() {
        if constexpr (Transcoder::options::wrap_groups && std::tuple_size_v<Tuple> > 1) {
            if constexpr (!resumable_rvalue_encode_retry_allowed<Transcoder, as_array, Codecs...>())
                return false;
        }
        return fields<Tuple, Parents...>();
    }

    template <typename Range, bool Map, typename... Parents> static consteval bool elements() {
        using element = const std::remove_reference_t<std::ranges::range_reference_t<Range>> &;
        if constexpr (Map) {
            return allowed<std::remove_reference_t<decltype(pair_first(std::declval<element>()))>, false, Parents...>() &&
                   allowed<std::remove_reference_t<decltype(pair_second(std::declval<element>()))>, false, Parents...>();
        } else {
            return allowed<std::remove_reference_t<element>, false, Parents...>();
        }
    }

    template <typename T, bool CoreOnly = false, typename... Parents> static consteval bool allowed() {
        using U                      = std::remove_cvref_t<T>;
        using visit                  = std::pair<T, std::bool_constant<CoreOnly>>;
        constexpr bool member_or_adl = IsClassWithEncodingOverload<Transcoder, std::remove_reference_t<T>>;
        constexpr bool custom        = !CoreOnly && (member_or_adl || (resumable_codec_encode_customized<Transcoder, T, Codecs>() || ...));
        // Distinct dispatch boundaries intentionally share the same retry verdict.
        // NOLINTNEXTLINE(bugprone-branch-clone)
        if constexpr ((std::same_as<visit, Parents> || ...)) {
            return true;
        } else if constexpr (!CoreOnly && ((!resumable_codec_encode_retry_allowed<Transcoder, T, Codecs>() || ...) ||
                                           (member_or_adl && !resumable_retry_declared<T, void, true>()))) {
            return false;
        } else if constexpr (custom) {
            // Its declaration includes every call made by the customization.
            return true;
        } else if constexpr (IsEnum<U>) {
            return allowed<std::underlying_type_t<U> &&, false, Parents..., visit>();
        } else if constexpr (std::same_as<U, integer>) {
            return allowed<positive, false, Parents..., visit>() && allowed<negative &&, false, Parents..., visit>();
        } else if constexpr (IsAnyBoundedSizeWrapper<U>) {
            // encode_bounded_size binds a const reference even for borrowed storage.
            // Only explicit range adapters forward the wrapped lvalue directly.
            using wrapped  = std::remove_reference_t<decltype(std::declval<T &>().value())>;
            using argument = std::conditional_t<ExplicitRangeWrapperReference<wrapped>, wrapped, const wrapped>;
            return allowed<argument, false, Parents..., visit>();
        } else if constexpr (IsIndefiniteWrapper<U>) {
            // Indefinite containers iterate directly; strings dispatch the wrapped value.
            using wrapped = std::remove_reference_t<decltype(std::declval<U &>().value_)>;
            return allowed<wrapped, !IsString<wrapped>, Parents..., visit>();
        } else if constexpr (resumable_retry_wrap_array<U>) {
            return fields<std::remove_cvref_t<decltype(std::declval<U>().values_)>, Parents..., visit>();
        } else if constexpr (IsNamedMapWrapper<U>) {
            return named_fields<named_map_value_t<U>, Parents..., visit>();
        } else if constexpr (IsArrayRangeWrapper<U> || IsMapRangeWrapper<U>) {
            using range   = decltype((std::declval<T &>().range_));
            using element = std::ranges::range_reference_t<range>;
            if constexpr (IsMapRangeWrapper<U>) {
                return allowed<std::remove_reference_t<decltype(pair_first(std::declval<element &>()))>, false, Parents..., visit>() &&
                       allowed<std::remove_reference_t<decltype(pair_second(std::declval<element &>()))>, false, Parents..., visit>();
            } else if constexpr (CborRangeComponent<element>) {
                return allowed<element &&, false, Parents..., visit>();
            } else {
                return allowed<std::ranges::range_value_t<range> &&, false, Parents..., visit>();
            }
        } else if constexpr (IsString<U> || IsStringRangeWrapper<U> || IsEncodedItemView<U> || IsAnyHeader<U> ||
                             is_static_tag_t<U>::value || is_dynamic_tag_t<U>) {
            // Payload bytes and headers are written without child codec dispatch.
            return true;
        } else if constexpr (IsOptional<U>) {
            return allowed<const typename U::value_type, false, Parents..., visit>();
        } else if constexpr (IsVariant<U>) {
            return with_variant_alternatives<U>([]<typename... V>() { return (allowed<const V, false, Parents..., visit>() && ...); });
        } else if constexpr (IsArray<U> || IsMap<U>) {
            return elements<const U, IsMap<U>, Parents..., visit>();
        } else if constexpr (IsTaggedTuple<U>) {
            // Tagged tuples dispatch their first element through encode().
            using tag     = std::remove_reference_t<decltype(std::get<0>(std::declval<const U &>()))>;
            using payload = decltype(tuple_tail(std::declval<const U &>()));
            return allowed<tag, false, Parents..., visit>() && group<payload, Parents..., visit>();
        } else if constexpr (IsUntaggedTuple<U>) {
            return group<U, Parents..., visit>();
        } else if constexpr (IsAggregate<U>) {
            // Aggregate tags go straight to encode_tag_argument(), outside codec dispatch.
            using tuple = std::remove_cvref_t<decltype(to_tuple(std::declval<const U &>()))>;
            if constexpr (IsTag<U> && !HasInlineTag<U>)
                return group<decltype(tuple_tail(std::declval<const tuple &>())), Parents..., visit>();
            else
                return group<tuple, Parents..., visit>();
        } else if constexpr (CoreOnly || written_without_codecs<U>()) {
            return true;
        } else {
            // Match the declaration to a codec that can receive the value.
            return ((RetryEncodeArgument<Codecs, T> && resumable_retry_declared<T, Codecs, true>()) || ...);
        }
    }
};

template <typename Transcoder, typename T, typename... Codecs> consteval bool resumable_encode_retry_allowed() {
    return resumable_encode_retry<Transcoder, Codecs...>::template allowed<T>();
}

} // namespace detail
} // namespace cbor::tags
