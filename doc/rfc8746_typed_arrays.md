# RFC 8746 Typed Arrays

`cbor_tags/codec/typed_array.h` provides an opt-in codec for RFC
8746 typed-array tags. Include the extension and install
`cbor::tags::codec::typed_array` on the encoder or decoder:

```cpp
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/codec/typed_array.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

using namespace cbor::tags;
using namespace cbor::tags::rfc8746;

std::vector<std::int32_t> values{1, -2, 3};
std::vector<std::byte> bytes;

auto enc = make_encoder<cbor::tags::codec::typed_array>(bytes);
if (!enc(as_typed_array(values))) return 1;

typed_array<std::int32_t> decoded;
auto dec = make_decoder<cbor::tags::codec::typed_array>(bytes);
if (!dec(decoded)) return 1;
```

Supported element types:

| C++ type | Byte order | CBOR tag | Type |
|----------|------------|---------:|------|
| `std::uint8_t` | n/a | 64 | `typed_array<std::uint8_t>` |
| `std::uint16_t` | big | 65 | `typed_array_be<std::uint16_t>` |
| `std::uint32_t` | big | 66 | `typed_array_be<std::uint32_t>` |
| `std::uint64_t` | big | 67 | `typed_array_be<std::uint64_t>` |
| `uint8_clamped` | n/a | 68 | `typed_array<uint8_clamped>` |
| `std::uint16_t` | little | 69 | `typed_array<std::uint16_t>` |
| `std::uint32_t` | little | 70 | `typed_array<std::uint32_t>` |
| `std::uint64_t` | little | 71 | `typed_array<std::uint64_t>` |
| `std::int8_t` | n/a | 72 | `typed_array<std::int8_t>` |
| `std::int16_t` | big | 73 | `typed_array_be<std::int16_t>` |
| `std::int32_t` | big | 74 | `typed_array_be<std::int32_t>` |
| `std::int64_t` | big | 75 | `typed_array_be<std::int64_t>` |
| `std::int16_t` | little | 77 | `typed_array<std::int16_t>` |
| `std::int32_t` | little | 78 | `typed_array<std::int32_t>` |
| `std::int64_t` | little | 79 | `typed_array<std::int64_t>` |
| `float16_t` | big | 80 | `typed_array_be<float16_t>` |
| `float` | big | 81 | `typed_array_be<float>` |
| `double` | big | 82 | `typed_array_be<double>` |
| `float128_t` | big | 83 | `typed_array_be<float128_t>` |
| `float16_t` | little | 84 | `typed_array<float16_t>` |
| `float` | little | 85 | `typed_array<float>` |
| `double` | little | 86 | `typed_array<double>` |
| `float128_t` | little | 87 | `typed_array<float128_t>` |

The wire shape is:

```cddl
ta-uint8 = #6.64(bstr)
ta-uint16be = #6.65(bstr)
ta-uint32be = #6.66(bstr)
ta-uint64be = #6.67(bstr)
ta-uint8-clamped = #6.68(bstr)
ta-uint16le = #6.69(bstr)
ta-uint32le = #6.70(bstr)
ta-uint64le = #6.71(bstr)
ta-sint8 = #6.72(bstr)
ta-sint16be = #6.73(bstr)
ta-sint32be = #6.74(bstr)
ta-sint64be = #6.75(bstr)
; reserved: #6.76(bstr)
ta-sint16le = #6.77(bstr)
ta-sint32le = #6.78(bstr)
ta-sint64le = #6.79(bstr)
ta-float16be = #6.80(bstr)
ta-float32be = #6.81(bstr)
ta-float64be = #6.82(bstr)
ta-float128be = #6.83(bstr)
ta-float16le = #6.84(bstr)
ta-float32le = #6.85(bstr)
ta-float64le = #6.86(bstr)
ta-float128le = #6.87(bstr)
homogeneous<array> = #6.41(array)
multi-dim<dim, array> = #6.40([dim, array])
multi-dim-column-major<dim, array> = #6.1040([dim, array])
```

The byte string contains tightly packed element payload bytes in the selected
byte order. `float128_t` is an opaque 16-byte payload holder because C++20 has
no portable IEEE 754 binary128 value type. Its bytes are interpreted as a
native-endian binary128 object representation; `as_typed_array_be()` and
`as_typed_array()` convert that representation to the selected wire byte order.
If you already have preformatted wire-order bytes, emit a tagged byte string
directly instead of wrapping them in `float128_t`.

The structural tags are exposed as fixed-tag wrappers:

```cpp
std::vector<int> values{1, 2, 3};
if (!enc(as_homogeneous_array(values))) return 1; // #6.41(array)

std::vector<std::uint64_t> dimensions{2, 2};
typed_array<std::uint16_t> cells{{1, 2, 3, 4}};
if (!enc(as_multi_dimensional_array(dimensions, cells))) return 1;              // #6.40([dim, array])
if (!enc(as_multi_dimensional_column_major_array(dimensions, cells))) return 1; // #6.1040([dim, array])
```

## Copied And Borrowed Decode Forms

Use `as_typed_array(values)` to encode an existing numeric range:

```cpp
std::vector<double> values{1.0, -2.5};
if (!enc(as_typed_array(values))) return 1;
if (!enc(as_typed_array_be(values))) return 1;
```

The same factories decode into writable storage. Destination containers retain
their allocators; vectors, including those with custom or PMR allocators, reuse
sufficient capacity:

```cpp
std::vector<double> destination;
destination.reserve(1024);

auto dec = make_decoder<cbor::tags::codec::typed_array>(bytes);
auto result = dec(as_bounded_size<0, 1024>(as_typed_array(destination)));
if (!result) {
    // Handle result.error().
    return 1;
}

// destination.size() is the decoded element count.
```

`reserve(1024)` provides reusable storage; it does not impose a 1,024-element
limit. Use static or runtime `as_bounded_size` bounds to limit growth.

Arrays and spans require exactly their current element count, including
dynamic-extent spans:

```cpp
std::array<double, 2> storage{};
auto dec = make_decoder<cbor::tags::codec::typed_array>(bytes);
if (!dec(as_typed_array(std::span{storage}))) return 1;

// Success requires exactly two elements; their values are copied into storage.
// A shorter or longer payload returns unexpected_group_size, leaving it unchanged.
```

Supported ranges model `std::ranges::forward_range` and expose real `T&` or
`const T&` references to a supported scalar element type. Both contiguous and
non-contiguous ranges work; associative, proxy-reference, and value-only ranges
are excluded. Decoding requires writable `T&` elements.

Destinations with `clear()` and ordered append through `push_back()` or
`insert_after()` replace their contents and may grow. These include vector,
deque, list, forward_list, and compatible small-vector types. Other destinations
require an exact element count and are counted first if unsized. This traverses
destination elements, not decoder input.

For destinations with append operations, `max_size()` limits the decoded count
when exposed. Containers exposing both `full()` and `capacity()`, such as
circular buffers, must also fit the count within their capacity. Exceeding
either limit returns `status_code::size_limit_exceeded` before any writes,
preventing circular buffers from overwriting earlier elements.

Use `as_typed_array_be(destination)` for the corresponding big-endian tag. The
factories expect the selected tag; they do not automatically accept either byte
order. On success, destination values have native C++ representation and do not
borrow the encoded input.

Wrappers borrow owning lvalues and reject temporary owners, including const
temporaries. Keep the backing storage alive throughout wrapper use.

The typed-array factories store copyable borrowed views, such as spans and
subranges, by value. These views can be temporaries. A `typed_array_ref<T>`
stores a read-only span over the elements. You can construct it directly from
a temporary span if its backing storage stays valid. For writable destinations,
use the factories. A const `std::span<T>` still exposes writable elements.

`homogeneous_array_ref` and `multi_dimensional_array_ref` store pointers to
the supplied objects. Pass lvalues for the payload and any dimensions, even
when they are views, and keep those objects alive while using the wrapper.

Decode into `typed_array<T>` when you want the result object to store its own
`std::vector<T>` copy of the decoded values:

```cpp
typed_array<double> decoded;
if (!dec(decoded)) return 1;

auto& values = decoded.values();
```

Use `typed_array_be<T>` for big-endian float and double payloads:

```cpp
typed_array_be<double> decoded_be;
if (!dec(decoded_be)) return 1;
```

Decode into `typed_array_view<T>` when you want to keep a view of the encoded
byte string and convert each element to `T` as you iterate:

```cpp
typed_array_view<double> view;
if (!dec(view)) return 1;

for (double value : view.values()) {
    // use value
}
```

`typed_array_view<T>` borrows the encoded payload from the decoder input. Keep
that input alive and do not mutate, reallocate, or otherwise invalidate it while
the view is used. Decode into `typed_array<T>` for owning storage, or call
`view.copy_values()` before releasing the input when values must outlive it.

For big-endian payload views, use `typed_array_view_be<T>`:

```cpp
typed_array_view_be<float> view;
if (!dec(view)) return 1;
```

For non-contiguous input buffers, use `typed_array_view_for<T, Decoder>` so the
view stores the decoder's non-contiguous byte-string view type:

```cpp
auto dec = make_decoder<cbor::tags::codec::typed_array>(input);
typed_array_view_for<std::int32_t, decltype(dec)> view;
if (!dec(view)) return 1;
```

Use `typed_array_view_be_for<T, Decoder>` for non-contiguous big-endian views.
Both aliases also name views for
[resumable decoders](resumable.md#compose-custom-codecs).

### Destination Failures

Failure is terminal; the decoder cannot resume. Unsized non-contiguous input is
consumed once, without a preliminary traversal or reservation based only on its
length header. If input ends before the declared payload is complete, decoding
returns `status_code::incomplete`; only complete elements are written:

| Failure | Destination | Reader |
|---------|-------------|--------|
| Invalid tag/header, element-byte alignment, bounds, exact element count, or `max_size()` | Unchanged | Stops at the failed check; parsed header bytes stay consumed. Checks after a complete payload-length header leave the payload unread. |
| Truncated payload in contiguous or sized input | Unchanged | After the tag and byte-string headers; payload remains unread. |
| Truncated payload in unsized non-contiguous input | A resizable sequence retains completed elements as its new prefix; a fixed-size destination retains an overwritten prefix and its unchanged tail. An incomplete element is never written. | At end of input; returns `status_code::incomplete`. |
| Allocation failure | May retain a decoded prefix | Stops where the failure occurs; returns `status_code::out_of_memory`. |

Use separate decoder input and mutable destination storage, following the
[input/output aliasing contract](decoder_resource_limits.md).
The runtime checks are not general alias analysis. A successful decode consumes
the requested typed-array item and leaves any following CBOR item unread.

## CDDL Rendering

Concise Data Definition Language (CDDL) describes the encoded data structure.

`cddl::schema_to<T>` renders the RFC 8746 wrappers as semantic tags around their
wire payload shape:

```cpp
#include "cbor_tags/extensions/cbor_visualization.h"
#include "cbor_tags/codec/typed_array.h"

#include <fmt/format.h>

fmt::memory_buffer schema;
cddl::schema_to<typed_array<std::int32_t>>(schema);
// root = #6.78(bstr)

fmt::memory_buffer schema_be;
cddl::schema_to<typed_array_be<double>>(schema_be);
// root = #6.82(bstr)
```

`bounded_size<T, Min, Max>` is supported for scalar typed-array wrappers. `Min`
and `Max` are element counts in C++ code, while generated CDDL uses byte counts
because the RFC 8746 payload is a byte string:

```cpp
namespace ct = cbor::tags;
namespace cddl = ct::cddl;
namespace rfc8746 = cbor::tags::rfc8746;

std::vector<std::int32_t> values{1, 2, 3};
if (!enc(ct::as_bounded_size<1, 3>(rfc8746::as_typed_array(values)))) return 1;

using bounded_samples = ct::bounded_size<rfc8746::typed_array<std::int32_t>, 1, 3>;
cddl::schema_to<bounded_samples>(schema);
// root = #6.78(bstr .size (4..12))
```

Use runtime bounds when the element limit comes from application configuration:

```cpp
std::size_t max_samples = configured_sample_limit();
std::vector<std::int32_t> values{1, 2, 3};
std::vector<std::byte> bytes;

auto enc = make_encoder<codec::typed_array>(bytes);
if (!enc(as_bounded_size(as_typed_array(values), 1, max_samples))) return 1;

typed_array<std::int32_t> decoded;
auto dec = make_decoder<codec::typed_array>(bytes);
if (!dec(as_bounded_size(decoded, 1, max_samples))) return 1;
```

All scalar typed-array forms support static and runtime bounds for their
supported encode/decode operations. Bounds count elements. Decode checks bounds
and element alignment before changing destination storage or assigning a view;
fixed-size destinations still require an exact count.

`dynamic_bounded_size<T>` cannot be rendered as type-based CDDL because its
limits belong to an object, not its type. Use `bounded_size<T, Min, Max>` when
the typed-array limit is part of the schema.

`bounded_size` around any scalar typed-array wrapper renders bounded CDDL.

Structural wrappers render their actual encoded payload:

```cpp
fmt::memory_buffer homogeneous_schema;
cddl::schema_to<homogeneous_array<std::vector<int>>>(homogeneous_schema);
// root = #6.41([* int])

using matrix = multi_dimensional_array<
    std::vector<std::uint64_t>,
    typed_array<std::uint16_t>>;

fmt::memory_buffer matrix_schema;
cddl::schema_to<matrix>(matrix_schema);
// root = #6.40([[* uint], #6.69(bstr)])
```

The structural wrappers are shape wrappers, not full semantic validators.
`homogeneous_array<T>` requires `T` to encode as a CBOR array, and
`multi_dimensional_array<Dimensions, T>` requires unsigned-integer array
dimensions plus an array, typed-array, or homogeneous-array payload.
Multi-dimensional encode/decode rejects zero-valued dimensions and checks
dimension/product consistency when the payload element count is available from
the C++ type. An empty dimension sequence is accepted as rank zero when the
payload element count is one.

The generated scalar typed-array CDDL uses the RFC data-model spelling
`#6.N(bstr)`. The decoder accepts definite-length byte strings for typed-array
payloads and rejects indefinite-length byte strings. Bounded scalar typed-array
CDDL constrains the byte-string payload length; for multi-byte element types,
the compact `.size (min..max)` interval can still admit byte lengths that are
not a whole number of elements. Runtime decode validates the payload byte length
before storing decoded values or creating a borrowed view, and still rejects
payload lengths that are not element-aligned.

`bounded_size` support for `homogeneous_array` and `multi_dimensional_array`
wrappers is intentionally deferred. Their payload validation includes additional
shape rules, so they should get separate bounds semantics rather than inheriting
the scalar typed-array byte-string rule.

## Segmented Output

For segmented output buffers, the extension can emit tag and payload segments
directly:

```cpp
auto borrowed = encode_typed_array_borrowed_segments(std::span<const std::int32_t>{values});
auto owned = encode_typed_array_segments_copy(std::span<const std::int32_t>{values});
```

When the requested byte order matches native byte order, the payload segment can
borrow from the input span. On common little-endian hosts this means
`encode_typed_array_borrowed_segments(...)` is zero-copy for the little-endian
tags, while big-endian output should use `encode_typed_array_segments_copy_be(...)`.
The borrowed helpers throw `std::logic_error` when the requested byte order does
not match native byte order because they cannot represent a byte-swapped borrowed
view. Use `encode_typed_array_segments_copy<ByteOrder>(...)` or the `_copy_be`
convenience helper when portable segmented output matters more than zero-copy
borrowing. Choose the explicit borrowed or copy helper to make ownership clear.

## Endian Performance

Prefer the little-endian typed-array tags on little-endian hosts when you control
both sides of the protocol. The little-endian path can copy or borrow the native
payload bytes directly. Big-endian tags are fully supported for interoperability,
but each multi-byte element must be byte-swapped on little-endian machines.

Local Release benchmark, 65,536 elements, Linux x86-64:

| Operation | Little-endian tags | Big-endian tags |
|-----------|-------------------:|----------------:|
| `float` encode | 81.57 GB/s | 16.31 GB/s |
| `double` encode | 70.66 GB/s | 26.36 GB/s |
| `float` decode to `typed_array<T>` | 54.83 GB/s | 17.14 GB/s |
| `double` decode to `typed_array<T>` | 50.36 GB/s | 27.36 GB/s |
| `float` decode `typed_array_view<T>` then `copy_values()` | 21.47 GB/s | 13.30 GB/s |
| `double` decode `typed_array_view<T>` then `copy_values()` | 42.09 GB/s | 26.12 GB/s |

CBOR's scalar integer encoding is optimized for canonical interchange, not raw
numeric lanes: negative integers use major type 1 rather than two's-complement
payload bytes, and multi-byte numeric scalar conventions are network-order
oriented. RFC 8746 typed arrays avoid that per-element scalar overhead. On
little-endian hosts, the little-endian typed-array tags are the high-throughput
choice.

SIMD acceleration for the big-endian conversion path is intentionally left as
future work. The current scalar byteswap path is portable and correct, and users
who control both sides of a protocol should prefer the little-endian tags on
little-endian hosts. If a workload genuinely needs high-throughput big-endian
typed arrays, that SIMD path should be benchmark-driven and architecture-specific.
See [issue #39](https://github.com/jkammerland/cbor_tags/issues/39).

## Variants

`typed_array<T>` and `typed_array_view<T>` are fixed-tag decode targets, so they
can participate in unambiguous `std::variant` decode:

```cpp
using value_type = std::variant<
    typed_array<std::int32_t>, // #6.78
    typed_array<double>,       // #6.86
    typed_array_be<double>,    // #6.82
    static_tag<42>
>;
```

`static_tag<N>` is tag-header-only. It consumes the tag header and leaves the tag
content for the next decode, so use it only when intentionally parsing the tag
content separately.

Variant tag collisions are rejected at compile time when decode is instantiated:

```cpp
using duplicate_static_tag = std::variant<typed_array<std::int32_t>, static_tag<78>>;

duplicate_static_tag value;
auto dec = make_decoder<cbor::tags::codec::typed_array>(bytes);
dec(value); // Error: both alternatives match #6.78.

using catch_all_collision = std::variant<typed_array<std::int32_t>, as_tag_any>;
using duplicate_typed_array_tag = std::variant<typed_array<std::int32_t>, typed_array_view<std::int32_t>>;
```

`typed_array_ref<T>` is an encode-only wrapper and is not a variant decode
target. Writable factory results over contiguous storage can convert to it when
an explicit encode-only type is required.

Writable sequence wrappers are destination adaptors and are not variant
decode targets either; use the owning or view types above as alternatives.
`typed_array_view<T>` is a decode/CDDL view; it can appear as a decoded
multi-dimensional payload type, but encode factories require an encodable
payload such as a CBOR array, `typed_array<T>`, `typed_array_ref<T>`, or
homogeneous array wrapper.

## Support Checklist

- all RFC scalar definite-length byte-string typed-array tags `64..87`, except reserved tag `76`,
- `uint8_clamped` and opaque `float128_t`,
- little-endian and big-endian integer and floating-point arrays,
- `typed_array<T>` value storage and `typed_array_view<T>` borrowed byte views,
- decode into existing resizable sequences or exact-size writable ranges,
- non-contiguous input view aliases,
- borrowed encode wrappers,
- segmented output helpers,
- variant decode by fixed tag with compile-time collision checks,
- structural tags `#6.40`, `#6.41`, and `#6.1040`,
- CDDL rendering for scalar typed arrays and structural wrappers,
- static and runtime element-count bounds for scalar typed arrays.

## Validation

Decode rejects:

- wrong typed-array tags,
- non-byte-string payloads,
- indefinite-length byte strings,
- payload sizes that are not a multiple of `sizeof(T)`,
- truncated byte-string headers or payloads.
