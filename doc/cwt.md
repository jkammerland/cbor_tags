# CWT and COSE

A CBOR Web Token (CWT) carries claims such as an issuer, subject and expiry.
CBOR Object Signing and Encryption (COSE) provides structures for protecting
those claims.

CWT and COSE models and codecs are experimental.

## Encode and decode claims

```cpp
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/cwt.h>

#include <cstddef>
#include <cstdint>
#include <vector>

using namespace cbor::tags;

int main() {
    cwt::claims_set claims{
        .issuer = "coap://as.example.com",
        .subject = "erikw",
        .expiration = std::int64_t{1444064944},
    };

    // The encoded claims will become the payload of a COSE message.
    std::vector<std::byte> buffer;
    auto encoder = make_encoder<codec::cwt>(buffer);
    if (!encoder(claims)) return 1;

    cwt::claims_set received;
    auto decoder = make_decoder<codec::cwt>(buffer);
    if (!decoder(received) || decoder.tell() != buffer.end()) return 2;
    return received.subject == claims.subject ? 0 : 3;
}
```

Select `codec::cwt` on both sides, as in [example 23](../examples/23_experimental_cwt_claims.cpp).
For one claims map per buffer, the [message helpers](options.md#message-helpers)
in `<cbor_tags/cbor_message.h>` accept the same codec.

```cpp
std::vector<std::byte> buffer;
const auto written = encode_to<codec::cwt>(buffer, claims);
if (!written) return 1;

const auto received = decode_from<cwt::claims_set, codec::cwt>(buffer);
if (!received) return 2;
```

Claims use the integer labels in [RFC 8392 §3.1](https://www.rfc-editor.org/rfc/rfc8392.html#section-3.1).
Encoding claims alone does not sign them. The application validates issuer,
audience and time constraints after signature verification.

`claims_set::audience` is `std::optional<cwt::audience_claim>`; the variant
holds one string or a vector of strings. Empty arrays are accepted.

```cpp
claims.audience = cwt::audience_claim{std::string{"coap://light.example.com"}};
claims.audience = cwt::audience_claim{
    std::vector<std::string>{"coap://light.example.com", "coap://sensor.example.com"}};
```

## Borrowed models and application layouts

| Owning model | Borrowed model |
| --- | --- |
| `claims_set` | `claims_view` |
| `header_map` | `header_map_view` |
| `cose_signature` | `cose_signature_view` |
| `cose_sign` | `cose_sign_view` |
| `cose_sign1` | `cose_sign1_view` |
| `sig_structure` | `sig_structure_view` |

Views use `std::string_view` and `std::span<const std::byte>` for text and byte
payloads. Scalars are copied; vectors hold descriptors such as signatures and
critical labels and may allocate. `claims_view::audience` is an optional
`audience_view`: one `std::string_view` or a vector of them. `as_view` preserves
that shape and borrows each audience string. `as_view(value)` creates a view of
an existing object; temporary objects are rejected. Keep the owner alive and its
referenced storage stable until all views are finished.

Application types can use any field names and nesting. Refer to the required
fields through a claims view:

```cpp
struct application_token {
    struct identity {
        std::string provider;
        std::string user;
    } identity;
    std::int64_t deadline;
};

// Keep the application data alive while its text is borrowed.
application_token token{
    .identity = {.provider = "provider", .user = "alice"},
    .deadline = 1444064944,
};

// Borrow the two strings and copy the integer deadline.
cwt::claims_view claims{
    .issuer = token.identity.provider,
    .subject = token.identity.user,
    .expiration = token.deadline,
};

std::vector<std::byte> buffer;
auto encoder = make_encoder<codec::cwt>(buffer);
if (!encoder(claims)) return 1;

// The receiver borrows the strings from buffer, independently of token.
cwt::claims_view decoded;
auto decoder = make_decoder<codec::cwt>(buffer);
if (!decoder(decoded) || decoder.tell() != buffer.end()) return 2;
```

Keep `buffer` alive and unchanged while using `decoded`.

Borrowed decoding accepts definite text/byte fields within definite or indefinite
claim maps and COSE messages. Fragmented indefinite text/bytes require an owning
model; a single view cannot represent their separate chunks. Noncontiguous input
returns `contiguous_view_on_non_contiguous_data`.

For protected headers, include `<cbor_tags/cwt/cwt.h>` and choose the destination the same way.

```cpp
cwt::header_map_view headers;
auto result = cwt::decode_protected_header(message.protected_header, headers);
```

The input must be a named buffer whose storage remains valid while its views are
used. Empty protected bytes produce an empty map, and `encode_protected_header`
writes no bytes for a header without selected fields. The helper rejects trailing
bytes and replaces the destination only on success. Use `header_map` as the
destination to copy the fields instead, or keep the existing owning-result
`decode_protected_header(bytes)` convenience.

Decode an envelope view first, verify its original bytes with the receiver's
external AAD, then decode claims from its payload and apply application policy.
`verify_sign1` and `verify_sign` consume borrowed signature input without combining
it into a temporary byte buffer. They may still allocate parsed header metadata
and segment descriptors. A key ID can select a candidate trusted key; parsing it
does not authenticate the message.

Verification requires a protected `alg` equal to the selected backend's algorithm.
For COSE_Sign, each verified signer must carry it; the shared body must not.
An application that independently authenticates its algorithm choice can use
`implicit_algorithm_profile`, which requires `alg` to be absent:

```cpp
auto result = cwt::verify_sign1<Backend>(key, message, cwt::implicit_algorithm_profile);
```

[Example 27](../examples/27_experimental_cwt_custom_types.cpp) defines ordinary
application `encode` and `decode` functions. The sender owns its text; the
receiver chooses different field names and `std::string_view`. Its decoder
requires the application's subject and integer expiry before assigning the
result, and consumes the claims map through the existing CWT codec. The decoder
forwards its destination to `decode`, hence the `received_claims&&` parameter. Custom
schemas can instead use the normal codec customization mechanisms.

## Build

```cmake
target_link_libraries(app PRIVATE cbor::cwt) # header-only, crypto-free
```

`-DCBOR_TAGS_STL_ONLY=ON` selects C++26 standard-library facilities without
public third-party dependencies. Conan's aggregate target is `cbor::all`.

`as_cwt`, `as_cose_sign1` and `as_cose_sign` add tags 61, 18 and 98.

## Decode and validation rules

- Claim maps and COSE messages accept definite or indefinite lengths. Messages
  require exact field counts and closing breaks; `COSE_Sign` requires at least
  one signature. `Sig_structure` encoding uses definite arrays.
- If decoding an owning or borrowed model fails, that model stays unchanged.
  With [`cwt::fields`](cwt_fields.md#field-rules), bound fields may already
  have changed. In both cases, failure is terminal. The decoder does not
  rewind or undo earlier writes.
- Duplicate integer or text claim labels are rejected, including unknown and
  noncanonical spellings. Unknown integer and text claims are consumed and discarded.
- Integer dates must fit `int64_t`; floating dates of any width must be finite.
- Header labels are integers or text and must be unique within each map.
  If present, `crit` must be a nonempty list of distinct labels. It cannot
  include its own label (2). Each listed field must be present in that map
  and selected by the header model.
  `decode_protected_header` rejects trailing bytes.

## Signing and verification

By default, verification accepts only `alg` (1) and `kid` (4) as critical
labels. For other selected labels in `crit`, use the
[verification overloads with a callback](cwt_headers.md#verification-rules).

See [COSE signing and verification](cose_signing.md) for the backend contract and
signing policy. The optional [OpenSSL ESP256 backend](cwt_openssl.md) provides
a first-party implementation.
