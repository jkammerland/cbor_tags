#include "test_util.h"

#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ct = cbor::tags;

namespace marker_test {

// Explicit nullptr means undefined. A null denoting an absent optional is
// part of the optional's encoding, independent of this customization.
template <typename Self> struct explicit_tokens : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code decode(std::nullptr_t &) {
        ct::simple token{};
        const auto status = static_cast<Self &>(*this).decode(token);
        if (status != ct::status_code::success)
            return status;
        return token.value == 23 ? ct::status_code::success : ct::status_code::no_match_for_tag_simple_on_buffer;
    }

    // Reject explicit header and delimiter requests so accidental dispatch is visible.
    ct::status_code decode(ct::as_array_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::as_map_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::as_text_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::as_bstr_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::as_tag_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::indefinite_break &) { return ct::status_code::unsupported_operation; }
};

// A container must compile even when its header codec has no retry declaration.
template <typename Self> struct non_retrying_tokens : explicit_tokens<Self> {};

struct reading {
    static constexpr std::uint64_t cbor_tag = 100;
    int                            value{};
    bool                           operator==(const reading &) const = default;
};

struct named_value {
    int x{};
};

} // namespace marker_test

namespace cbor::tags {
template <typename T, typename Self> struct resumable_retry_traits<T, marker_test::explicit_tokens<Self>> {
    static constexpr bool decode = true;
};
} // namespace cbor::tags

namespace {
using marker_test::explicit_tokens;

template <typename T> void check_marker_splits(std::string_view hex, const T &expected, T initial = {}) {
    const auto wire     = to_bytes(hex);
    auto       ordinary = initial;
    REQUIRE(ct::make_decoder<explicit_tokens>(wire)(ordinary));
    CHECK(ordinary == expected);

    for (std::size_t split = 0; split <= wire.size(); ++split) {
        CAPTURE(hex);
        CAPTURE(split);
        auto                                  actual = initial;
        std::list<std::span<const std::byte>> input{std::span{wire}.first(split)};
        auto                                  decoder   = ct::make_resumable_decoder<explicit_tokens>(input);
        auto                                  operation = decoder(actual);
        if (split != wire.size()) {
            REQUIRE_FALSE(operation.done());
            input.emplace_back(std::span{wire}.subspan(split));
            operation.resume();
        }

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        CHECK(actual == expected);
    }
}
} // namespace

TEST_SUITE("cbor_wire/resumable") {
    TEST_CASE("an absent optional consumes null without decoding an explicit nullptr") {
        check_marker_splits<std::optional<int>>("f6", std::nullopt, 42);
        check_marker_splits<std::nullptr_t>("f7", nullptr);
    }

    TEST_CASE("implicit container headers and breaks bypass explicit token codecs") {
        check_marker_splits<std::vector<int>>("8101", {1});
        check_marker_splits<std::map<int, int>>("bf0102ff", {{1, 2}});
        check_marker_splits<std::string>("7f61416142ff", "AB");
        check_marker_splits<std::vector<std::byte>>("5f4101ff", {std::byte{1}});
    }

    TEST_CASE("a split array length commits only when complete") {
        std::vector<std::byte> input   = to_bytes("98");
        auto                   decoder = ct::make_resumable_decoder<marker_test::non_retrying_tokens>(input);
        std::vector<int>       values;
        auto                   operation = decoder(values);
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 0);

        input.push_back(std::byte{24});
        operation.resume();
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 2);

        input.insert(input.end(), 24, std::byte{1});
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(*operation.result() == 26);
        CHECK(values == std::vector<int>(24, 1));
    }

    TEST_CASE("a mismatched container header preserves the ordinary decoder error") {
        auto             input = to_bytes("a0");
        std::vector<int> values;
        const auto       ordinary = ct::make_decoder<explicit_tokens>(input)(values);
        REQUIRE_FALSE(ordinary);
        CHECK(ordinary.error() == ct::status_code::no_match_for_array_on_buffer);

        auto decoder   = ct::make_resumable_decoder<explicit_tokens>(input);
        auto operation = decoder(values);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ordinary.error());
        CHECK(operation.committed_bytes() == 0);
    }

    TEST_CASE("explicit array header requests still select the installed codec") {
        auto             input   = to_bytes("8101");
        auto             decoder = ct::make_resumable_decoder<explicit_tokens>(input);
        ct::as_array_any header{};
        auto             operation = decoder(header);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ct::status_code::unsupported_operation);
        CHECK(operation.committed_bytes() == 0);
    }

    TEST_CASE("variant lookahead does not decode an explicit tag header") {
        using choice = std::variant<marker_test::reading, int>;
        check_marker_splits<choice>("d86407", marker_test::reading{7}, 42);
    }

    TEST_CASE("sink headers and indefinite delimiters bypass explicit token codecs") {
        const auto             wire = to_bytes("9f01ffbf0203ff7f6141ff5f4104ff");
        std::vector<int>       numbers;
        std::string            text;
        std::vector<std::byte> bytes;
        auto                   array = ct::as_array_sink<int>([&](int value) { numbers.push_back(value); });
        auto                   map   = ct::as_map_sink<int, int>([&](int key, int value) { numbers.insert(numbers.end(), {key, value}); });
        auto                   chars = ct::as_tstr_sink([&](std::string_view piece) { text.append(piece); });
        auto blob = ct::as_bstr_sink([&](std::span<const std::byte> piece) { bytes.insert(bytes.end(), piece.begin(), piece.end()); });

        std::vector<std::byte> input;
        auto                   decoder   = ct::make_resumable_decoder<explicit_tokens>(input);
        auto                   operation = decoder(array, map, chars, blob);
        for (auto byte : wire) {
            REQUIRE_FALSE(operation.done());
            input.push_back(byte);
            operation.resume();
        }
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        CHECK(numbers == std::vector<int>{1, 2, 3});
        CHECK(text == "A");
        CHECK(bytes == to_bytes("04"));
    }

#if CBOR_TAGS_HAS_NAMED_REFLECTION
    TEST_CASE("named maps bypass explicit map header and delimiter codecs") {
        auto                     input   = to_bytes("bf617801ff");
        auto                     decoder = ct::make_resumable_decoder<explicit_tokens>(input);
        marker_test::named_value value{};
        auto                     operation = decoder(ct::as_named_map{value});
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == input.size());
        CHECK(value.x == 1);
    }
#endif
}
