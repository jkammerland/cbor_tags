# Status errors

Encoder and decoder call operators are `[[nodiscard]]` and return an expected
result. Check it before reading `.error()`. Use `status_message(code)` for a
diagnostic:

```cpp
#include <cbor_tags/cbor_decoder.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace ct = cbor::tags;

bool read_count(const std::vector<std::byte> &input, std::uint64_t &count) {
    auto decoder = ct::make_decoder(input);
    const auto result = decoder(count);
    if (!result) {
        const ct::decode_error failure{result.error(), decoder.byte_offset()};
        std::cerr << ct::status_message(failure.code)
                  << " (cursor at byte " << failure.byte_offset << ")\n";
        return false;
    }
    return true;
}
```

Handle every failed result. `status_code::error` is the fallback when no more
specific status describes the failure.

## Decoder position

`decoder.byte_offset()` gives the zero-based offset of the next unread byte,
measured from the start of the supplied input across all calls. It reads a
counter in constant time, including for unsized input.
[`decode_from` and `decode_prefix`](options.md#message-helpers) return a
`decode_error` on failure. Its `code` and `byte_offset` fields pair the status
with the cursor position without allocating a message.

On failure the offset records the cursor when the decoder returned. A nested
type mismatch can leave the cursor just past the mismatched header. For a
truncated string, a sized input can reveal the shortage immediately after the
header. An unsized non-contiguous input reaches the end while reading the
available payload.

For [resumable operations](resumable.md#keep-owners-alive),
`operation.committed_bytes()` measures progress committed by that operation.
A failed read may have inspected bytes beyond that point.

## Invalid or incomplete input

`invalid_additional_info` means a CBOR header uses an invalid argument encoding.
`incomplete` means the input ends before the decoder can read the requested value.

```cpp
std::uint64_t value{};

// 0x1c is an integer header with reserved additional information.
const std::vector<std::byte> invalid{std::byte{0x1c}};
auto invalid_decoder = ct::make_decoder(invalid);
const auto invalid_result = invalid_decoder(value);
assert(!invalid_result);
assert(invalid_result.error() == ct::status_code::invalid_additional_info);

// 0x18 is a valid integer header, but its argument byte is missing.
const std::vector<std::byte> truncated{std::byte{0x18}};
auto truncated_decoder = ct::make_decoder(truncated);
const auto truncated_result = truncated_decoder(value);
assert(!truncated_result);
assert(truncated_result.error() == ct::status_code::incomplete);
```

A failed call is terminal for that encoder or decoder instance. Even
`incomplete` requires a fresh decoder with complete input to try again.

## Partial output after failure

Failure can leave a decoded prefix in the destination. Discard failed output
unless its type documents a stronger guarantee. For example, a text string
containing a byte-string chunk returns `malformed_structure`:

```cpp
const std::vector<std::byte> input{
    std::byte{0x7f},                                  // Indefinite text string.
    std::byte{0x62}, std::byte{'o'}, std::byte{'k'},     // Text chunk: "ok".
    std::byte{0x41}, std::byte{0x00},                   // Invalid byte-string chunk.
    std::byte{0xff},                                  // Break.
};
std::string text;
auto decoder = ct::make_decoder(input);
const auto result = decoder(text);
assert(!result);
assert(result.error() == ct::status_code::malformed_structure);
assert(text == "ok"); // Partial output remains after failure.
```

See the [decoder contract](decoder_resource_limits.md#decoder-contract) for
input ownership and destination behavior.

## Other common statuses

| Status | Meaning |
| --- | --- |
| `trailing_input` | [`decode_from<T>`](options.md#message-helpers) found unread bytes after the requested value. |
| `input_output_aliasing` | Detected overlap between input and a mutable text- or byte-string destination. Use separate storage. |
| `unsupported_operation` | The requested operation is unsupported for the selected type, such as `as_indefinite` on an integer. |
| `size_limit_exceeded` | A size falls below its minimum or exceeds its maximum, or nesting exceeds the depth limit. An [indefinite header](decoder_resource_limits.md#header-descriptors) alone also cannot establish a nontrivial size bound. |
| `unexpected_group_size` | An array, map, or payload has the wrong size for a fixed-size destination. |
| `out_of_memory` | Allocation failed or the destination cannot hold the requested size. |
| `no_match_for_tag_on_buffer` | The decoder expected a tag (major type 6) and found another major type. |
| `no_match_for_tag` | The decoder read a tag, but its number did not match the requested tag. |
| Other `no_match_for_*` codes | The input does not match the requested type. |
| `cancelled` | A [resumable operation](resumable.md#await-completion-or-cancel) was cancelled, or destroyed while pending. |
| `capacity_exceeded` | A resumable operation needs more bytes at once than its bounded source or output buffer can hold, as its `at_capacity()` reported. See [reclaiming sources and output buffers](resumable.md#implement-a-reclaiming-source-or-output-buffer). |

On a type or tag mismatch a variant may try another compatible alternative.
Malformed input stops variant decoding. Ordinary decoder calls and
`decode_prefix` leave trailing input unchecked. `decode_from` rejects it.
