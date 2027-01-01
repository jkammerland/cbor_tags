# cbor_tags examples

Each C++20 program includes its [CDDL schema](#cddl) above `main()`.
[Build and run](#build-and-run) one example or the full set.

## Learning order

### Values and records

| Example | What it shows |
| --- | --- |
| [01 Basic values](01_basic_values.cpp) | Use `make_encoder` and `make_decoder` for five consecutive items. The last, a `std::vector<std::byte>`, encodes as a byte string. |
| [02 Receiver layout](02_receiver_layout.cpp) | Send a `std::string` and receive a `std::string_view`. Keep the encoded buffer alive and unchanged while using the view. |
| [03 Containers](03_containers.cpp) | Encode a `std::vector<int>` as an array and a `std::map` as a map. Decode both in one call. |
| [04 Struct](04_struct.cpp) | By default, multiple fields form an array in declaration order. A single field encodes directly. |
| [05 Tagged struct](05_tagged_struct.cpp) | A static tag identifies the record without adding a field. |
| [06 Optional](06_optional.cpp) | CBOR null clears a previously set optional. |
| [07 Variant](07_variant.cpp) | The CBOR major type selects the alternative. |
| [08 Nested arrays](08_nested_arrays.cpp) | Each inner array can have a different length. |

### Decoding and codecs

| Example | What it shows |
| --- | --- |
| [09 Decode error](09_decode_error.cpp) | Inspect the error when text arrives in place of an integer. |
| [10 Strict integers](10_strict_integer_decoding.cpp) | Reject values outside the destination's range. |
| [11 Indefinite array](11_indefinite_array.cpp) | End an array with a break token when the length is unknown. |
| [12 Array header](12_array_header.cpp) | Check the count before reading individual elements. |
| [13 Item validation](13_item_validation.cpp) | Validate one item and decode the next. |
| [14 Item visitor](14_item_visitor.cpp) | Print value bytes at their nesting depth. |
| [15 Typed arrays](15_typed_array.cpp) | Decode RFC 8746 arrays into owned storage, reusable sequences or exact-size spans. |
| [16 Unique pointers](16_unique_pointer.cpp) | Encode the pointee's value or null. |
| [17 Custom codec](17_custom_codec.cpp) | Require an application tag before decoding a temperature. |
| [18 CDDL schema](18_cddl_schema.cpp) | Generate the schema for the record in example 04. |

### Experimental ranges and views

| Example | What it shows |
| --- | --- |
| [19 Filtered range](19_experimental_ranges.cpp) | Encode a view without collecting the filtered values first. |
| [20 Byte view](20_experimental_byte_view.cpp) | Encoding copies the bytes. The decoded span borrows the payload from the input buffer. |
| [21 Segments](21_experimental_segments.cpp) | Output segments own the headers and borrow the original text and bytes. |
| [22 Forwarding](22_experimental_forward_view.cpp) | Forward an encoded array, including its header, without decoding its elements. |

### Experimental CWT and COSE

| Example | What it shows |
| --- | --- |
| [23 Claims](23_experimental_cwt_claims.cpp) | Encode issuer, subject and expiry under registered integer labels. |
| [24 Crypto backend](24_experimental_cwt_backend.cpp) | Connect an application key and signing backend. |
| [25 Signed token](25_experimental_cwt_token.cpp) | Verify a signature with external authenticated data before checking claims. |
| [26 Multiple signers](26_experimental_cwt_multi_signer.cpp) | Require signatures from two trusted keys. |
| [27 Application types](27_experimental_cwt_custom_types.cpp) | Map owning sender fields to a receiver with borrowed text. |
| [28 Borrowed token](28_experimental_cwt_borrowed_token.cpp) | Sign into caller-owned storage and verify views into the receive buffer. |
| [29 Shared payload](29_experimental_cwt_borrowed_multi_signer.cpp) | Both signers borrow the same payload and use separate signature buffers. |
| [30 Field selection](30_experimental_cwt_fields.cpp) | Select claims by integer or text label. |
| [31 Token type](31_experimental_cwt_type.cpp) | The protected `typ` header identifies the complete COSE object. |
| [32 Header claims](32_experimental_cwt_header_claims.cpp) | Verify the signature before comparing issuer claims in the header and payload. |
| [33 Countersignature](33_experimental_cwt_countersignature.cpp) | Verify both the issuer's signature and the notary's countersignature. |
| [34 Abbreviated countersignature](34_experimental_cwt_abbreviated_countersignature.cpp) | Supply the algorithm and key separately. |
| [35 Countersignature chain](35_experimental_cwt_countersignature_chain.cpp) | Verify each required signature in the chain. |
| [36 Public keys](36_experimental_cwt_public_keys.cpp) | Decode an Ed25519 public key as a view. |
| [37 Confirmation](37_experimental_cwt_confirmation.cpp) | Identify a holder key by ID. Proof of possession is separate. |
| [38 Key thumbprint](38_experimental_cwt_key_thumbprint.cpp) | Hash the required public parameters in deterministic order. |
| [39 Confirmation token](39_experimental_cwt_confirmation_token.cpp) | Verify the token and check the thumbprint before importing the holder's key. |

### Resumable operations

| Example | What it shows |
| --- | --- |
| [40a Truncated record](40_a_resumable.cpp) | A failed ordinary decode is terminal. A resumable decode continues when the missing elements arrive. |
| [40 Input chunks](40_resumable.cpp) | Append borrowed chunks and resume a two-item decode. |
| [41 Bounded output](41_resumable_encoding.cpp) | Expose storage in spans and decode only the committed prefix. |
| [42 Validation](42_resumable_validation.cpp) | Check structure and UTF-8 across chunks and detect a truncated final item. |
| [43 Coroutine](43_resumable_coroutine.cpp) | Completing a decode resumes the waiting consumer inline. |
| [44 Generator](44_resumable_generator.cpp) | Copy each item before requesting the next and check for truncation at end of input. |
| [45 Custom hooks](45_resumable_custom_hook.cpp) | Choose a wire order independent of the struct declaration. |
| [46 Ring buffers](46_resumable_ring.cpp) | Handle short writes with [fixed rings](../doc/resumable.md#reuse-fixed-storage-with-rings). Cancellation can leave a partial message, so resynchronize before continuing. |
| [47 Typed arrays](47_resumable_typed_array.cpp) | Check the bound at the header and decode whole elements as they arrive. A borrowed view waits for the full array. |
| [48 Retry](48_resumable_retry.cpp) | Delegate to the ordinary decoder as bytes arrive, then reject non-finite doubles. |

## CDDL

[Concise Data Definition Language (CDDL)](https://www.rfc-editor.org/rfc/rfc8610.html)
describes the wire format. In example 04, the record is an array containing
an integer and a text string.

```text
record = [int, tstr]
```

## Build and run

From the repository root, build example 01 with CMake 3.23 or newer, Ninja
and a C++20 compiler.

```bash
cmake -S . -B build/examples -G Ninja -DCBOR_TAGS_BUILD_EXAMPLES=ON
cmake --build build/examples --target cbor_tags_example_01_basic_values
./build/examples/examples/cbor_tags_example_01_basic_values
```

For examples 24–26, 28–29, 32–35 and 38–39, install the OpenSSL development
files and add `-DCBOR_TAGS_ENABLE_CWT_OPENSSL=ON` to the configure command.

Build and test all enabled examples.

```bash
cmake --build build/examples --parallel
ctest --test-dir build/examples -L examples --output-on-failure --no-tests=error
```

CMake keeps assertions enabled for examples. When compiling manually, leave
`NDEBUG` undefined. For multi-configuration generators, build with `--config Debug`,
test with `-C Debug` and run the executable from `build/examples/examples/Debug`.
Windows adds `.exe`.
