---
name: cbor-tags-wire-review
description: Review and regression-test changes to cbor_tags encoders, decoders, message helpers and extensions for wire compatibility, customization dispatch and buffer ownership.
---

# Compare the public calls

Start with the same typed input, storage type and codecs. Compare the ordinary factories to the changed entry point. Check the [testing conventions](../../../doc/testing.md) before adding doctest cases.

- **Dispatch.** Try a two-field aggregate whose encoder writes only the first field. Bind the hook to the concrete type returned by `make_encoder(buffer)`. Also try a generic hook returning `expected<void, status_code>`. Changing options can change the encoder type, select reflection or break the hook's return type.
- **Wire.** Derive bytes from the intended representation. For an unsigned value of 5 with local metadata 17, a hook writing just the value must emit `05`. Assert the bytes independently for both paths in a `*_wire.cpp` suite. Keep decoded-value comparisons in semantic round-trip tests.
- **Storage.** Where supported, start with a nonempty vector and a larger fixed span. Check append versus overwrite, per-call count, the written prefix and failure after partial output. Check which payloads views or segments borrow.
- **Framing.** Try a valid value followed by another item. Verify the ordinary cursor, exact decode error offset and prefix count as applicable. Preserve single-pass decoding on unsized input.
- **Public surface.** Check qualified and unqualified calls with extension types. Argument-dependent lookup can retain a removed helper or install a codec twice. Compare the guide, numbered example and `test_package/test_package.cpp` against the intended interface.

Run the affected cases and confirm they execute. For installed usage run `bash test/offline_package_test.sh` with the package dependencies available. Report the smallest differing call, expected and actual bytes or status, and the test that catches it.
