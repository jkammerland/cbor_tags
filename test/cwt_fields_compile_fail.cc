#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/cwt.h>
#include <cbor_tags/cwt/fields.h>
#include <optional>
#include <vector>

using namespace cbor::tags;

int main() {
#if defined(CWT_FIELDS_EMPTY_ENCODER) || defined(CWT_FIELDS_EMPTY_DECODER)
    struct empty {
    } value;
#elif defined(CWT_FIELDS_OPTIONAL_EMPTY_ENCODER) || defined(CWT_FIELDS_OPTIONAL_EMPTY_DECODER)
    struct empty {};
    std::optional<empty> value{std::in_place};
#elif defined(CWT_FIELDS_NAMED_EMPTY_ENCODER) || defined(CWT_FIELDS_NAMED_EMPTY_DECODER)
    struct empty {};
    struct record {
        empty member;
    } object;
    auto value = as_named_map{object};
#elif defined(CWT_FIELDS_ARRAY_HEADER_ENCODER) || defined(CWT_FIELDS_ARRAY_HEADER_DECODER)
    as_array value{1};
#elif defined(CWT_FIELDS_WRAPPED_EMPTY_ENCODER) || defined(CWT_FIELDS_WRAPPED_EMPTY_DECODER)
    struct empty {
    } child;
    auto value = wrap_as_array{child};
#else
    int value{};
#endif

#if defined(CWT_FIELDS_DUPLICATE)
    auto map = cwt::fields(cwt::field<1>(value), cwt::fields(cwt::field<1U>(value)));
#elif defined(CWT_FIELDS_TEMPORARY)
    auto map = cwt::fields(cwt::field<1>(42));
#elif defined(CWT_FIELDS_BOOLEAN)
    auto map = cwt::fields(cwt::field<true>(value));
#else
    auto                   map = cwt::fields(cwt::field<1>(value));
    std::vector<std::byte> buffer;
#if defined(CWT_FIELDS_MISSING_ENCODER)
    make_encoder(buffer)(map);
#elif defined(CWT_FIELDS_MISSING_DECODER)
    make_decoder(buffer)(map);
#elif defined(CWT_FIELDS_EMPTY_ENCODER) || defined(CWT_FIELDS_OPTIONAL_EMPTY_ENCODER) || defined(CWT_FIELDS_ARRAY_HEADER_ENCODER) ||       \
    defined(CWT_FIELDS_WRAPPED_EMPTY_ENCODER) || defined(CWT_FIELDS_NAMED_EMPTY_ENCODER)
    make_encoder<codec::cwt>(buffer)(map);
#elif defined(CWT_FIELDS_EMPTY_DECODER) || defined(CWT_FIELDS_OPTIONAL_EMPTY_DECODER) || defined(CWT_FIELDS_ARRAY_HEADER_DECODER) ||       \
    defined(CWT_FIELDS_WRAPPED_EMPTY_DECODER) || defined(CWT_FIELDS_NAMED_EMPTY_DECODER)
    make_decoder<codec::cwt>(buffer)(map);
#else
#error Select a compile-failure case.
#endif
#endif
}
