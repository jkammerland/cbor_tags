#include "test_util.h"

#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec/typed_array.h>
#include <cstdint>
#include <vector>

namespace {
namespace ct = cbor::tags;
namespace ta = ct::rfc8746;

// Const descriptors can still expose writable elements and ordered append.
struct append_destination {
    std::vector<std::uint16_t> &values;

    auto begin() const { return values.begin(); }
    auto end() const { return values.end(); }
    void clear() const { values.clear(); }
    void push_back(std::uint16_t value) const { values.push_back(value); }
    void resize(std::size_t count) { values.resize(count); }
};

struct ambiguous_resize_destination : append_destination {
    using append_destination::resize;

    void resize(std::size_t count, std::uint16_t value = 0) { values.resize(count, value); }
};

// Only the narrow overload is callable on a const descriptor.
struct mixed_resize_destination : append_destination {
    using append_destination::resize;
    mutable std::size_t narrow_calls{};

    void resize(std::uint8_t count) const {
        ++narrow_calls;
        values.resize(count);
    }
};

template <ta::typed_array_byte_order Order, typename Destination>
void check_destination(Destination &destination, const std::vector<std::uint16_t> &sent = {1, 257, 65535}) {
    std::vector<std::byte> wire;
    REQUIRE(ct::make_encoder<ct::codec::typed_array>(wire)(ta::typed_array<std::uint16_t, Order>{sent}));

    auto wrapped = [&] {
        if constexpr (Order == ta::typed_array_byte_order::big)
            return ta::as_typed_array_be(destination);
        else
            return ta::as_typed_array(destination);
    }();

    destination.values = {91, 92};
    REQUIRE(ct::make_decoder<ct::codec::typed_array>(wire)(wrapped));
    CHECK(destination.values == sent);

    destination.values = {93, 94};
    auto decoder       = ct::make_resumable_decoder<ct::codec::typed_array>(wire);
    auto operation     = decoder(wrapped);
    REQUIRE(operation.result());
    CHECK(destination.values == sent);
}
} // namespace

TEST_SUITE("roundtrip/typed_array_destinations") {
    TEST_CASE("const append descriptors decode when resize needs a mutable receiver") {
        std::vector<std::uint16_t> values;
        const append_destination   destination{values};
        check_destination<ta::typed_array_byte_order::little>(destination);
        check_destination<ta::typed_array_byte_order::big>(destination);
    }

    TEST_CASE("const append descriptors bypass a narrow resize even when a mutable count overload exists") {
        std::vector<std::uint16_t> sent(257);
        for (std::size_t i = 0; i < sent.size(); ++i)
            sent[i] = static_cast<std::uint16_t>(i + 1);

        std::vector<std::uint16_t>     values;
        const mixed_resize_destination destination{{values}};
        check_destination<ta::typed_array_byte_order::little>(destination, sent);
        check_destination<ta::typed_array_byte_order::big>(destination, sent);
        CHECK_EQ(destination.narrow_calls, 0U);
    }

    TEST_CASE("append descriptors decode when resize overloads are ambiguous") {
        std::vector<std::uint16_t>   values;
        ambiguous_resize_destination destination{{values}};
        check_destination<ta::typed_array_byte_order::little>(destination);
        check_destination<ta::typed_array_byte_order::big>(destination);
    }
}
