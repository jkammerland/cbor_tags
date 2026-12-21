# Schema-bound tagged byte strings (`codec::custom_1`)

Use `codec::custom_1` when the sender and receiver share a C++ schema.
The tag identifies the schema. A generic CBOR decoder sees a tag around a
definite-length byte string, written as `#6.<tag>(bstr)` in CDDL. To recover
individual fields from those bytes, the receiver needs the schema.

For a type whose fields should remain visible to a generic CBOR decoder,
use ordinary CBOR or define an [application codec](codec_extensions.md#codec-mixins).

## Usage

```cpp
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_lazy_tags.h>
#include <cbor_tags/codec/custom_1.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct Message {
    static constexpr std::uint64_t cbor_tag = 1001;

    std::uint16_t id{};
    std::string   label;
};

using namespace cbor::tags;
namespace cc1 = cbor::tags::custom_1;

int main() {
    Message message{.id = 7, .label = "ready"};
    std::vector<std::byte> out;
    auto enc = make_encoder<codec::custom_1>(out);
    if (!enc(cc1::as_ref(message))) return 1;

    Message decoded{};
    auto dec = make_decoder<codec::custom_1>(out);
    if (!dec(cc1::as_ref(decoded))) return 2;
    return decoded.id == message.id && decoded.label == message.label ? 0 : 3;
}
```

`as_ref(value)` uses the tag declared by the type. To supply the tag at
the call site, pass it as the first argument to `as_ref`. For example,
the encoding step above can also use this form.

```cpp
if (!enc(cc1::as_ref(static_tag<1001>{}, message))) return 1;
```

## Lazy Tag Payloads

Use `as_ref` to decode a complete tagged item. With
[lazy tag scanning](experimental_ranges.md#lazy-tag-scanning), the match
already identifies the outer tag. Use `as_payload` to read the byte string
starting at its header.

For example, replace the decoding step in `main` with this check for the
single message. Each call on `read` starts at the same byte-string header.

```cpp
auto matches = find_tags<1001>(out);
auto it = matches.begin();
if (it == matches.end()) return matches.failed() ? 2 : 3;

Message decoded{};
auto read = it->make_decoder<codec::custom_1>();
if (!read(cc1::as_payload(decoded))) return 4;
if (decoded.id != message.id || decoded.label != message.label) return 5;

++it;
return it == matches.end() && !matches.failed() ? 0 : 6;
```

To decode directly through the match, replace the two lines that create and
call `read` with a named wrapper.

```cpp
auto payload = cc1::as_payload(decoded);
if (!it->decode<codec::custom_1>(payload)) return 4;
```

## Payload Rules

- Integral values, enums, and floats are encoded in fixed-width little-endian
  form.
- `bool` uses one byte: `0` or `1`.
- Text strings, byte strings, variable-size ranges, and maps use a varuint
  length followed by their elements or bytes.
- Contiguous ranges and fixed arrays of unsigned integers and floating-point
  values are bulk-copied on little-endian hosts. `bool` is intentionally
  excluded so decode still rejects bytes other than `0` and `1`. The wire shape
  is the same as the element-by-element encoding.
- Text strings include `std::basic_string` and `std::basic_string_view` with
  char-like value types, including `std::pmr::string`.
- `std::array` stores its elements directly; its length is part of the C++
  schema, not the payload.
- Dynamically sized ranges and maps require each element or key/value pair to
  consume payload bytes. Zero-width values (for example `std::nullptr_t`, or
  an aggregate made only of tag metadata) are therefore supported only in a
  fixed-cardinality destination such as `std::array` or a fixed-extent
  `std::span<T, N>`. A dynamic-extent `std::span<T>` is rejected for this
  case, even when its runtime size is known.
- `std::optional<T>` uses a one-byte presence marker followed by `T` when set.
- `std::variant<...>` stores the selected alternative index followed by that
  alternative.
- Aggregates and tuple-like values are encoded as fields in schema order, with
  no field names or CBOR array wrapper inside the payload.

This means the decoded C++ type must match the schema used for encoding. The
codec validates the outer tag, the byte-string wrapper, trailing payload bytes,
incomplete input, and malformed scalar/schema markers, but it does not carry
field names or generic type descriptors inside the payload.

## Borrowed Views

Decoded `std::string_view`, `std::span<const std::byte>`, and nested structures
containing those views borrow from the byte-string payload. They require a
contiguous input buffer. When the decoder input is non-contiguous, decode into
owning types such as `std::string` and `std::vector<std::byte>` instead.

Borrowed views point into the input buffer. Destroying, mutating, or reallocating
that buffer invalidates the decoded views.

For a writable span such as `std::span<int>`, supply storage for exactly the
encoded element count. The decoder writes into that storage and returns
`status_code::unexpected_group_size` if the counts differ. For a span inside
a variant, initialize the destination with the matching alternative and span
before decoding.

## Segmented Encoding

The byte-string header must include the payload length. `codec::custom_1`
encodes the source in one pass into scratch storage, measures the result,
then writes the tag, byte-string header and payload. Use `byte_segments`
to send the result without first combining the segments into one buffer.

```cpp
#include <cbor_tags/cbor_segments.h>

#include <sys/uio.h> // POSIX iovec

byte_segments segments;
auto enc = make_encoder<codec::custom_1>(segments);

if (!enc(cc1::as_ref(static_tag<1001>{}, message))) return 1;

std::vector<iovec> iovecs;
iovecs.reserve(segments.size());

for (const auto& segment : segments) {
    auto bytes = segment.bytes();
    iovecs.push_back(iovec{
        .iov_base = const_cast<std::byte*>(bytes.data()),
        .iov_len  = bytes.size(),
    });
}
```

The ordinary encoder gives the output ownership of the segments. If the
source storage stays alive and unchanged through the I/O operation, use
`encode_borrowed_segments(...)` to borrow contiguous payload fields.

```cpp
std::vector<float> samples = load_samples();

auto segments = cc1::encode_borrowed_segments(static_tag<1001>{}, samples);

// segments may contain borrowed spans into samples; keep samples alive until
// the write operation has consumed the segments.
```

## Known Limitations

- Variable-size ranges with zero-width elements, such as
  `std::vector<std::nullptr_t>`, are unsupported. Use a fixed-extent
  `std::span` or `std::array` when the schema must carry such elements; a fixed
  extent bounds decoding even though each element has no payload bytes.
- `as_ref(...)` stores a reference and encoding observes the value
  through a `const` view. Input ranges that can only be iterated through a
  non-`const` `begin()` still need to be materialized or wrapped before
  encoding.
- Encoding needs scratch storage for the payload before the outer byte-string
  header can be written. Appendable allocator-aware output buffers use the same
  allocator for that scratch storage when possible; fixed-size and custom
  segment outputs may still allocate through the library's default segment
  storage.
- Decoding from non-contiguous CBOR input copies the byte-string payload into a
  temporary `std::vector<std::byte>` before payload decoding. That scratch
  allocation is bounded by the outer byte-string payload size, but it is not
  allocated from the target object's PMR resource.
- Leading `dynamic_tag` fields are tag metadata and are not stored again inside
  payload fields. Decoding preserves them when the destination object already
  carries the expected tag, but newly materialized range or map elements cannot
  infer per-element dynamic tag values from the payload.
- `std::variant` alternatives do not currently receive parent PMR allocator
  context. This matches the main decoder limitation; avoid PMR alternatives
  inside variants when allocator containment matters, or decode that branch
  explicitly.
- Non-default-constructible `std::variant` alternatives can be decoded only when
  the destination variant is already seeded with the same selected index, giving
  the codec an existing value to copy and update. Duplicate alternative types
  are supported because decode emplaces by stored index.
- Additional opt-in codecs passed beside `codec::custom_1` compose at the outer
  CBOR level. Payload fields use this codec's schema-bound payload
  rules, not the normal extension dispatch path.
