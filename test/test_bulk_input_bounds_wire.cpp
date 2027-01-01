#include "test_util.h"

#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_resumable_source.h>
#include <cbor_tags/codec/typed_array.h>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <vector>

namespace {
namespace ct = cbor::tags;

template <typename T> void check_bound(std::string_view hex, std::size_t admitted) {
    const auto wire = to_bytes(hex);
    REQUIRE(admitted < wire.size());

    auto       source = ct::make_input_source(wire);
    const auto input  = std::ranges::subrange(source.begin(), std::next(source.begin(), static_cast<std::ptrdiff_t>(admitted)));
    static_assert(!std::ranges::sized_range<decltype(input)>);
    static_assert(ct::detail::HasBulkUnsignedRead<decltype(source)::iterator>);

    const T    initial{std::uint16_t{99}};
    T          value   = initial;
    auto       decoder = ct::make_decoder(input);
    const auto result  = decoder(value);
    REQUIRE_FALSE(result);
    CHECK(result.error() == ct::status_code::incomplete);
    CHECK(value == initial);
    CHECK(decoder.byte_offset() == admitted);
    CHECK(decoder.tell() == input.end());
}
} // namespace

TEST_SUITE("cbor_wire/bulk_input_bounds") {
    TEST_CASE("unsigned argument reads stop at an enclosing unsized end") {
        check_bound<unsigned>("19010209", 2);
        check_bound<unsigned>("1a0102030409", 4);
        check_bound<std::uint64_t>("1b010203040506070809", 8);
    }

    TEST_CASE("floating point reads stop at an enclosing unsized end") {
        check_bound<ct::float16_t>("f93c0009", 2);
        check_bound<float>("fa3f80000009", 4);
        check_bound<double>("fb3ff000000000000009", 8);
    }

    TEST_CASE("typed array lengths cannot read beyond an enclosing unsized end") {
        const auto wire   = to_bytes("d84559000009");
        auto       source = ct::make_input_source(wire);
        const auto input  = std::ranges::subrange(source.begin(), std::next(source.begin(), 4));
        static_assert(!std::ranges::sized_range<decltype(input)>);

        std::vector<std::uint16_t> values{99};
        auto                       decoder = ct::make_decoder<ct::codec::typed_array>(input);
        const auto                 result  = decoder(ct::rfc8746::as_typed_array(values));
        REQUIRE_FALSE(result);
        CHECK(result.error() == ct::status_code::incomplete);
        CHECK(values == std::vector<std::uint16_t>{99});
        CHECK(decoder.byte_offset() == 4);
        CHECK(decoder.tell() == input.end());
    }
}
