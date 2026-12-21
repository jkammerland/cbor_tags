# Experimental CWT fields

Send an issuer and an optional role; receive only the issuer as a borrowed string ([example 30](../examples/30_experimental_cwt_fields.cpp)).

```cpp
#include <cassert>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/cwt.h>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/**
 * claims = { 1: tstr, ? "role": tstr }
 */
int main() {
    using namespace cbor::tags;

    // Experimental: the sender selects the fields it wants to transmit.
    std::string issuer = "device.example";
    std::optional<std::string> role = "reader";
    auto source = cwt::fields(cwt::field<1>(issuer), cwt::field<"role">(role));

    std::vector<std::byte> buffer;

    auto encoder = make_encoder<codec::cwt>(buffer);
    if (!encoder(source)) {
        return 1;
    }

    // The receiver selects its layout and borrows the text from the buffer.
    std::string_view received_issuer;
    auto destination = cwt::fields(cwt::field<1>(received_issuer));

    auto decoder = make_decoder<codec::cwt>(buffer);
    if (!decoder(destination)) {
        return 1;
    }

    assert(received_issuer == issuer);
}
```

## Field rules

| Choice | Behavior |
|---|---|
| Plain destination | Its label must be present. Owning strings and containers that support replacement with the same allocator and container settings receive new contents when that field decodes successfully. Fixed-capacity containers and associative containers with separate storage allocators decode in place. |
| Optional destination | A present value decodes as the underlying type. A missing label clears the optional only after the whole map decodes successfully. |
| Unknown label | Its value is skipped and omitted on re-encoding. |
| Duplicate label | Rejected, including unknown input labels; duplicate schema labels fail compilation. |
| Nested field groups | Flatten into one map. |
| Decode failure | Failure is terminal. Bound fields may already have changed. The decoder does not rewind or roll back those changes. |
| Borrowed text | Keep the input buffer alive and unchanged. |

Keep the referenced variables alive while using the field group. Owning destinations support noncontiguous input.

Each present field must encode and decode exactly one CBOR item. This rule
applies to the underlying type of an optional field. An empty aggregate needs
a codec or an ordinary encode/decode customization that supplies that item.
See [custom headers](cwt_headers.md) for a complete application type.
