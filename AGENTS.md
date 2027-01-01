# cbor_tags

- Start with `make_encoder(buffer)` and `make_decoder(buffer)`. The caller chooses and owns the storage.
- Extend serialization through codecs and existing customization points. Avoid feature-specific copies of the serialization API.
- Keep `encode_to(buffer, args...)` and `decode_from<T>(buffer)` consistent with the ordinary codecs. Test equivalent calls against independently specified bytes.
- Get explicit design agreement before introducing a new public API pattern.
- Lead guides with ordinary usage. Keep comments that explain the use case, ownership or wire format.

Use [`$cbor-tags-api`](.agents/skills/cbor-tags-api/SKILL.md) for API and example changes and [`$cbor-tags-wire-review`](.agents/skills/cbor-tags-wire-review/SKILL.md) to review serialization behavior.
