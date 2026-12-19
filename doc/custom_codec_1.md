# Custom Codec 1

`codec::custom_1` is an opt-in codec for cases where both sides already
share the C++ schema and do not need normal self-describing CBOR fields inside
the tagged payload.

The outer value is still CBOR:

```text
#6.<tag>(bstr)
```

The byte-string payload is a schema-bound format. It is not standalone CBOR, and
a generic CBOR decoder can only see the tag and opaque definite-length byte
string.

Use the normal CBOR codec when data should remain self-describing. Use this
codec when the tag identifies the schema and generic field inspection is not
required.

> [!TIP]
> You may implement any codec in a similar way by making your own extension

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

std::vector<std::byte> out;

using namespace cbor::tags;
namespace cc1 = cbor::tags::custom_1;

Message message{.id = 7, .label = "ready"};
auto enc = make_encoder<codec::custom_1>(out);
auto encode_result = enc(cc1::as_ref(message));

Message decoded{};
auto dec = make_decoder<codec::custom_1>(out);
auto decode_result = dec(cc1::as_ref(decoded));
```

`as_ref(value)` requires the type to provide a CBOR tag, using the same tag
mechanisms as normal tagged values. If the tag should be supplied at the call
site, pass it explicitly:

```cpp
if (!enc(cc1::as_ref(static_tag<1001>{}, message))) return 1;
```

## Lazy Tag Payloads

`find_tags` matches the outer CBOR tag and exposes only the tag payload. For
`codec::custom_1` values, that payload is the definite-length byte string, not the
whole `#6.<tag>(bstr)` envelope. Decode it with `as_payload`.
The payload decoder object also accepts the wrapper directly, so either form can
decode the current match:

```cpp
auto matches = find_tags<1001>(out);
auto it      = matches.begin();

if (it != matches.end()) {
    Message decoded_from_match{};
    auto    payload_ref = cc1::as_payload(decoded_from_match);
    auto    ok          = it->decode<codec::custom_1>(payload_ref);
}

if (it != matches.end()) {
    Message decoded_from_payload{};
    auto    payload_decoder = it->make_decoder<codec::custom_1>();
    auto    ok = payload_decoder(cc1::as_payload(decoded_from_payload));
}

// Exhaust the scanner before using failed() for the complete input segment.
for (; it != matches.end(); ++it) {}

if (matches.failed()) {
    auto status = matches.status();
}
```

`find_tags` scans incrementally. Advance to `matches.end()` before treating
`failed()` as the status for the complete input segment; stopping after the
first match leaves later malformed or deeply nested data unscanned. Its current
fixed nesting boundary and terminal scanner contract are documented under
[Lazy Tag Scanning](experimental_ranges.md#lazy-tag-scanning).

Use `as_ref(...)` for full buffers that still contain the outer tag. Use
`as_payload(...)` only when the decoder starts at the tag payload bstr,
as lazy tag matches do.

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

`codec::custom_1` has to know the byte-string payload length before it can write
the payload header. The encoder now writes the payload once into scratch storage,
computes that size, then writes the outer tag and byte-string headers before
replaying the payload.

The normal user-facing API stays the same:

```cpp
std::vector<std::byte> out;
auto enc = make_encoder<codec::custom_1>(out);

if (!enc(cc1::as_ref(static_tag<1001>{}, message))) return 1;
```

Using `byte_segments` as the output buffer lets callers write the separate byte
segments without first combining them into one buffer:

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

The wire format is unchanged. For input ranges that the codec already accepts,
encoding now performs one payload pass instead of walking once for sizing and
again for writing.

The normal encoder keeps segment storage owned by the output, so it is safe to
use after the source object goes out of scope. When the source object is known
to outlive the I/O operation, use `encode_borrowed_segments(...)` to let
contiguous payload fields become borrowed segments:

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
