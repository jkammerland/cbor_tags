# CBOR Conformance

`cbor_tags` uses the CBOR data model and wire format defined by
[RFC 8949](https://www.rfc-editor.org/rfc/rfc8949.html). Typed decoding
permits some [nonconforming inputs](#intentional-permissive-behavior).

## API Boundaries

A typed decoder reads the requested C++ values and leaves any remaining
bytes unread. For example, on input `82 01 02` (the array `[1, 2]`), the
destination determines how many bytes the decoder consumes.

| Destination | Bytes consumed |
| --- | --- |
| `std::tuple<>` | None |
| [`as_array_any`](decoder_resource_limits.md#header-descriptors) | `82` |
| `std::vector<int>` | `82 01 02` |

After success, the next call starts at the first unread byte. Check for
progress in loops that can decode empty groups. A variadic call can
read several items. A failed call is terminal for that decoder.
See the [decoder contract](decoder_resource_limits.md#decoder-contract)
for input and destination guarantees.

- [`decode_from<T>`](options.md#message-helpers) requires `T` to consume
  the entire input. Even a lone `82` satisfies `decode_from<as_array_any>`.
  `consumed_bytes_decoder_options` returns the bytes read by a successful
  call. Neither adds a structural scan.
- [`walk_item` and `validate_item`](traversal.md) check the structure of
  one complete item and leave any suffix unread. `validate_item` and
  `walk_item` with `strict_validation = true` also reject malformed
  extended-simple encodings and invalid UTF-8. Schemas, tag semantics,
  unique map keys and deterministic encoding require separate checks.
- Decoding [encoded item views](experimental_ranges.md#encoded-item-views),
  calling `validate_item_segments`, and scanning for tags use the library's
  permissive syntax rules to find complete item boundaries. Constructing
  an encoded item, array, or map view directly performs no checks.
- The visualization extension can impose stricter checks to render an
  item. Extension codecs can implement additional RFCs or application
  profiles as documented by each codec.

## Intentional Permissive Behavior

### Extended simple values

The `simple` type represents the complete `std::uint8_t` value space. The core
decoder intentionally accepts the two-byte form `f8 00` through `f8 1f`, and the
encoder emits `f8 18` through `f8 1f` for `simple{24}` through `simple{31}`.
Structural item scanners accept these forms as well.

RFC 8949 Section 3.3 classifies an `f8` initial byte followed by a value below 32
as not well-formed. This library deliberately permits those encodings to preserve
its extended-simple-value model and existing wire compatibility. Applications
that exchange data with strict RFC 8949 implementations must not send
`simple{24}` through `simple{31}` and must not use the core decoder or structural
scanner as a strict well-formedness gate.

Use `validate_item` or strict `walk_item` to reject all `f8 00` through `f8 1f`
forms while retaining the ordinary decoder's existing behavior.

Smart annotation rejects `f8 18` through `f8 1f`. Ordinary annotation and
diagnostic traversal retain the decoder's permissive simple-value behavior.

### Text strings and UTF-8

The core decoder preserves the payload bytes of a CBOR text string and does not
validate that they form UTF-8. This keeps byte handling separate from application
text policy. With `DiagnosticOptions::check_tstr_utf8`, the visualization
extension marks invalid text as `non-utf8(N)`, where `N` is the payload byte
length. This does not reject the item; the corresponding `cborctl diagnostic`
command can print that marker and exit successfully.

Applications that require RFC-valid text strings can use `validate_item` or
strict `walk_item` at their admission boundary, or a codec that enforces that
policy. Validation checks each indefinite string chunk independently; a code
point cannot span chunks.

### Integer conversion

The decoder permits integer narrowing by default. To require the value to fit
the C++ destination type, use
[`strict_integer_decoder_options`](options.md#strict-integer-decode).
This option affects conversion on decode. The CBOR representation stays the same.

### Maps and duplicate keys

Map decoding follows the insertion and duplicate-key behavior of the destination
container. The core decoder does not impose an additional, universal duplicate-key
policy. Applications that require unique keys independently of the destination
type must enforce that profile explicitly.

## Preferred And Deterministic Encoding

The default encoder generally selects compact argument widths for its supported
C++ mappings, but the library does not make a blanket guarantee of RFC 8949
preferred serialization or deterministic encoding. For example, floating-point
width follows the source C++ type, and map order follows the source range or
container.

Protocols that require deterministic CBOR must define and test their own profile,
including key ordering, floating-point representation, duplicate-key handling,
UTF-8 policy, and the permitted simple values.

## Other Standards And Extensions

- CDDL generation follows [RFC 8610](https://www.rfc-editor.org/rfc/rfc8610.html)
  within the documented feature coverage. Generated CDDL can be stricter than
  the default decoder policy; see [CDDL Standard Coverage](cddl_standard_coverage.md).
- RFC 8746 typed arrays are provided by an opt-in codec; see
  [RFC 8746 Typed Arrays](rfc8746_typed_arrays.md).
- Experimental encoded views, range wrappers, lazy tag scanning, and segmented output
  are described in [Experimental Range And Segment APIs](experimental_ranges.md).

Support for a CBOR feature does not imply that every target C++ type accepts it.
The encoder/decoder overload selected by the application's type, options, and
extension codecs defines the effective profile.

## Specification Vectors And Interoperability Tests

`test/test_rfc8949_vectors.cpp` exercises all 81 literal examples from
[RFC 8949 Appendix A](https://www.rfc-editor.org/rfc/rfc8949.html#appendix-A)
in the normal unit suite. Expected values and wire bytes are specified
independently. Bignums are checked as tagged magnitude byte strings, floating
point uses the example's explicit width (including signed zero, infinities and
NaNs), and indefinite containers decode into owning destinations and re-encode
to explicit definite forms. Ordered maps may also change key order. These
checks do not claim arbitrary-precision arithmetic or preservation of an
input's indefinite framing by an ordinary owning C++ destination.

The Ubuntu interoperability job additionally requires nlohmann/json, Glaze, and
Rust cbor-diag. All three backend modes are explicitly `ON`, so a missing
backend is a configuration failure rather than an automatic skip. The existing
STL-only job also runs the full unit suite and its installed-package consumer.
