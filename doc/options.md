# Encoder And Decoder Options

`cbor_tags` has a small compile-time options API for behavior that should be
resolved by the encoder or decoder type, not checked dynamically for every
value.

The examples assume:

```cpp
using namespace cbor::tags;
```

Options are selected through `Options<...>` marker packs. The default option set
is:

```cpp
using default_options = Options<default_expected>;
```

## Message helpers

Use `<cbor_tags/cbor_message.h>` for a fresh buffer or destination per call.
The [tagged record example](../README.md#tagged-record-round-trip) encodes
and decodes a complete message. Choose the helper by the result you need.

| Call | Result |
| --- | --- |
| `encode_to_bytes(value)` | `expected<std::vector<std::byte>, status_code>` owns the encoded bytes. |
| `decode_exact<T>(input)` | `expected<T, decode_error>` requires the requested value to consume the entire input. |
| `decode_prefix<T>(input)` | `expected<decoded_prefix<T>, decode_error>` provides `value` and `bytes_consumed`, leaving any suffix unexamined. |

Both decoders take an lvalue input, including a const buffer. Keep the input
and its backing storage alive and stable while using any borrowed fields.
Use an unqualified, default-initializable, move-constructible `T`. Each call
decodes into a fresh value, so the usual [destination rules](decoder_resource_limits.md#decoder-contract)
apply to any default member initializers. For custom construction, PMR
resources, runtime bounds or fixed storage, pass your own destination to
`make_decoder(input)(destination)`.

On failure, the helpers discard their local output. Decode failures report
`error().code` and the [cursor position](status_errors.md#decoder-position)
in `error().byte_offset`. Exact decoding reports `status_code::trailing_input`
at the first unread byte without parsing the suffix. Exactness checks only
consumption by the selected type. A header descriptor can consume an entire
header even when its payload is missing. Use [validation](traversal.md)
separately for CBOR structure and text, and apply your own protocol checks.

An empty aggregate or `std::tuple<>` encodes as a zero-byte group.
Decoding its prefix succeeds with `bytes_consumed == 0`, so check that each
iteration advances when reading prefixes in a loop. Use `wrap_as_array{}`
to encode one empty CBOR array.

Pass codecs as template arguments. To select encoder or decoder options,
pass an object of the desired options type as the last argument.
Byte-count and consumed-byte options affect the underlying codec calls
while the helper result types stay as listed above.

```cpp
#include <cbor_tags/cbor_message.h>
#include <cbor_tags/codec/unique_ptr.h>
#include <cassert>
#include <cstdint>
#include <memory>

int main() {
    using namespace cbor::tags;
    auto number = std::make_unique<std::uint16_t>(42);
    const auto bytes = encode_to_bytes<codec::unique_ptr>(number);
    if (!bytes) return 1;

    const auto prefix = decode_prefix<decltype(number), codec::unique_ptr>(
        *bytes, strict_integer_decoder_options{});
    if (!prefix) return 1;
    assert(prefix->value && *prefix->value == *number);
    assert(prefix->bytes_consumed == bytes->size());
}
```

## Decoder Options

Use `make_decoder_with_options<Options>(buffer)` when a decoder should use a
non-default policy.

```cpp
auto dec = make_decoder_with_options<strict_integer_decoder_options>(buffer);
```

Extensions still compose with decoder options:

```cpp
auto dec = make_decoder_with_options<strict_integer_decoder_options, my_extension>(buffer);
```

## Strict Integer Decode

By default, decoding CBOR integers into fixed-width native integer types slices
through the target type.

For unsigned targets this follows the normal modulo conversion. For signed
targets the library uses the target implementation's native signed conversion
behavior; on the supported two's-complement toolchains this preserves the low
bits.

Use `strict_integer_decoder_options` when integer representability should be
validated during decode. With strict integer decoding enabled, out-of-range
native integer targets fail instead of slicing.

```cpp
std::uint32_t value{};
auto result = dec(value);
if (!result) {
    auto status = result.error();
}
```

Decode to `integer`, `positive`, or `negative` when the full CBOR integer
domain matters.

### Wire-domain integer values

`negative` and `integer` preserve values that do not fit any native signed
integer. Their `value` member is a magnitude: `negative{1}` represents `-1`,
and `negative{std::numeric_limits<std::uint64_t>::max()}` represents
`-18446744073709551615`. `negative{0}` is the sentinel for the remaining CBOR
value, `-18446744073709551616` (`-2^64`):

```cpp
negative minus_one{1};
negative cbor_min{0};
integer  either_sign = cbor_min;

assert(cbor_min < minus_one);
```

These types support construction, equality, ordering, encoding, and decoding.
They intentionally do not provide arithmetic because the `negative{0}`
sentinel has no native unsigned magnitude and arithmetic could silently wrap.
Convert a non-sentinel value to an application numeric type only after checking
that the destination can represent it. `positive` remains an alias for
`std::uint64_t`.

## Unchecked Input/Output Aliasing

By default, mutable text- and byte-string decoding rejects common cases where
the destination's exposed storage overlaps the decoder input. Growing an
overlapping destination can invalidate an input span or overwrite unread CBOR
bytes.

Use `unchecked_aliasing_decoder_options` only when the caller guarantees that
the decoder input and every mutable string destination use separate storage:

```cpp
std::vector<std::byte> input = receive_message();
std::string            output;

auto dec = make_decoder_with_options<unchecked_aliasing_decoder_options>(input);
if (!dec(output)) return 1;
```

This option includes the `assume_no_input_output_aliasing` marker:

```cpp
using unchecked_aliasing_decoder_options =
    Options<default_expected, assume_no_input_output_aliasing>;
```

The option removes the runtime checks at compile time. Violating the caller
promise can invalidate decoder input and cause undefined behavior. The checked
mode detects identical input/output objects and overlapping contiguous ranges;
it is not a general alias analysis.

The input must not alias a mutable owning string or byte-string destination
through an adaptor, proxy, or non-contiguous view, even with the checked mode.
For example, this is unsupported because the `transform_view` hides the
vector's storage from the runtime overlap check:

```cpp
std::vector<std::byte> storage{std::byte{0x42}, std::byte{0x01}, std::byte{0x02}};
auto input = storage | std::views::transform([](std::byte& byte) -> std::byte& { return byte; });

auto dec = make_decoder(input);
// dec(storage); // Unsupported: input and mutable destination share storage.
```

Keep decoder input and mutable string destinations in separate storage. This
contract also applies to `std::ranges::subrange`, segmented ranges, and custom
views that refer to destination storage.

## Encoder Source/Output Aliasing

Values passed to an encoder must not alias an appendable output buffer. In
particular, `enc(output)` and encoding a view into `output` are unsupported:
the encoder writes headers to the output before it copies the value.

Fixed output spans can share a backing allocation with the source only when the
source region does not overlap bytes the encoder writes. For example, reserve a
separate source region after the fixed output region:

```cpp
std::array<std::byte, 5> storage{
    std::byte{}, std::byte{}, std::byte{}, std::byte{0x01}, std::byte{0x02}};
std::span<std::byte, 3>       output{storage.data(), 3};
std::span<const std::byte, 2> source{storage.data() + 3, 2};

auto enc = make_encoder(output);
if (!enc(source)) return 1;

// output now contains: 42 01 02
```

Passing the complete output span as the source, or otherwise overlapping the
source with bytes the encoder writes, remains unsupported. Use separate storage
when that layout is not practical.

## Return Byte Counts

Use `byte_count_options` to return `expected<std::size_t, status_code>` with
the number of bytes written or consumed by each successful call:

```cpp
std::vector<std::byte> buffer;
auto enc = make_encoder_with_options<byte_count_options>(buffer);
auto written = enc(1U, 24U);
assert(written && *written == 3);

unsigned first{}, second{};
auto dec = make_decoder_with_options<byte_count_options>(buffer);
auto consumed = dec(first, second);
assert(consumed && *consumed == 3);
assert(first == 1U && second == 24U);
```

`byte_count_options` uses the default integer decoding policy.
Compose `return_byte_count` with other options when needed:

```cpp
using strict_counts =
    Options<return_byte_count, strict_integer_decoding>;
```

Counts include all arguments and their headers and tags. They apply to the
current call, not the accumulated buffer or decoder position. Zero-argument
calls succeed with a count of zero. Existing options using
`expected<std::uint64_t, status_code>` also return actual byte counts; the
default success type remains `void`.

Customizations that directly return `enc(...)` or `dec(...)` should use an
`auto` return type so their result follows the selected options.

Failures return the usual error. The output or destination may retain a partial
prefix, and failure remains terminal. Byte-count returns cannot be combined
with consumed-byte-view returns.

Count-returning encoders require measurable output: fixed buffers, sized
containers, or segmented buffers. Unsupported unsized custom outputs are
rejected at compile time only when a count return is selected.

Segmented output is measured with checked wide arithmetic, so borrowed payloads
can exceed the native `std::size_t` range. If measurement overflows, or the
current call's count does not fit the selected result type, the call returns
`status_code::size_limit_exceeded`.

## Return Consumed Bytes

Select `consumed_bytes_decoder_options`, or add the `return_consumed_bytes`
option to a custom `Options<...>`, to borrow the bytes consumed by each successful
decoder call:

```cpp
std::vector<std::byte> buffer;
auto encoder = make_encoder(buffer);
auto encode_result = encoder(1U, 24U);
assert(encode_result);

auto dec = make_decoder_with_options<consumed_bytes_decoder_options>(buffer);
unsigned first{}, second{};
auto consumed = dec(first, second);
// expected<encoded_byte_view_for<decltype(buffer)>, status_code>

assert(consumed && first == 1U && second == 24U);
assert(std::ranges::equal(*consumed, buffer));
assert(consumed->span().size() == buffer.size()); // contiguous input only
```

On success, the borrowed view covers exactly the bytes consumed by this call.
Keep the input alive and unchanged. Variadic calls include all arguments, so the
view may contain multiple items. Header-only calls return just the consumed
prefix, which may not be a complete item. Zero consumption returns an empty
view. Typed decoding stays single-pass and does not scan trailing input. Failures
return the usual error and remain terminal; no consumed-byte view is returned.

The result is a byte range: iterate `*consumed` directly, or use `.span()` for
contiguous input. Direct decoding into an `encoded_item_view`,
`encoded_array_view`, or `encoded_map_view` structurally scans one complete
item to find its end; those views provide a `.bytes()` accessor.

## Groups and item sequences

A reflected record or tuple with two or more payload fields uses a
definite-length array. A tag precedes the payload and does not count as a
field. A one-field group uses the field's representation directly. An empty
group contributes no bytes.

Pass separate arguments for a sequence of items. Use `wrap_as_array` to
write an explicit array, including for zero or one element.

```cpp
std::vector<std::byte> buffer;
auto enc = make_encoder(buffer);
if (!enc(std::tuple{1, 2})) return 1;   // [1, 2]
if (!enc(1, 2)) return 1;               // 1 followed by 2
if (!enc(wrap_as_array{1})) return 1;   // [1]
```

## Custom Option Sets

Option sets must model `IsOptions`:

```cpp
struct my_decoder_options {
    using is_options  = void;
    using return_type = expected<void, status_code>;
    using error_type  = status_code;

    static constexpr bool check_input_output_aliasing = true;
};
```

If `strict_integer_decode` is omitted, the decoder uses the default slicing
integer policy. If `check_input_output_aliasing` is omitted, runtime alias
checks remain enabled.
