# Codec Extensions

A codec defines how a type is encoded and decoded. Optional codecs live in
`cbor::tags::codec`, with matching headers under `cbor_tags/codec/`. Include the
header and select the codec when creating an encoder or decoder:

```cpp
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/codec/unique_ptr.h"
#include "cbor_tags/codec/shared_ptr.h"

using namespace cbor::tags;
using namespace cbor::tags::smart_ptr;

std::vector<std::byte> bytes;

auto enc = make_encoder<codec::unique_ptr>(bytes);
auto dec = make_decoder<codec::unique_ptr>(bytes);
```

The same naming rule applies throughout the library: `codec::cwt`,
`codec::typed_array`, `codec::unique_ptr`, `codec::shared_ptr`,
`codec::std_expected`, `codec::std_indirect` and `codec::custom_1` use the matching
`cbor_tags/codec/<name>.h` header. Feature data types live in their feature
namespace, such as `cwt::claims_view` or `rfc8746::typed_array`.
See [CWT and COSE](cwt.md) for types that own their data and views that borrow existing data.

Multiple extensions can be installed together when their overloads are designed
to compose:

```cpp
auto enc = make_encoder<codec::unique_ptr, codec::shared_ptr>(bytes);
auto dec = make_decoder<codec::unique_ptr, codec::shared_ptr>(bytes);
```

## Codec mixins

Extension codecs are class-template mixins over the final encoder or decoder
type. Encoder-only mixins should inherit `cbor::tags::codec::encoder_base<Self>`,
decoder-only mixins should inherit `cbor::tags::codec::decoder_base<Self>`, and
bidirectional codecs should inherit `cbor::tags::codec::base<Self>`. Bring the
matching base overloads into scope so unsupported overloads remain deleted and
visible to overload resolution.

Use a local `base` alias when importing
both `encode` and `decode`. In example headers, keep namespace aliases inside
the example's namespace; in standalone examples, declare them near the includes.

There are two layers to keep separate:

- User-facing customization functions should compose normal CBOR items through
  the public call operator, for example `return enc(wrap_as_array{a, b});`.
- Codec implementations may call `enc.encode(...)` and `dec.decode(...)`
  directly. When passing an already-read header to another value, use
  `dec.decode_after_header(value, major, additional_info)` so that value's codec
  can receive the header or read it itself.

Do not add sequencing APIs such as `encode_all`; use `operator()(...)` for
normal public composition and direct dispatch only inside codec internals.

```cpp
namespace ct = cbor::tags;

namespace app::codec {

template <typename Self>
struct my_type : ct::codec::base<Self> {
    using base = ct::codec::base<Self>;
    using base::decode;
    using base::encode;

    void encode(const ::my_type& value) {
        auto& enc = static_cast<Self&>(*this);
        enc.encode(ct::static_tag<100>{});
        enc.encode(value.payload);
    }

    [[nodiscard]] ct::status_code
    decode(::my_type& value, ct::major_type major, std::byte additional_info) {
        auto& dec = static_cast<Self&>(*this);
        const auto tag_status = dec.decode(ct::static_tag<100>{}, major, additional_info);
        if (tag_status != ct::status_code::success) {
            return tag_status;
        }
        return dec.decode(value.payload);
    }
};

} // namespace app::codec
```

One-way extensions can use the narrower bases:

```cpp
namespace ct = cbor::tags;

namespace app::codec {

template <typename Self>
struct my_type_encoder : ct::codec::encoder_base<Self> {
    using base = ct::codec::encoder_base<Self>;
    using base::encode;

    void encode(const ::my_type& value) {
        static_cast<Self&>(*this).encode(value.payload);
    }
};

template <typename Self>
struct my_type_decoder : ct::codec::decoder_base<Self> {
    using base = ct::codec::decoder_base<Self>;
    using base::decode;

    [[nodiscard]] ct::status_code
    decode(::my_type& value, ct::major_type major, std::byte additional_info) {
        return static_cast<Self&>(*this).decode_after_header(value.payload, major, additional_info);
    }
};

} // namespace app::codec
```

## Tag and item observers

Install observers in the order you want them called. For example,
`make_decoder<audit, codec::shared_ptr>(bytes)` reports each tag to
`audit` before the shared pointer codec. An error stops the remaining
callbacks for that tag.

- `void observe_encoded_cbor_tag(std::uint64_t tag)` runs before the
  encoder writes a tag header.
- `status_code observe_decoded_cbor_tag(std::uint64_t tag)` receives
  the tag number after the decoder reads it. Return `status_code::success`
  to continue. This includes tags inside a borrowed encoded item.
- `void observe_encoded_cbor_item(Iterator first, Iterator last)` receives
  the complete byte range before the encoder forwards a view or
  `encoded_item_segments`. Each matching observer gets its own iterators.
  Forwarding copies or borrows the bytes without encoding individual tags.

See [resumable operations](resumable.md) for when an observer can be retried.

## Decoder entry points

A decode mixin can take a value at three points:

- `decode(T& value)`: the decoder stands on the value's first byte.
- `decode(T& value, major_type major, std::byte additional_info)`: the first byte
  has been read and split into its major type and additional information.
- `decode(T& value, std::uint64_t tag)`: the tag has been read, as for a tagged
  alternative of a variant.

`decode(T&)` is enough on its own. Inside an optional or a variant, and for the
elements of an indefinite-length container, the decoder has read the first byte
or tag by the time it selects a value. It calls the codec's form for that point
when available, or steps back and calls `decode(T&)`. Transparent owning wrappers
such as `std::unique_ptr` and `std::indirect` also dispatch to the payload's codec.
Each wrapper's type restrictions still apply; for example, unique-pointer variant
alternatives require codec-independent wire shapes. A variant chooses its
alternative from the major type in the first byte, so a codec for an alternative
keeps the major type that `T` has without the codec.

Nested variants select their alternatives recursively in both ordinary and
resumable decoding. A codec for an inner variant applies when that variant is
decoded directly or through an optional, but not when it is itself an outer
variant's alternative. Encoders call the inner variant's codec in that place as
well, so a codec that has to read what it writes belongs on the outer variant.
Explicit resumable hooks still own their dispatch.

For example, a sensor codec can read integer centi-degrees into a `float`:

```cpp
template <typename Self>
struct centi_degrees : cbor::tags::codec::decoder_base<Self> {
    using cbor::tags::codec::decoder_base<Self>::decode;

    cbor::tags::status_code decode(float& degrees) {
        std::int64_t centi{};
        const auto status = static_cast<Self&>(*this).decode(centi);
        if (status == cbor::tags::status_code::success) {
            degrees = static_cast<float>(centi) / 100.0F;
        }
        return status;
    }
};

// bytes contains the integer 2150; temperature becomes 21.5F.
std::optional<float> temperature;
auto dec = cbor::tags::make_decoder<centi_degrees>(bytes);
auto result = dec(temperature);
```

`centi_degrees` reads an integer, not a `float`. A codec's `decode(T&)` must not
ask the decoder for a `T` at the byte it started on, for example through a
`std::optional<T>` or a variant with `T` among its alternatives. The decoder would
step back and call the codec again, so that read ends with `status_code::error`.

The decoder ends that loop for `decode(T&)` only. A
`decode(T&, major, additional_info)` that passes its header on to a value
containing a `T`, and a type whose own `decode` asks the decoder for itself,
call themselves until the stack runs out.

To bypass the one-argument overload, pass the initial byte's fields to the
three-argument overload. An installed codec can provide that overload.

```cpp
const auto [major, additional_info] = dec.read_initial_byte();
return dec.decode(value, major, additional_info);
```

Codec implementations that hand a consumed header to another value call
`dec.decode_after_header(value, major, additional_info)`. After decoding a tag
through `dec.decode(...)` or `dec.decode_tag_argument(...)`,
call `dec.decode_after_tag(value, tag, additional_info)` with the original tag
header's additional information, which preserves its encoded width. These calls
require the decoder to stand immediately after that header or tag, before any
payload bytes have been consumed. They select the contextual overload or return
to the first byte for a codec that needs it. Re-reading the tag does not notify
tag observers again. Direct `dec.decode(value, major,
additional_info)` and `dec.decode(value, tag)` calls select only that overload
form.

When a tag observer is installed, check the tag before decoding a variant
candidate's payload. The variant can reuse its own tag when it tries the next
alternative. If a rejected candidate has already reported additional tags,
the decoder stops before replaying those notifications, which could assign
the wrong shared reference index. Truncated input returns
`status_code::incomplete`. A mismatch that would require replay returns
`status_code::unsupported_operation`.

## Custom Decoder Success Contract

This contract applies to member and free `decode`/`transcode`
customizations as well as opt-in decoder mixins:

- Success means that the customization accepted and consumed the complete CBOR
  representation assigned to it. For an ordinary custom type, that is exactly
  one CBOR payload item unless an API explicitly handles an enclosing tag,
  header, or other structural wrapper.
- A user-facing `decode(Decoder&)` or `transcode(Decoder&)` customization starts
  at the payload it owns (after any framework-managed tag) and must consume it
  through the decoder. Returning success without decoding that payload is a
  customization bug.
- A codec overload receiving `(value, major, additional_info)` runs after the
  initial byte has already been consumed. It must validate that header and
  consume the remaining payload. A valid one-byte item may require no
  additional read inside this overload; the already-consumed header is still
  its CBOR representation.
- On malformed, incomplete, or non-matching input, return and propagate the
  corresponding non-success status. Do not report success to make the caller
  retry or advance.

The library does not infer, repair, or sandbox the semantics of user-provided
customization code. For example, this zero-item decoder violates the contract:

```cpp
template <typename Decoder>
auto decode(Decoder&, my_type&&) {
    return typename Decoder::expected_type{}; // Invalid: no CBOR item decoded.
}
```

Delegate to the decoder so success represents an actual item:

```cpp
template <typename Decoder>
auto decode(Decoder& dec, my_type&& value) {
    return dec(value.payload);
}
```

Decode overloads receive the already-read initial byte split into `major` and
`additional_info`. Validate both, consume exactly the payload for the type, and
return `status_code` for malformed CBOR. Encode overloads may throw for API
misuse that cannot be represented by `status_code`; the public encoder catches
exceptions and returns `status_code::error`.

The built-in extension implementations also use small helpers under
`include/cbor_tags/detail/` for operations the public call operator cannot
express, such as reading a size from an already-consumed header or appending
generated payload bytes after a byte-string header. Those helpers are internal
project infrastructure, not public extension-author API.

Borrowed wrapper helpers should be lvalue-only when they store references to
user memory:

```cpp
template <typename T>
my_root<T> as_my_root(my_session& session, const T& value);

template <typename T>
my_root<T> as_my_root(my_session&, const T&&) = delete;
```

Current public extension headers:

- `cbor_tags/codec/cwt.h`: CWT claims and COSE messages, with owning types and views.
  See [CWT and COSE](cwt.md).
- `cbor_tags/codec/custom_1.h`: schema-bound `tag(bstr)` payload
  codec. See [Custom Codec 1](custom_codec_1.md).
- `cbor_tags/codec/unique_ptr.h`: unique ownership as `T / null`.
- `cbor_tags/codec/shared_ptr.h`: shared ownership through tags 28/29 with
  codec-owned or user-owned reference tables.
- `cbor_tags/codec/std_expected.h`: opt-in serialization of C++23
  `std::expected<T, E>` as `[has_value, payload]`. Non-void `T` and `E` must each
  encode and decode one complete CBOR item. Use `std::expected<void, E>` for a
  payload-free success, encoded with a null payload. To give a custom type a
  one-item representation, provide encode/decode customizations or an explicit
  codec mixin.
- `cbor_tags/codec/std_indirect.h`: opt-in serialization of C++26 `std::indirect<T>`
  as its held value. See [C++26 Value Wrappers](cxx26_value_wrappers.md).
- `cbor_tags/codec/typed_array.h`: RFC 8746 typed-array helpers.
  See [RFC 8746 Typed Arrays](rfc8746_typed_arrays.md).
- `cbor_tags/extensions/cbor_visualization.h`: CDDL, annotation, and diagnostic
  rendering helpers.
- `cbor_tags/extensions/cddl_traits.h`: traits for describing custom extension
  types in generated CDDL.
