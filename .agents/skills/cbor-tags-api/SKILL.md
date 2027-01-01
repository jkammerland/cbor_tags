---
name: cbor-tags-api
description: Design or revise cbor_tags public APIs, codecs and examples. Use when adding support for a type, changing a message helper or choosing how consumers supply storage.
---

# Start with the caller

Write the smallest call using the existing factories. Compare [basic values](../../../examples/01_basic_values.cpp), [a custom codec](../../../examples/17_custom_codec.cpp) and [CWT claims](../../../examples/23_experimental_cwt_claims.cpp).

- Choose the representation first. Separate arguments form a sequence. An aggregate with several payload fields normally forms an array. A codec can specify a different representation.
- Use [codec extensions](../../../doc/codec_extensions.md) for opt-in mappings. Keep feature types in their own namespace and select the codec on the common factories. A protocol operation such as checking protected header placement can justify a separate function. Selecting a codec or allocating a vector alone does not.
- For a single call, use [`encode_to` and `decode_from`](../../../doc/options.md#message-helpers). Use `decode_prefix` if another value can follow. Use the decoder directly for a caller-provided destination.
- Preserve the ordinary encoder type when counting bytes. Changing its options can silently bypass a custom overload. Check [dispatch and wire bytes](../cbor-tags-wire-review/SKILL.md) before publishing examples.
- Before adding a new public pattern, show the missing use case and get design agreement. When replacing an API, check extension namespaces, unqualified calls, tests, guides and the installed consumer. Flag any released use and its compatibility cost. Keep a compatibility alias only by explicit agreement.

Start a guide with the working factory example. Put shortcuts after it.
Keep calls and type declarations in fenced C++ examples. Use comments to explain
the use case or storage lifetime and assertions to show what the receiver gets.
Compile and run the examples you change.
