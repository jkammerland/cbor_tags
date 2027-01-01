# Encoder And Decoder Options

Options select the result type, integer conversion policy and alias checks
at compile time.

```cpp
using namespace cbor::tags;

static_assert(std::same_as<default_options, Options<default_expected>>);
```

## Decoder Options

Select the policy when creating the decoder.

```cpp
auto dec = make_decoder_with_options<strict_integer_decoder_options>(buffer);
```

Pass any codec extensions after the options.

```cpp
auto dec = make_decoder_with_options<strict_integer_decoder_options, my_extension>(buffer);
```

## Strict Integer Decode

By default, decoding permits integer narrowing. For example, decoding the
unsigned value 256 into `std::uint8_t` stores 0. Unsigned conversions use
modulo arithmetic. Signed conversions preserve the low bits on the supported
two's-complement toolchains.

Use `strict_integer_decoder_options` to reject values that the destination
cannot represent. The decoder checks the range before assigning the integer.
See the [strict integer example](../examples/10_strict_integer_decoding.cpp).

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

```cpp
std::vector<std::byte> buffer;
auto enc = make_encoder(buffer);
if (!enc(1, 2)) return 1;                   // 01 02     two integers
if (!enc(std::tuple{1, 2})) return 1;       // 82 01 02  array [1, 2]
if (!enc(wrap_as_array{1})) return 1;       // 81 01     array [1]
if (!enc(wrap_as_array{})) return 1;        // 80        empty array

std::array<std::byte, 2> bytes{std::byte{1}, std::byte{2}};
std::array<std::uint8_t, 2> integers{1, 2};
if (!enc(bytes)) return 1;                  // 42 01 02  byte string h'0102'
if (!enc(integers)) return 1;               // 82 01 02  integer array [1, 2]
```

Separate arguments write consecutive values. A reflected record or tuple
with two or more payload fields uses a definite-length array. A tag precedes
the payload and does not count as a field. A one-field group uses the field's
representation directly. An empty group contributes no bytes.

## Message helpers

The [message helpers](../README.md#message-helpers) create a fresh encoder
or decoder for each call.

### Reading consecutive values

The sender writes two integers. A receiver expecting one integer reports
the first unread byte. A receiver expecting a sequence can read the first
integer and use its length to find the second.

```cpp
#include <cbor_tags/cbor_message.h>

#include <cassert>
#include <cstddef>
#include <span>
#include <vector>

int main() {
    using namespace cbor::tags;

    // 18 2a encodes 42. The next byte, 07, starts a second item.
    std::vector<std::byte> buffer;
    const auto written = encode_to(buffer, 42U, 7U);
    if (!written) return 1;
    assert(*written == 3);

    const auto single = decode_from<unsigned>(buffer);
    assert(!single && single.error().code == status_code::trailing_input);
    assert(single.error().byte_offset == 2);

    const auto first = decode_prefix<unsigned>(buffer);
    if (!first) return 2;
    assert(first->value == 42 && first->bytes_consumed == 2);

    const auto rest = std::span{buffer}.subspan(first->bytes_consumed);
    const auto second = decode_from<unsigned>(rest);
    assert(second && *second == 7);
}
```

Decoding a prefix leaves the suffix unexamined. When reading prefixes in a
loop, check that each iteration consumes bytes. An empty tuple can succeed
without consuming any.

A failed decode discards its local value and reports the status and
[cursor position](status_errors.md#decoder-position). A header descriptor
can consume the entire input even when its payload is missing.
Use [item validation](traversal.md) to check structure and text.

### Fixed storage

Each write to a fixed array or span starts at offset zero. Pass only the
written bytes to the decoder.

```cpp
#include <cbor_tags/cbor_message.h>
#include <cbor_tags/codec/unique_ptr.h>

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

int main() {
    using namespace cbor::tags;

    std::array<std::byte, 8> storage{};
    auto number = std::make_unique<std::uint16_t>(42);
    const auto written = encode_to<codec::unique_ptr>(storage, number);
    if (!written) return 1;

    // Exclude the unused capacity from the exact decode.
    const auto input = std::span{storage}.first(*written);
    const auto decoded = decode_from<std::unique_ptr<std::uint8_t>, codec::unique_ptr>(
        input, strict_integer_decoder_options{});
    if (!decoded) return 2;
    assert(*decoded && **decoded == 42);
}
```

### Storage and options

| Call | Result |
| --- | --- |
| `encode_to(buffer, values...)` | `expected<std::size_t, status_code>` |
| `decode_from<T>(input)` | `expected<T, decode_error>` |
| `decode_prefix<T>(input)` | `expected<decoded_prefix<T>, decode_error>` |

Growable buffers append. The output must support [byte counts](#return-byte-counts).
A failed write can leave partial output. [Segmented output](experimental_ranges.md#segmented-output)
can borrow payloads. Keep them alive and unchanged until written or flattened.

Pass codecs as template arguments. The decoder accepts options as a final
argument. Byte-count and consumed-byte options leave the helper result
types unchanged. The encoder treats every argument after the buffer as a
value to encode. Select [encoder options](#return-byte-counts) on the factory.

Both decode helpers take an lvalue input, which may be const. Keep the input
and its storage alive and stable while using borrowed fields.

The decoded type must be unqualified, default-initializable and
move-constructible. The
[destination rules](decoder_resource_limits.md#decoder-contract) apply to
default member initializers. Use the ordinary decoder to supply your own
destination, allocator, runtime bounds or fixed storage.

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

If `strict_integer_decode` is omitted, the decoder permits integer
narrowing. If `check_input_output_aliasing` is omitted, runtime alias
checks remain enabled.
