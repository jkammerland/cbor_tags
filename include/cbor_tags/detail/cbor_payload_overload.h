#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/detail/cbor_codec_fwd.h"

namespace cbor::tags::detail {

// Keep the ordinary overload set intact. A second path to one mixin makes
// the implicit object conversion ambiguous only when its member is selected.
// These types are used in unevaluated calls, never constructed.
template <typename Codec> struct additional_codec_base : Codec {};

template <typename Encoder, typename Codec> struct encode_owner_probe : Encoder, additional_codec_base<Codec> {
    using Encoder::encode;
};

template <typename Decoder, typename Codec> struct decode_owner_probe : Decoder, additional_codec_base<Codec> {
    using Decoder::decode;
};

struct core_payload_overload {};
struct forwarding_payload_overload {};
struct const_header_forwarder : forwarding_payload_overload {};

// Mirror the encoder overload signatures that can contain reflected groups, using
// a distinct return type only for unevaluated overload resolution. An exact
// core match must beat a conversion-only or less-specific codec overload.
// Keep these declarations aligned with cbor_encoder.h and its built-in mixins.
template <typename Self, typename Codec> struct payload_encoder_overload_probe : Codec {
    using Codec::encode;

    template <typename T> core_payload_overload        encode(const T &);
    template <IsString T> core_payload_overload        encode(const T &);
    template <IsArray T> core_payload_overload         encode(const T &);
    template <IsMap T> core_payload_overload           encode(const T &);
    template <IsTaggedTuple T> core_payload_overload   encode(const T &);
    template <IsUntaggedTuple T> core_payload_overload encode(const T &);
    template <IsVariant T> core_payload_overload       encode(const T &);
    template <IsEnum T> core_payload_overload          encode(T);
    template <typename T>
        requires(IsAggregate<T> && !IsClassWithEncodingOverload<Self, T> && !HasIncompatibleEncodingCustomization<Self, T>)
    core_payload_overload encode(const T &);

    template <typename T> core_payload_overload                                   encode(const std::optional<T> &);
    template <typename T> core_payload_overload                                   encode(as_indefinite<T>);
    template <IsString T, std::size_t Min, std::size_t Max> core_payload_overload encode(const bounded_size<T, Min, Max> &);
    template <IsArray T, std::size_t Min, std::size_t Max> core_payload_overload  encode(const bounded_size<T, Min, Max> &);
    template <IsMap T, std::size_t Min, std::size_t Max> core_payload_overload    encode(const bounded_size<T, Min, Max> &);
    template <IsString T> core_payload_overload                                   encode(const dynamic_bounded_size<T> &);
    template <IsArray T> core_payload_overload                                    encode(const dynamic_bounded_size<T> &);
    template <IsMap T> core_payload_overload                                      encode(const dynamic_bounded_size<T> &);
};

// Ask the real decoder overload set which implementation wins. Only the
// unevaluated probe distinguishes built-in results from codec status codes.
// Keep the original decoder type for class customizations and CRTP mixins.
template <typename Decoder> struct decode_signature {
    using target              = Decoder;
    using result              = status_code;
    using forwarding_result   = status_code;
    using const_header_result = status_code;
};

template <typename Self, typename Codec> struct decoder_probe_options : default_options {
    template <typename> using extension = Codec;
};

template <typename Buffer, typename Self, typename Codec, template <typename> typename... Mixins>
struct decode_signature<decoder<Buffer, decoder_probe_options<Self, Codec>, Mixins...>> {
    using target              = Self;
    using result              = core_payload_overload;
    using forwarding_result   = forwarding_payload_overload;
    using const_header_result = const_header_forwarder;
};

template <typename Self, typename Codec>
using payload_decoder_overload_probe = decoder<typename Self::input_buffer_type, decoder_probe_options<Self, Codec>, cbor_header_decoder,
                                               cbor_indefinite_decoder, decoder_probe_options<Self, Codec>::template extension>;

} // namespace cbor::tags::detail
