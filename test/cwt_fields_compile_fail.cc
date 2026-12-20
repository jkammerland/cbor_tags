#include <array>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/cwt.h>
#include <cbor_tags/cwt/fields.h>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

using namespace cbor::tags;

template <typename T>
concept HasValues = requires(const T &arg) { arg.values_; };

template <typename Self> struct generic_wrapper {
    template <HasValues T> void encode(const T &) { static_cast<Self &>(*this).encode(1U); }
};

#if defined(CWT_FIELDS_NAMED_EMPTY_ENCODER) || defined(CWT_FIELDS_NAMED_EMPTY_DECODER)
// Let Boost.PFR resolve the field name so only the empty member is invalid.
namespace named_field_test {
struct empty {};
struct record {
    empty member;
};
} // namespace named_field_test
#endif

int main() {
#if defined(CWT_FIELDS_EMPTY_ENCODER) || defined(CWT_FIELDS_EMPTY_DECODER)
    struct empty {
    } value;
#elif defined(CWT_FIELDS_OPTIONAL_EMPTY_ENCODER) || defined(CWT_FIELDS_OPTIONAL_EMPTY_DECODER)
    struct empty {};
    std::optional<empty> value{std::in_place};
#elif defined(CWT_FIELDS_NAMED_EMPTY_ENCODER) || defined(CWT_FIELDS_NAMED_EMPTY_DECODER)
    named_field_test::record object;
    auto                     value = as_named_map{object};
#elif defined(CWT_FIELDS_ARRAY_HEADER_ENCODER) || defined(CWT_FIELDS_ARRAY_HEADER_DECODER)
    as_array value{1};
#elif defined(CWT_FIELDS_ARRAY_RANGE_TAG_ENCODER)
    std::array<static_tag<42>, 1> items{};
    auto                          value = as_array_range(items);
#elif defined(CWT_FIELDS_MAP_RANGE_TAG_KEY_ENCODER)
    std::array<std::pair<static_tag<42>, unsigned>, 1> entries{};
    auto                                               value = as_map_range(entries);
#elif defined(CWT_FIELDS_MAP_RANGE_TAG_VALUE_ENCODER)
    std::array<std::pair<unsigned, static_tag<42>>, 1> entries{};
    auto                                               value = as_map_range(entries);
#elif defined(CWT_FIELDS_NESTED_RANGE_TAG_ENCODER)
    struct projection {
        int            operator()(int &x) const { return x; }
        static_tag<42> operator()(const int &) const { return {}; }
    };
    auto items = as_array_range(std::views::single(4) | std::views::transform(projection{}));
    auto value = wrap_as_array{items};
#elif defined(CWT_FIELDS_WRAPPED_EMPTY_ENCODER) || defined(CWT_FIELDS_WRAPPED_EMPTY_DECODER) ||                                            \
    defined(CWT_FIELDS_WRAPPED_EMPTY_GENERIC_ENCODER)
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
#elif defined(CWT_FIELDS_WRAPPED_EMPTY_GENERIC_ENCODER)
    make_encoder<codec::cwt, generic_wrapper>(buffer)(map);
#elif defined(CWT_FIELDS_NESTED_RANGE_TAG_ENCODER) || defined(CWT_FIELDS_EMPTY_ENCODER) || defined(CWT_FIELDS_OPTIONAL_EMPTY_ENCODER) ||   \
    defined(CWT_FIELDS_ARRAY_HEADER_ENCODER) || defined(CWT_FIELDS_WRAPPED_EMPTY_ENCODER) || defined(CWT_FIELDS_NAMED_EMPTY_ENCODER) ||    \
    defined(CWT_FIELDS_ARRAY_RANGE_TAG_ENCODER) || defined(CWT_FIELDS_MAP_RANGE_TAG_KEY_ENCODER) ||                                        \
    defined(CWT_FIELDS_MAP_RANGE_TAG_VALUE_ENCODER)
    make_encoder<codec::cwt>(buffer)(map);
#elif defined(CWT_FIELDS_EMPTY_DECODER) || defined(CWT_FIELDS_OPTIONAL_EMPTY_DECODER) || defined(CWT_FIELDS_ARRAY_HEADER_DECODER) ||       \
    defined(CWT_FIELDS_WRAPPED_EMPTY_DECODER) || defined(CWT_FIELDS_NAMED_EMPTY_DECODER)
    make_decoder<codec::cwt>(buffer)(map);
#else
#error Select a compile-failure case.
#endif
#endif
}
