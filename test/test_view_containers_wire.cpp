#include "test_util.h"

#include <cbor_tags/cbor_decoder.h>
#include <deque>
#include <doctest/doctest.h>
#include <span>
#include <string_view>
#include <vector>

using namespace cbor::tags;

TEST_SUITE("cbor_wire/container_interoperability") {
    TEST_CASE("text views with custom character traits borrow the declared payload") {
        struct traits : std::char_traits<char> {};
        using view = std::basic_string_view<char, traits>;
        static_assert(IsConstTextView<view>);

        const auto bytes = to_bytes("637800796007");
        view       text{"before"};
        auto       dec = make_decoder(bytes);
        REQUIRE(dec(text));
        CHECK_EQ(std::string_view(text.data(), text.size()), std::string_view("x\0y", 3));
        CHECK_EQ(static_cast<const void *>(text.data()), static_cast<const void *>(bytes.data() + 1));

        REQUIRE(dec(text));
        CHECK(text.empty());
        int following{};
        REQUIRE(dec(following));
        CHECK_EQ(following, 7);

        const std::deque<std::byte> segmented(bytes.begin(), bytes.end());
        const auto                  result = make_decoder(segmented)(text);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::contiguous_view_on_non_contiguous_data);
    }

    TEST_CASE("arrays retain text views into definite and indefinite input") {
        for (const auto *hex : {"826161616207", "9f61616162ff07"}) {
            CAPTURE(hex);
            const auto                    bytes = to_bytes(hex);
            std::vector<std::string_view> decoded;
            auto                          dec = make_decoder(bytes);
            REQUIRE(dec(decoded));
            REQUIRE(decoded.size() == 2);
            CHECK(decoded[0] == "a");
            CHECK(decoded[1] == "b");
            CHECK(decoded[0].data() == reinterpret_cast<const char *>(bytes.data() + 2));
            CHECK(decoded[1].data() == reinterpret_cast<const char *>(bytes.data() + 4));
            int following{};
            REQUIRE(dec(following));
            CHECK(following == 7);
            CHECK(dec.tell() == bytes.end());
        }
    }

    TEST_CASE("arrays retain byte spans into definite and indefinite input") {
        for (const auto *hex : {"824101410207", "9f41014102ff07"}) {
            CAPTURE(hex);
            const auto                              bytes = to_bytes(hex);
            std::vector<std::span<const std::byte>> decoded;
            auto                                    dec = make_decoder(bytes);
            REQUIRE(dec(decoded));
            REQUIRE(decoded.size() == 2);
            CHECK(decoded[0].size() == 1);
            CHECK(decoded[1].size() == 1);
            CHECK(decoded[0].data() == bytes.data() + 2);
            CHECK(decoded[1].data() == bytes.data() + 4);
            int following{};
            REQUIRE(dec(following));
            CHECK(following == 7);
            CHECK(dec.tell() == bytes.end());
        }
    }
}
