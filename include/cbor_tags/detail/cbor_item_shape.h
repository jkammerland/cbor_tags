#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_ranges.h"
#include "cbor_tags/cbor_reflection.h"
#include "cbor_tags/detail/cbor_codec_fwd.h"
#include "cbor_tags/detail/cbor_payload_overload.h"
#include "cbor_tags/detail/cbor_variant_traits.h"

#include <cstddef>
#include <ranges>
#include <tuple>
#include <type_traits>
#include <utility>

namespace cbor::tags::detail {

enum class payload_decode_context { direct, temporary, header, const_header, tag, indefinite, forwarded_range };
template <payload_decode_context Context> using payload_context = std::integral_constant<payload_decode_context, Context>;
template <typename T, payload_decode_context Context, bool CoreOnly> struct payload_visit {};
template <typename Self> inline constexpr bool payload_is_decoder = requires { typename Self::input_buffer_type; };

template <typename Self> struct codec_payload_mixin_customization;

// Keep the exact argument type, including cv-qualification and reference category.
// A viable conversion alone does not mean a mixin wins against the core overload.
template <typename Encoder, typename Argument>
concept CanEncodeArgument = requires(Encoder &encoder) { encoder.encode(std::declval<Argument>()); };

template <typename Encoder, typename Argument, typename Codec>
concept OwnsEncodeCall = CanEncodeArgument<Encoder, Argument> && !CanEncodeArgument<encode_owner_probe<Encoder, Codec>, Argument> &&
                         CanEncodeArgument<public_encode_probe<Encoder, Codec>, Argument>;

// A static winner needs no implicit object, even if a core conversion is viable.
template <typename Encoder, typename Argument>
concept SelectsStaticEncode = requires { Encoder::encode(std::declval<Argument>()); };

// A codec base supplies the encode name without instantiating an unused deduced
// return type. Plain mixins must have a viable encode before the probe imports it.
// Keep the full encoder check for lvalues. Temporaries only need the isolated probe.
template <typename Self, typename Argument, typename Codec>
concept CanProbeEncoder = (std::is_base_of_v<codec::encoder_base<Self>, Codec> || CanEncodeArgument<Codec, Argument>) &&
                          (std::is_rvalue_reference_v<Argument> || CanEncodeArgument<Self, Argument>);

template <typename Self, typename Argument, typename Codec> consteval bool encoder_selects_codec() {
    if constexpr (CanProbeEncoder<Self, Argument, Codec>) {
        using probe = payload_encoder_overload_probe<Self, Codec>;
        if constexpr (CanEncodeArgument<probe, Argument>)
            return !std::same_as<decltype(std::declval<probe &>().encode(std::declval<Argument>())), core_payload_overload>;
    }

    return false;
}

template <typename Buffer, IsOptions Options, template <typename> typename... Codecs>
struct codec_payload_mixin_customization<encoder<Buffer, Options, Codecs...>> {
    using self_type = encoder<Buffer, Options, Codecs...>;

    template <typename Argument, typename Codec> static consteval bool accepts_argument() {
        if constexpr (!std::is_base_of_v<codec::encoder_base<self_type>, Codec>) {
            return false;
        } else {
            return encoder_selects_codec<self_type, Argument, Codec>();
        }
    }

    template <typename T> static consteval bool accepts() {
        if constexpr (std::is_void_v<T>)
            return false;
        else
            return (accepts_argument<const T &, Codecs<self_type>>() || ...);
    }

    // Only the winning application overload owns an item's representation.
    // Probe the full overload set so a generic mixin cannot hide a more
    // specific built-in wrapper that still needs its children checked.
    template <typename Argument> static consteval bool selects_argument() {
        if constexpr (SelectsStaticEncode<self_type, Argument>)
            return true;
        else if constexpr (!CanEncodeArgument<self_type, Argument>)
            return false;
        else {
            constexpr auto selected = []<typename Codec> {
                if constexpr (std::same_as<Codec, cbor_header_encoder<self_type>> ||
                              std::same_as<Codec, cbor_indefinite_encoder<self_type>> ||
                              std::same_as<Codec, cbor_optional_encoder<self_type>> || std::same_as<Codec, cbor_variant_encoder<self_type>>)
                    return false;
                else
                    return OwnsEncodeCall<self_type, Argument, Codec>;
            };
            return (selected.template operator()<Codecs<self_type>>() || ...);
        }
    }
};

template <typename Self, typename Argument>
concept EncoderArgumentOverride =
    !std::is_void_v<Self> && !payload_is_decoder<Self> && codec_payload_mixin_customization<Self>::template selects_argument<Argument>();

// A pointer or field binding can expose a mutable object through a const wrapper.
// Ordinary reflected members are encoded by const reference.
template <typename Self, typename Argument>
concept BoundEncoderOverride = std::is_lvalue_reference_v<Argument> && EncoderArgumentOverride<Self, Argument>;

// These probes check whether a call is well formed. Ordinary overload selection
// also considers the competing core decoder overloads.
template <typename Codec, typename T>
concept CanDecodeRvalue = requires(Codec &codec, T &value) { codec.decode(std::move(value)); };
template <typename Codec, typename T>
concept CanDecodeDirect = requires(Codec &codec, T &value) { codec.decode(value); };
template <typename Codec, typename T, typename Major = major_type, typename Info = std::byte>
concept CanDecodeHeader = requires(Codec &codec, T &value, Major major, Info info) { codec.decode(value, major, info); };
template <typename Codec, typename T>
concept CanDecodeTag = requires(Codec &codec, T &value, std::uint64_t tag) { codec.decode(value, tag); };

template <typename Codec, typename T, payload_decode_context Context>
concept CanDecodeInContext =
    (Context == payload_decode_context::tag && CanDecodeTag<Codec, T>) ||
    (Context == payload_decode_context::header && CanDecodeHeader<Codec, T>) ||
    (Context == payload_decode_context::const_header && CanDecodeHeader<Codec, T, const major_type, const std::byte>) ||
    (Context == payload_decode_context::direct && CanDecodeDirect<Codec, T>) ||
    (Context == payload_decode_context::temporary && CanDecodeRvalue<Codec, T>);

// A one-argument decode can forward the named destination to the header overload.
template <typename Codec, typename T, payload_decode_context Context>
concept CanDecodeFrom =
    CanDecodeInContext<Codec, T, Context> || ((Context == payload_decode_context::direct || Context == payload_decode_context::temporary) &&
                                              CanDecodeHeader<Codec, T, const major_type, const std::byte>);

template <typename Self, typename Probe, typename Argument>
concept DirectPayloadDecoder = requires(Self &self, Probe &codec) {
    { self.decode(std::declval<Argument>()) } -> std::same_as<status_code>;
    { codec.decode(std::declval<Argument>()) } -> std::same_as<status_code>;
};

// A direct decode forwards the const pair returned by read_initial_byte.
// Paths that have already read the header can pass mutable local copies.
template <typename Self, typename Probe, typename T, typename Major = major_type, typename Info = std::byte>
concept HeaderPayloadDecoder = requires(Self &self, Probe &probe, T &value, Major major, Info info) {
    { self.decode(value, major, info) } -> std::same_as<status_code>;
    { probe.decode(value, major, info) } -> std::same_as<status_code>;
};

template <typename Self, typename Probe, typename T>
concept TagPayloadDecoder = requires(Self &self, Probe &probe, T &value, std::uint64_t tag) {
    { self.decode(value, tag) } -> std::same_as<status_code>;
    { probe.decode(value, tag) } -> std::same_as<status_code>;
};

template <typename Probe, typename Argument>
concept ForwardsToHeader = requires(Probe &probe) {
    { probe.decode(std::declval<Argument>()) } -> std::derived_from<forwarding_payload_overload>;
};

template <typename Buffer, IsOptions Options, template <typename> typename... Codecs>
struct codec_payload_mixin_customization<decoder<Buffer, Options, Codecs...>> {
    using self_type = decoder<Buffer, Options, Codecs...>;

    // A mixin other than the two every decoder is made of. Without one there
    // is nothing that could ask for a value's first byte
    static constexpr bool has_codecs = (!is_core_decoder_mixin<Codecs> || ...);

    template <typename T, payload_decode_context Context, typename Codec> static consteval bool accepts_codec() {
        if constexpr (std::is_void_v<T> || !std::is_base_of_v<codec::decoder_base<self_type>, Codec>) {
            return false;
        } else {
            return codec_overload_selected<T, Context, Codec>();
        }
    }

    template <typename T, payload_decode_context Context, typename Codec, bool FollowHeader = true>
    static consteval bool codec_overload_selected() {
        if constexpr (std::same_as<Codec, cbor_header_decoder<self_type>> || std::same_as<Codec, cbor_indefinite_decoder<self_type>>) {
            return false;
        } else {
            using probe    = payload_decoder_overload_probe<self_type, Codec>;
            using argument = std::conditional_t<Context == payload_decode_context::temporary, T &&, T &>;

            if constexpr (Context == payload_decode_context::tag) {
                return TagPayloadDecoder<self_type, probe, T>;
            } else if constexpr (Context == payload_decode_context::header) {
                return HeaderPayloadDecoder<self_type, probe, T>;
            } else if constexpr (DirectPayloadDecoder<self_type, probe, argument>) {
                return true;
            } else if constexpr (FollowHeader && ForwardsToHeader<probe, argument>) {
                // Ask the selected forwarder which header arguments it passes.
                using result = decltype(std::declval<probe &>().decode(std::declval<argument>()));
                if constexpr (std::same_as<result, const_header_forwarder>)
                    return HeaderPayloadDecoder<self_type, probe, T, const major_type, const std::byte>;
                else
                    return HeaderPayloadDecoder<self_type, probe, T>;
            } else {
                // Reflected groups and raw views consume the first byte themselves.
                return false;
            }
        }
    }

    template <typename T, payload_decode_context Context> static consteval bool accepts() {
        return (accepts_codec<T, Context, Codecs<self_type>>() || ...);
    }

    // Structural traversal can bypass a plain mixin. Use the same overload
    // decision as ordinary dispatch, keeping unused decoder_base bodies lazy.
    template <typename T, payload_decode_context Context> static consteval bool selects_plain_codec() {
        constexpr auto selected = []<typename Codec> {
            if constexpr (std::is_base_of_v<codec::decoder_base<self_type>, Codec>)
                return false;
            else
                return codec_overload_selected<T, Context, Codec>();
        };
        return (selected.template operator()<Codecs<self_type>>() || ...);
    }

    template <typename T, payload_decode_context Context> static consteval bool selects_codec() {
        return accepts<T, Context>() || selects_plain_codec<T, Context>();
    }

    template <typename T> static consteval bool starts_on_first_byte() { return selects_codec<T, payload_decode_context::direct>(); }

    template <typename T> static consteval bool variant_codec_applies() {
        return starts_on_first_byte<T>() || selects_codec<T, payload_decode_context::header>() ||
               selects_codec<T, payload_decode_context::tag>();
    }

    // A tagged alternative can pass the tag through a std::optional unless
    // a codec needs the original header for the optional or its child.
    template <typename T> static consteval bool optional_uses_variant_tag() {
        if constexpr (is_optional_v<T>)
            return !variant_codec_applies<T>() && !variant_codec_applies<typename T::value_type>();
        else
            return false;
    }

    // A static tag has a built-in number overload. Only a one-argument codec
    // can override it, even when direct decoding would forward to a header codec.
    template <typename T> static consteval bool has_direct_overload() {
        return (codec_overload_selected<T, payload_decode_context::direct, Codecs<self_type>, false>() || ...);
    }

    template <typename T, payload_decode_context Read> static consteval bool wants_first_byte() {
        if constexpr (Read == payload_decode_context::tag && is_static_tag_t<T>::value)
            return has_direct_overload<T>() && !selects_codec<T, Read>();
        else if constexpr (starts_on_first_byte<T>())
            return !selects_codec<T, Read>();
        else
            return false;
    }
};

template <typename Self, typename T, typename... Parents, payload_decode_context Context = payload_decode_context::direct,
          bool CoreOnly = false>
consteval bool codec_payload_encodes_one_item(payload_context<Context> = {}, std::bool_constant<CoreOnly> = {});

template <typename Self, typename T, payload_decode_context Context> consteval bool codec_payload_has_customization() {
    if constexpr (payload_is_decoder<Self>) {
        return IsClassWithDecodingOverload<Self, T> || codec_payload_mixin_customization<Self>::template accepts<T, Context>();
    } else {
        return IsClassWithEncodingOverload<Self, T> || codec_payload_mixin_customization<Self>::template accepts<T>();
    }
}

// After a header or tag, item dispatch can return to a codec's first byte.
// Keep this separate from the exact-form probes used to select an overload.
template <typename Self, typename T, payload_decode_context Context> consteval bool codec_payload_has_item_customization() {
    using dispatch = codec_payload_mixin_customization<Self>;
    if constexpr (std::is_void_v<T>) {
        return false;
    } else if constexpr (payload_is_decoder<Self>) {
        if constexpr (IsClassWithDecodingOverload<Self, T> || dispatch::template selects_codec<T, Context>())
            return true;
        else if constexpr (Context == payload_decode_context::header || Context == payload_decode_context::tag)
            return dispatch::template starts_on_first_byte<T>();
        else
            return false;
    } else {
        return IsClassWithEncodingOverload<Self, T> || dispatch::template selects_argument<const T &>();
    }
}

// This is a progress check, not the complete-item rule below. Only built-in
// direct group decoding can succeed without reading a header or any fields.
// Custom decoder bodies remain an application contract, not a structural proof.
template <typename> using no_decode_hook = std::false_type;
template <typename Self, typename T, template <typename> typename HasHook = no_decode_hook>
consteval bool builtin_decode_consumes_zero_bytes();

template <typename Self, typename Tuple, template <typename> typename HasHook> consteval bool builtin_group_decode_consumes_zero_bytes() {
    if constexpr (std::tuple_size_v<Tuple> == 1U) {
        return builtin_decode_consumes_zero_bytes<Self, std::tuple_element_t<0, Tuple>, HasHook>();
    } else {
        // Empty groups read nothing. Larger groups consume an array header.
        return std::tuple_size_v<Tuple> == 0U;
    }
}

template <typename Self, typename T, template <typename> typename HasHook> consteval bool builtin_decode_consumes_zero_bytes() {
    using type = std::remove_cvref_t<T>;
    // Resumable hooks can consume an item even when a nested field has no data members.
    if constexpr (HasHook<type>::value) {
        return false;
    } else {
        if constexpr (codec_payload_has_customization<Self, type, payload_decode_context::direct>() || IsTag<type>) {
            return false;
        } else if constexpr (IsAggregate<type>) {
            using tuple_type = std::remove_cvref_t<decltype(to_tuple(std::declval<type &>()))>;

            // The reflected tuple is only a field view; its own codec is not called.
            return builtin_group_decode_consumes_zero_bytes<Self, tuple_type, HasHook>();
        } else if constexpr (IsUntaggedTuple<type>) {
            return builtin_group_decode_consumes_zero_bytes<Self, type, HasHook>();
        }

        // Other built-in entry points read an initial byte.
        // Nested ranges enforce their own count policy when instantiated.
        return false;
    }
}

// Group encoders read const fields even when a reflected tuple holds references.
template <typename Tuple, std::size_t Index> using group_field_t = std::remove_cvref_t<std::tuple_element_t<Index, Tuple>>;

template <typename Self, typename Tuple, std::size_t Offset, typename... Parents,
          payload_decode_context Context = payload_decode_context::direct>
consteval bool codec_group_encodes_one_item(payload_context<Context> = {}) {
    constexpr auto size = std::tuple_size_v<Tuple>;
    if constexpr (size <= Offset) {
        return false;
    } else if constexpr (size - Offset == 1U && Context == payload_decode_context::header) {
        return codec_payload_encodes_one_item<Self, group_field_t<Tuple, Offset>, Parents...>(payload_context<Context>{});
    } else {
        return []<std::size_t... Is>(std::index_sequence<Is...>) {
            return (codec_payload_encodes_one_item<Self, group_field_t<Tuple, Offset + Is>, Parents...>() && ...);
        }(std::make_index_sequence<size - Offset>{});
    }
}

template <typename Self, typename T, bool Fixed, typename... Parents, payload_decode_context Context>
consteval bool codec_range_child_encodes_one_item(payload_context<Context>) {
    if constexpr (!payload_is_decoder<Self> || Fixed) {
        return codec_payload_encodes_one_item<Self, T, Parents...>();
    } else if constexpr (Context == payload_decode_context::indefinite) {
        return codec_payload_encodes_one_item<Self, T, Parents...>(payload_context<payload_decode_context::header>{});
    } else {
        // Ordinary dynamic ranges accept both definite and indefinite forms.
        return codec_payload_encodes_one_item<Self, T, Parents...>() &&
               codec_payload_encodes_one_item<Self, T, Parents...>(payload_context<payload_decode_context::header>{});
    }
}

// A resumable traversal may supply a complete item through a hook, even for
// a nested type with no fields. Keep that dispatch information during recursion.
template <template <typename> typename HasHook> struct payload_hooks {};
template <typename T, typename... Parents> inline constexpr bool payload_has_hook = false;
template <typename T, template <typename> typename HasHook, typename... Parents>
inline constexpr bool payload_has_hook<T, payload_hooks<HasHook>, Parents...> = HasHook<T>::value;

template <typename... Parents> inline constexpr bool resumable_payload = false;
template <template <typename> typename HasHook, typename... Parents>
inline constexpr bool resumable_payload<payload_hooks<HasHook>, Parents...> = true;

// A resumable array materializes proxies before suspension.
template <typename Range>
concept MaterializedArrayProxy =
    !std::same_as<std::remove_cvref_t<std::ranges::range_reference_t<Range>>, std::ranges::range_value_t<Range>> &&
    !CborRangeComponent<std::ranges::range_reference_t<Range>>;

template <typename Self, typename Argument, typename... Parents> consteval bool codec_range_argument_encodes_one_item() {
    // An ordinary overload may require a different sink. Probe it only
    // when there is no resumable hook for this argument.
    if constexpr (!payload_has_hook<Argument, Parents...>) {
        if constexpr (!EncoderArgumentOverride<Self, Argument>) {
            // The resumable encoder traverses the named argument directly, including
            // a mutable temporary materialized from an iterator proxy.
            constexpr auto context = !payload_is_decoder<Self> && resumable_payload<Parents...> ? payload_decode_context::forwarded_range
                                                                                                : payload_decode_context::direct;
            return codec_payload_encodes_one_item<Self, Argument, Parents...>(payload_context<context>{});
        }
    }
    return true;
}

template <typename Self, typename Wrapper, typename... Parents> consteval bool codec_explicit_range_encodes_items() {
    // Explicit bindings and forwarded range elements carry the actual reference.
    // Type-only children of groups, optionals and containers are read as const.
    using argument = std::conditional_t<std::is_reference_v<Wrapper>, Wrapper, const Wrapper &>;
    using range    = explicit_range_reference_t<argument &>;
    using element  = std::ranges::range_reference_t<range>;

    // The range encoder names each map entry before dispatching its two parts.
    // Arrays forward the element, materializing a value only for a proxy.
    if constexpr (IsMapRangeWrapper<Wrapper>) {
        return codec_range_argument_encodes_one_item<Self, decltype(pair_first(std::declval<element &>())), Parents...>() &&
               codec_range_argument_encodes_one_item<Self, decltype(pair_second(std::declval<element &>())), Parents...>();
    } else if constexpr (CborRangeComponent<element>) {
        return codec_range_argument_encodes_one_item<Self, element &&, Parents...>();
    } else {
        return codec_range_argument_encodes_one_item<Self, std::ranges::range_value_t<range> &&, Parents...>();
    }
}

template <typename Self, typename Object, typename... Parents> consteval bool codec_named_fields_encode_items() {
    using fields = std::remove_cvref_t<decltype(to_tuple(std::declval<Object &>()))>;

    // Groups and extensions contribute entries directly to the enclosing map.
    // Check each value with the codec selected for that value.
    constexpr auto check_field = []<typename Field>() {
        if constexpr (IsNamedGroupWrapper<Field>) {
            return codec_named_fields_encode_items<Self, named_group_value_t<Field>, Parents...>();
        } else if constexpr (IsNamedExtensionWrapper<Field>) {
            using extension = named_extension_value_t<Field>;
            return codec_payload_encodes_one_item<Self, typename extension::mapped_type, Parents...>();
        } else if constexpr (IsOptional<Field>) {
            // Presence is determined by the key. A present value reads its own header.
            return codec_payload_encodes_one_item<Self, typename Field::value_type, Parents...>();
        } else {
            return codec_payload_encodes_one_item<Self, Field, Parents...>();
        }
    };

    return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
        return (check_field.template operator()<std::remove_cvref_t<std::tuple_element_t<Is, fields>>>() && ...);
    }(std::make_index_sequence<std::tuple_size_v<fields>>{});
}

template <typename Self, typename Object, typename... Hooks> consteval void check_named_field_items() {
    static_assert(codec_named_fields_encode_items<Self, std::remove_cvref_t<Object>, Hooks...>(),
                  "as_named_map field values must encode exactly one CBOR item");
}

template <typename Self, typename T, typename... Parents, payload_decode_context Context, bool CoreOnly>
consteval bool codec_payload_encodes_one_item(payload_context<Context>, std::bool_constant<CoreOnly>) {
    using type                       = std::remove_cvref_t<T>;
    constexpr auto effective_context = payload_is_decoder<Self> ? Context : payload_decode_context::direct;
    using visit                      = payload_visit<type, effective_context, CoreOnly>;
    // Distinct type categories intentionally share the same complete-item verdict.
    // NOLINTNEXTLINE(bugprone-branch-clone)
    if constexpr ((std::is_same_v<visit, Parents> || ...)) {
        // Only a revisit through the same dispatch route is already checked.
        // Runtime recursion and resource policy remain caller-owned.
        return true;
    } else if constexpr (!CoreOnly && payload_has_hook<T, Parents...>) {
        return true;
    } else if constexpr (!CoreOnly && codec_payload_has_item_customization<Self, type, Context>()) {
        // Application customizations own the item selected on this route.
        return true;
    } else if constexpr (IsHeaderOrBreak<type>) {
        // Only the built-in representation is necessarily an incomplete item.
        return false;
    } else if constexpr (IsNamedMapWrapper<type>) {
        return codec_named_fields_encode_items<Self, named_map_value_t<type>, Parents..., visit>();
    } else if constexpr (is_wrap_as_array<type>) {
        // An explicit array supplies its own header, including for zero fields.
        using fields = std::remove_cvref_t<decltype(std::declval<type>().values_)>;
        return std::tuple_size_v<fields> == 0U || codec_group_encodes_one_item<Self, fields, 0, Parents..., visit>();
    } else if constexpr (IsOptional<type>) {
        return codec_payload_encodes_one_item<Self, typename type::value_type, Parents..., visit>(
            payload_context<payload_decode_context::header>{});
    } else if constexpr (IsBoundedSizeWrapper<type>) {
        if constexpr (type::max_size == 0U) {
            return true;
        } else {
            // Bounded decoding traverses the underlying range directly;
            // encoding delegates to its ordinary encode overload.
            return codec_payload_encodes_one_item<Self, typename type::value_type, Parents..., visit>(
                payload_context<payload_decode_context::direct>{}, std::bool_constant<payload_is_decoder<Self>>{});
        }
    } else if constexpr (IsDynamicBoundedSizeWrapper<type>) {
        return codec_payload_encodes_one_item<Self, decltype(std::declval<type &>().value()), Parents..., visit>(
            payload_context<payload_decode_context::direct>{}, std::bool_constant<payload_is_decoder<Self>>{});
    } else if constexpr (IsIndefiniteWrapper<type>) {
        // Indefinite arrays/maps traverse the borrowed range directly. Preserve
        // its cv-qualification because a view's const projection can differ.
        return codec_payload_encodes_one_item<Self, decltype(std::declval<type &>().value_), Parents..., visit>(
            payload_context<payload_decode_context::indefinite>{}, std::true_type{});
    } else if constexpr (IsVariant<type>) {
        return with_variant_alternatives<type>([]<typename... Ts>() {
            return (codec_payload_encodes_one_item<Self, Ts, Parents..., visit>(
                        payload_context < payload_is_decoder<Self> && IsTag<Ts> ? payload_decode_context::tag
                                                                                : payload_decode_context::header > {},
                        std::bool_constant < payload_is_decoder<Self> && IsVariant < Ts >> {}) &&
                    ...);
        });
    } else if constexpr (IsArrayRangeWrapper<type> || IsMapRangeWrapper<type>) {
        return codec_explicit_range_encodes_items<Self, T, Parents..., visit>();
    } else if constexpr (IsMap<type> && HasMapTypes<type>) {
        return codec_range_child_encodes_one_item<Self, typename type::key_type, false, Parents..., visit>(payload_context<Context>{}) &&
               codec_range_child_encodes_one_item<Self, typename type::mapped_type, false, Parents..., visit>(payload_context<Context>{});
    } else if constexpr (IsArray<type>) {
        // Fixed empty arrays/spans have no child items to validate.
        if constexpr (IsFixedArray<type>) {
            if constexpr (is_static_array<type>::value) {
                if constexpr (is_static_array<type>::extent == 0U) {
                    return true;
                }
            }
        }
        if constexpr (is_static_extent_span_v<type>) {
            if constexpr (type::extent == 0U) {
                return true;
            }
        }

        // Decoders construct a destination value. Encoders bind the dereferenced
        // iterator as const, even for views with no nested value_type.
        if constexpr (payload_is_decoder<Self> && HasValueType<type>) {
            return codec_range_child_encodes_one_item<Self, typename type::value_type, IsFixedArray<type>, Parents..., visit>(
                payload_context<Context>{});
        } else {
            constexpr bool use_const = Context != payload_decode_context::indefinite &&
                                       Context != payload_decode_context::forwarded_range && std::ranges::range<const type>;
            using range              = std::conditional_t<use_const, const type, std::remove_reference_t<T>>;

            if constexpr (!payload_is_decoder<Self> && resumable_payload<Parents...> && MaterializedArrayProxy<range>) {
                return codec_range_argument_encodes_one_item<Self, std::ranges::range_value_t<range> &&, Parents..., visit>();
            } else {
                using element = std::remove_reference_t<std::ranges::range_reference_t<range>>;
                return codec_range_child_encodes_one_item<Self, const element &, IsFixedArray<type>, Parents..., visit>(
                    payload_context<Context>{});
            }
        }
    } else if constexpr (IsAggregate<type>) {
        using tuple_type              = std::remove_cvref_t<decltype(to_tuple(std::declval<type &>()))>;
        constexpr auto offset         = aggregate_has_tag_field<type> ? 1U : 0U;
        constexpr auto fields_context = IsTag<type> ? payload_decode_context::direct : Context;
        return codec_group_encodes_one_item<Self, tuple_type, offset, Parents..., visit>(payload_context<fields_context>{});
    } else if constexpr (IsTaggedTuple<type> || IsTagOnlyTuple<type>) {
        return codec_group_encodes_one_item<Self, type, 1U, Parents..., visit>();
    } else if constexpr (IsUntaggedTuple<type>) {
        return codec_group_encodes_one_item<Self, type, 0U, Parents..., visit>(payload_context<Context>{});
    } else {
        // Scalar values and opt-in codec types supply their own complete item.
        // Nested expected and indirect values enforce this rule in their codec call.
        return true;
    }
}

// Preserve the lvalue of a stored tag. Metadata supplies a temporary wrapper
// so ordinary and resumable decoders use the same expected tag and dispatch.
template <typename Self, typename... Hooks, typename Record, typename Tuple>
constexpr decltype(auto) aggregate_tag(const Record &value, Tuple &fields) {
    check_class_tag_sources<Record>();

    if constexpr (aggregate_has_tag_field<Record>) {
        static_assert(IsTag<std::remove_cvref_t<decltype(std::get<0>(fields))>>, "Tag must be first element of tuple");
        return std::get<0>(fields);
    } else if constexpr (HasInlineTag<Record>) {
        return static_tag<Record::cbor_tag>{};
    } else {
        static_assert(codec_group_encodes_one_item<Self, Tuple, 0, Hooks...>(), "external tag metadata requires a complete CBOR payload");

        auto tag = get_major_6_tag_from_class(value);
        if constexpr (is_customization_tag_wrapper_v<decltype(tag)>)
            return tag;
        else
            return dynamic_tag<std::uint64_t>{static_cast<std::uint64_t>(std::move(tag))};
    }
}

template <typename Self, typename Argument> consteval bool bound_payload_encodes_one_item() {
    if constexpr (BoundEncoderOverride<Self, Argument>)
        return true;
    else
        return codec_payload_encodes_one_item<Self, Argument>();
}

} // namespace cbor::tags::detail
