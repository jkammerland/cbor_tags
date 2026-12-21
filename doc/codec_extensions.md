# Codec Extensions

A codec defines how a type is encoded and decoded. For a library codec
`cbor::tags::codec::<name>`, include `cbor_tags/codec/<name>.h` and select the
codec when creating an encoder or decoder. For example, `codec::unique_ptr`
encodes a pointer as its pointee or CBOR null.

```cpp
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/codec/shared_ptr.h"
#include "cbor_tags/codec/unique_ptr.h"

#include <cstddef>
#include <vector>

using namespace cbor::tags;

std::vector<std::byte> bytes;

auto enc = make_encoder<codec::unique_ptr>(bytes);
auto dec = make_decoder<codec::unique_ptr>(bytes);
```

You can select several codecs together when their overloads compose.

```cpp
auto pointer_enc = make_encoder<codec::unique_ptr, codec::shared_ptr>(bytes);
auto pointer_dec = make_decoder<codec::unique_ptr, codec::shared_ptr>(bytes);
```

Feature data types live in their own namespaces. For example,
`codec::typed_array` handles `rfc8746::typed_array<T>` and `codec::cwt` handles
`cwt::claims_view`. See [public extension headers](#public-extension-headers)
for the available codecs.

## Codec mixins

Use a mixin to opt into an application-specific representation. In
[example 17](../examples/17_custom_codec.cpp), the application encodes
`Temperature{21}` as tag 60017 around the integer 21. The ordinary encoder
would write just the integer for this one-field aggregate.

A mixin is a class template whose `Self` is the final encoder or decoder.
Derive from `cbor::tags::codec::base<Self>` and import both overload sets to
keep the base overloads visible. Use the public codec operations to compose
items. The helpers under `cbor_tags/detail/` are internal.

- Inside the mixin, `enc.encode(...)` returns `void`. Let exceptions reach the
  public call operator. It reports `std::bad_alloc` as `status_code::out_of_memory`
  and unclassified exceptions as `status_code::error`.
- Each `dec.decode(...)` returns a `status_code`. Check the tag before decoding
  the payload and propagate any failure.

```cpp
#include "cbor_tags/codec.h"

#include <cstddef>
#include <vector>

namespace ct = cbor::tags;

namespace app {

struct Temperature {
    int degrees{};
};

namespace codec {

template <typename Self>
struct temperature : ct::codec::base<Self> {
    using base = ct::codec::base<Self>;
    using base::decode;
    using base::encode;

    void encode(const Temperature& value) {
        auto& enc = static_cast<Self&>(*this);
        enc.encode(ct::static_tag<60017>{});
        enc.encode(value.degrees);
    }

    [[nodiscard]] ct::status_code decode(Temperature& value) {
        auto& dec = static_cast<Self&>(*this);
        const auto status = dec.decode(ct::static_tag<60017>{});
        if (status != ct::status_code::success) {
            return status;
        }

        return dec.decode(value.degrees);
    }
};

} // namespace codec
} // namespace app
```

Select the mixin on both sides. In application code and member or free
customizations, use the public call operators and check their `expected` results.

```cpp
int main() {
    std::vector<std::byte> bytes;
    auto enc = ct::make_encoder<app::codec::temperature>(bytes);
    if (!enc(app::Temperature{21})) {
        return 1;
    }

    app::Temperature received;
    auto dec = ct::make_decoder<app::codec::temperature>(bytes);
    if (!dec(received)) {
        return 1;
    }

    return received.degrees == 21 && dec.tell() == bytes.end() ? 0 : 2;
}
```

The direct call `dec(received)` selects `decode(Temperature&)`. If the mixin
provides only `decode(Temperature&, major, info)`, the built-in aggregate
decoder handles that call and tries to read the integer field directly.
See [decoder entry points](#decoder-entry-points) for calls that have already
read a header or tag.

For an encoder-only mixin, derive from `ct::codec::encoder_base<Self>` and
import `encode`. For a decoder-only mixin, derive from
`ct::codec::decoder_base<Self>` and import `decode`.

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

Choose an overload according to how much of the item the decoder has read.

| Mixin overload | Decoder position | Responsibility |
| --- | --- | --- |
| `decode(T& value)` | Before the initial byte | Read the entire item. |
| `decode(T& value, major_type major, std::byte additional_info)` | After the initial byte | Validate the major type and additional information, then consume the rest of the item. |
| `decode(T& value, std::uint64_t tag)` | After the tag number | Check the tag and decode its payload. |

`decode(T&)` is enough on its own. Inside an optional or a variant, and for the
elements of an indefinite-length container, the decoder has read the first byte
or tag by the time it selects a value. It calls the codec's form for that point
when available, or steps back and calls `decode(T&)`. Transparent owning wrappers
such as `std::unique_ptr` and `std::indirect` also dispatch to the payload's codec.
Each wrapper's type restrictions still apply. For example, unique-pointer variant
alternatives require codec-independent wire shapes. A variant chooses its
alternative from the major type in the first byte, so a codec for an alternative
keeps the major type that `T` has without the codec.

Nested variants select their alternatives recursively in both ordinary and
resumable decoding. A codec for an inner variant applies when that variant is
decoded directly or through an optional, but not when it is itself an outer
variant's alternative. Encoders call the inner variant's codec in that place as
well, so a codec that has to read what it writes belongs on the outer variant.
Explicit resumable hooks still own their dispatch.

For example, a sensor codec can read integer centi-degrees into a `float`.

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

// The integer 2150 in bytes decodes to 21.5F.
std::optional<float> temperature;
auto dec = cbor::tags::make_decoder<centi_degrees>(bytes);
auto result = dec(temperature);
```

`centi_degrees` delegates to the integer decoder. A codec's `decode(T&)` must not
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
customizations as well as opt-in decoder mixins.

- Success means that the customization accepted and consumed the complete CBOR
  representation assigned to it. For an ordinary custom type, that is exactly
  one CBOR payload item unless an API explicitly handles an enclosing tag,
  header, or other structural wrapper.
- A user-facing `decode(Decoder&)` or `transcode(Decoder&)` customization starts
  at the payload it owns (after any framework-managed tag) and must consume it
  through the decoder. Returning success without decoding that payload is a
  customization bug.
- For a mixin, count any bytes already consumed at its
  [entry point](#decoder-entry-points). For example, when a valid one-byte
  item fits entirely in the initial byte, `decode(value, major, additional_info)`
  can validate and decode it without reading another byte.
- On malformed, incomplete, or non-matching input, return and propagate the
  corresponding non-success status. Do not report success to make the caller
  retry or advance.

For a type `my_type` with a field named `payload`, this free customization
violates the contract because it reports success without reading the payload.

```cpp
template <typename Decoder>
auto decode(Decoder&, my_type&&) {
    return typename Decoder::expected_type{};
}
```

Delegate to the decoder so success represents an actual item.

```cpp
template <typename Decoder>
auto decode(Decoder& dec, my_type&& value) {
    return dec(value.payload);
}
```

## Borrowed wrappers

When a wrapper stores a reference to user memory, keep the owner alive and
its storage stable for the lifetime of the wrapper. Reject temporary owners
by deleting the rvalue overload of the factory function.

```cpp
template <typename T>
my_root<T> as_my_root(my_session& session, const T& value);

template <typename T>
my_root<T> as_my_root(my_session&, const T&&) = delete;
```

## Public extension headers

| Header | Purpose |
| --- | --- |
| `cbor_tags/codec/cwt.h` | [CWT and COSE](cwt.md) claims and messages, with owning types and views |
| `cbor_tags/codec/custom_1.h` | [Schema-bound tagged byte strings](custom_codec_1.md) |
| `cbor_tags/codec/unique_ptr.h` | [Unique ownership](smart_pointers.md#unique-ownership) as `T / null` |
| `cbor_tags/codec/shared_ptr.h` | [Shared ownership](smart_pointers.md#shared-ownership) through tags 28 and 29 with codec-owned or user-owned reference tables |
| `cbor_tags/codec/std_expected.h` | C++23 `std::expected<T, E>` as `[has_value, payload]` |
| `cbor_tags/codec/std_indirect.h` | [C++26 `std::indirect<T>`](cxx26_value_wrappers.md) as its held value |
| `cbor_tags/codec/typed_array.h` | [RFC 8746 typed arrays](rfc8746_typed_arrays.md) |
| `cbor_tags/extensions/cbor_visualization.h` | CDDL, annotation and diagnostic rendering |
| `cbor_tags/extensions/cddl_traits.h` | Traits for describing custom extension types in generated CDDL |

For `codec::std_expected`, non-void `T` and `E` must each encode and decode one
complete CBOR item. Use `std::expected<void, E>` for a payload-free success,
encoded with a null payload. To give a custom type a one-item representation,
provide encode/decode customizations or an explicit codec mixin.
