#pragma once

#include "cbor_tags/cbor_raw_views.h"
#include "cbor_tags/detail/cbor_item_shape.h"
#include "cbor_tags/detail/cbor_raw_view_encoder.h"

#include <concepts>
#include <ranges>
#include <type_traits>

namespace cbor::tags {

/**
 * Opts an ordinary customization into whole-call retries, including nested calls and external effects.
 * Use Codec = void for member and ADL hooks, or the concrete mixin specialization for a codec.
 * Only the cursor is restored between attempts. The caller must make side effects safe to repeat.
 */
template <typename T, typename Codec = void> struct resumable_retry_traits {
    static constexpr bool encode = false;
    static constexpr bool decode = false;
};

namespace detail {

// Both transcoders pass a named tag. Keep the conservative check
// for other callable observers alongside that exact call.
template <typename Codec>
concept RetryDecodeObserver =
    HasDecodedCborTagObserver<Codec> || requires(Codec &codec) { codec.observe_decoded_cbor_tag(std::uint64_t{}); };

template <typename Codec>
concept RetryEncodeObserver =
    HasEncodedCborTagObserver<Codec> || requires(Codec &codec) { codec.observe_encoded_cbor_tag(std::uint64_t{}); };

template <typename Traits>
concept HasEncodeRetryFlag = requires { Traits::encode; };

template <typename Traits>
concept HasDecodeRetryFlag = requires { Traits::decode; };

// An omitted flag defaults to false. Instantiate only the requested direction.
template <typename T, typename Codec, bool Encode> consteval bool resumable_retry_declared() {
    using traits = resumable_retry_traits<std::remove_cvref_t<T>, Codec>;

#if defined(__clang__)
    // Mention both flags to avoid Clang's unused-constant warning for local types.
    // GCC 12 may instantiate the unused direction when checking for a flag.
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
            return codec_payload_mixin_customization<Transcoder>::template accepts_codec<T, Context, Codec>();
        } else {
            return CanDecodeFrom<Codec, T, Context> ||
                   codec_payload_mixin_customization<Transcoder>::template codec_overload_selected<T, Context, Codec>();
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
    // Only the generic direct forwarder can require a conversion-only
    // header codec. Enums and tag wrappers already have core overloads.
    constexpr auto form = Context == payload_decode_context::direct || Context == payload_decode_context::temporary
                              ? payload_decode_context::const_header
                              : Context;
    return CanDecodeInContext<Transcoder, T, form> && !CanDecodeInContext<core, T, form>;
}

// Test the same argument categories without an implicit object.
template <typename Decoder, typename... Args>
concept CanStaticDecode = requires { Decoder::decode(std::declval<Args>()...); };

template <typename Decoder> struct static_decode_probe {
    template <typename... Args>
        requires CanStaticDecode<Decoder, Args &&...>
    status_code decode(Args &&...);
};

template <typename Transcoder, typename T, payload_decode_context Context, typename Codec>
concept OwnsDecodeCall =
    CanDecodeInContext<Transcoder, T, Context> && !CanDecodeInContext<decode_owner_probe<Transcoder, Codec>, T, Context> &&
    CanDecodeInContext<public_decode_probe<Transcoder, Codec>, T, Context>;

template <typename Transcoder, typename T, payload_decode_context Context, typename... Codecs>
consteval bool conversion_decode_retry_allowed() {
    // Only follow the built-in forwarder. A static one-argument overload
    // needs no implicit object and can bypass a different codec's header.
    constexpr auto form = [] {
        using argument = std::conditional_t<Context == payload_decode_context::temporary, T &&, T &>;
        if constexpr ((Context == payload_decode_context::direct || Context == payload_decode_context::temporary) &&
                      (ForwardsToHeader<payload_decoder_overload_probe<Transcoder, Codecs>, argument> && ...))
            return payload_decode_context::const_header;
        else
            return Context;
    }();

    // If the winner is static, require all viable candidates to opt in.
    constexpr bool identified =
        !CanDecodeInContext<static_decode_probe<Transcoder>, T, form> && (OwnsDecodeCall<Transcoder, T, form, Codecs> || ...);
    constexpr auto needs_declaration = []<typename Codec> {
        if constexpr (identified)
            return RetryDecodeObserver<Codec> || OwnsDecodeCall<Transcoder, T, form, Codec>;
        else
            return RetryDecodeObserver<Codec> || CanDecodeInContext<Codec, T, form>;
    };

    return (identified || (CanDecodeInContext<Codecs, T, form> || ...)) &&
           ((!needs_declaration.template operator()<Codecs>() || resumable_retry_declared<T, Codecs, false>()) && ...);
}

template <typename Transcoder, typename T, payload_decode_context Context, typename... Codecs>
consteval bool resumable_decode_retry_allowed() {
    if constexpr (sizeof...(Codecs) > 0 && !IsClassWithDecodingOverload<Transcoder, T> &&
                  resumable_decode_ends_in_codec<Transcoder, T, Context>())
        return conversion_decode_retry_allowed<Transcoder, T, Context, Codecs...>();

    constexpr bool allowed = (!IsClassWithDecodingOverload<Transcoder, T> || resumable_retry_declared<T, void, false>()) &&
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

template <typename Transcoder, typename T, typename... Codecs> consteval bool resumable_rvalue_encode_retry_allowed() {
    return ((!encoder_selects_codec<Transcoder, T &&, Codecs>() || resumable_retry_declared<T, Codecs, true>()) && ...);
}

// In unevaluated calls, prefer these constrained signatures over the matching
// raw overloads. A better match, such as a byte string or header, still wins.
template <typename Encoder> struct raw_view_overload_probe : Encoder {
    using Encoder::encode;
    template <EncodedByteViewRange R> basic_encoded_item_view<R>  encode(const basic_encoded_item_view<R> &);
    template <EncodedByteViewRange R> basic_encoded_array_view<R> encode(const basic_encoded_array_view<R> &);
    template <EncodedByteViewRange R> basic_encoded_map_view<R>   encode(const basic_encoded_map_view<R> &);
};

template <typename Encoder, typename Argument>
using raw_view_result_t = decltype(std::declval<raw_view_overload_probe<Encoder> &>().encode(std::declval<Argument>()));

template <typename Encoder, typename Argument> struct forwarded_item : std::type_identity<std::remove_cvref_t<Argument>> {};

template <typename Encoder, typename Argument>
    requires(!IsEncodedItemView<Argument> && CanEncodeArgument<cbor_raw_view_encoder<Encoder>, Argument> &&
             IsEncodedItemView<raw_view_result_t<Encoder, Argument>>)
struct forwarded_item<Encoder, Argument> : std::type_identity<raw_view_result_t<Encoder, Argument>> {};

template <typename Encoder, typename Argument> using forwarded_item_t = typename forwarded_item<Encoder, Argument>::type;

template <typename Transcoder, typename Argument, typename Codec> consteval bool resumable_codec_encode_retry_allowed() {
    using item = forwarded_item_t<Transcoder, Argument>;
    return (!encoder_selects_codec<Transcoder, Argument, Codec>() && !RetryEncodeObserver<Codec> && !ObservesEncodedItem<Codec, item>) ||
           resumable_retry_declared<Argument, Codec, true>();
}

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
    template <typename Argument> static consteval bool written_without_codecs() {
        using core = typename encoder_without_codecs<Transcoder>::type;
        return CanEncodeArgument<core, Argument>;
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
        if constexpr (group_has_array_header(std::tuple_size_v<Tuple>)) {
            if constexpr (!resumable_rvalue_encode_retry_allowed<Transcoder, as_array, Codecs...>())
                return false;
        }

        return fields<Tuple, Parents...>();
    }

    template <typename Range, bool Map, typename... Parents> static consteval bool elements() {
        if constexpr (!std::ranges::forward_range<Range>) {
            return false;
        } else {
            using element = const std::remove_reference_t<std::ranges::range_reference_t<Range>> &;
            if constexpr (Map) {
                return allowed<std::remove_reference_t<decltype(pair_first(std::declval<element>()))>, false, Parents...>() &&
                       allowed<std::remove_reference_t<decltype(pair_second(std::declval<element>()))>, false, Parents...>();
            } else {
                return allowed<std::remove_reference_t<element>, false, Parents...>();
            }
        }
    }

    template <typename T, bool CoreOnly = false, typename... Parents> static consteval bool allowed() {
        // retry(value) passes an lvalue. Only generated or forwarded temporaries carry T&&.
        using argument_type          = std::conditional_t<std::is_rvalue_reference_v<T>, T, T &>;
        using U                      = std::remove_cvref_t<T>;
        using visit                  = std::pair<T, std::bool_constant<CoreOnly>>;
        constexpr bool member_or_adl = IsClassWithEncodingOverload<Transcoder, std::remove_reference_t<T>>;
        constexpr bool custom        = !CoreOnly && (member_or_adl || (encoder_selects_codec<Transcoder, argument_type, Codecs>() || ...));

        // Distinct dispatch boundaries intentionally share the same retry verdict.
        // NOLINTNEXTLINE(bugprone-branch-clone)
        if constexpr ((std::same_as<visit, Parents> || ...)) {
            return true;
        } else if constexpr (!CoreOnly && ((!resumable_codec_encode_retry_allowed<Transcoder, argument_type, Codecs>() || ...) ||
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
        } else if constexpr (is_wrap_as_array<U>) {
            return fields<std::remove_cvref_t<decltype(std::declval<U>().values_)>, Parents..., visit>();
        } else if constexpr (IsNamedMapWrapper<U>) {
            return named_fields<named_map_value_t<U>, Parents..., visit>();
        } else if constexpr (IsArrayRangeWrapper<U> || IsMapRangeWrapper<U> || IsStringRangeWrapper<U>) {
            // Restarting the ordinary encoder rewinds only the output. Each
            // input range must support another traversal from its beginning.
            using range = explicit_range_reference_t<T &>;
            if constexpr (!std::ranges::forward_range<range>) {
                return false;
            } else if constexpr (IsStringRangeWrapper<U>) {
                return true;
            } else {
                using element = std::ranges::range_reference_t<range>;
                if constexpr (IsMapRangeWrapper<U>) {
                    return allowed<std::remove_reference_t<decltype(pair_first(std::declval<element &>()))>, false, Parents..., visit>() &&
                           allowed<std::remove_reference_t<decltype(pair_second(std::declval<element &>()))>, false, Parents..., visit>();
                } else if constexpr (CborRangeComponent<element>) {
                    return allowed<element &&, false, Parents..., visit>();
                } else {
                    return allowed<std::ranges::range_value_t<range> &&, false, Parents..., visit>();
                }
            }
        } else if constexpr (IsAnyHeader<U> || is_static_tag_t<U>::value || is_dynamic_tag_t<U>) {
            return true;
        } else if constexpr (IsEncodedItemView<forwarded_item_t<Transcoder, argument_type>>) {
            using item = forwarded_item_t<Transcoder, argument_type>;
            return std::ranges::forward_range<const typename item::range_type>;
        } else if constexpr (IsString<U>) {
            return std::ranges::forward_range<const U>;
        } else if constexpr (IsOptional<U>) {
            return allowed<const typename U::value_type, false, Parents..., visit>();
        } else if constexpr (IsVariant<U>) {
            return with_variant_alternatives<U>([]<typename... V>() { return (allowed<const V, false, Parents..., visit>() && ...); });
        } else if constexpr (IsArray<U> || IsMap<U>) {
            // Indefinite encoding iterates the borrowed container directly.
            using range = std::conditional_t<CoreOnly, T, const U>;
            return elements<range, IsMap<U>, Parents..., visit>();
        } else if constexpr (IsTaggedTuple<U>) {
            // Tagged tuples dispatch their first element through encode().
            using tag     = std::remove_reference_t<decltype(std::get<0>(std::declval<const U &>()))>;
            using payload = decltype(detail::tuple_tail(std::declval<const U &>()));
            return allowed<tag, false, Parents..., visit>() && group<payload, Parents..., visit>();
        } else if constexpr (IsUntaggedTuple<U>) {
            return group<U, Parents..., visit>();
        } else if constexpr (IsAggregate<U>) {
            // Aggregate tags go straight to encode_tag_argument(), outside codec dispatch.
            using tuple   = std::remove_cvref_t<decltype(to_tuple(std::declval<const U &>()))>;
            using payload = std::remove_cvref_t<decltype(detail::aggregate_payload<U>(std::declval<const tuple &>()))>;
            return group<payload, Parents..., visit>();
        } else if constexpr (CoreOnly) {
            return true;
        } else if constexpr (!SelectsStaticEncode<Transcoder, argument_type> &&
                             (OwnsEncodeCall<Transcoder, argument_type, Codecs> || ...)) {
            // A weaker conversion, even to a built-in type, cannot authorize the winner.
            return ((!OwnsEncodeCall<Transcoder, argument_type, Codecs> || resumable_retry_declared<T, Codecs, true>()) && ...);
        } else if constexpr (written_without_codecs<argument_type>() && !SelectsStaticEncode<Transcoder, argument_type>) {
            return true;
        } else {
            return (CanEncodeArgument<Codecs, argument_type> || ...) &&
                   ((!CanEncodeArgument<Codecs, argument_type> || resumable_retry_declared<T, Codecs, true>()) && ...);
        }
    }
};

template <typename Transcoder, typename T, typename... Codecs> consteval bool resumable_encode_retry_allowed() {
    return resumable_encode_retry<Transcoder, Codecs...>::template allowed<T>();
}

} // namespace detail
} // namespace cbor::tags
