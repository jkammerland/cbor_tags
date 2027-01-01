#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/cbor_traversal.h>
#include <cstddef>
#include <list>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace cbor::tags;

namespace {

template <typename MakeRange> std::vector<std::byte> encode_stream(std::string_view input, bool resumable, MakeRange wrap) {
    std::istringstream stream{std::string{input}};
    stream >> std::noskipws;
    std::size_t reads{};

    auto chars = std::ranges::istream_view<char>(stream) | std::views::transform([&](char c) {
                     ++reads;
                     return c;
                 });
    static_assert(!std::ranges::forward_range<decltype(chars)>);
    static_assert(!std::ranges::sized_range<decltype(chars)>);

    auto                   value = wrap(chars);
    std::vector<std::byte> bytes;
    if (resumable) {
        // Allow one header per byte, suspending even inside code points.
        bytes.resize(2 * input.size() + 2);
        std::list<std::span<std::byte>> storage;
        auto                            sink      = make_output_buffer(storage);
        auto                            operation = make_resumable_encoder(sink)(value);
        for (auto &byte : bytes) {
            if (operation.done())
                break;
            storage.emplace_back(&byte, 1);
            operation.resume();
        }
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        bytes.resize(*operation.result());
    } else {
        REQUIRE(make_encoder(bytes)(value));
    }
    CHECK(reads == input.size());
    return bytes;
}

void check_text(const std::vector<std::byte> &bytes, std::string_view expected) {
    auto strict = make_decoder(bytes);
    CHECK(validate_item(strict));

    std::string decoded;
    REQUIRE(make_decoder(bytes)(decoded));
    CHECK(decoded == expected);
}

} // namespace

TEST_SUITE("cbor_wire/resumable") {

    TEST_CASE("single-pass text ranges keep complete utf8 code points in each chunk") {
        struct fixture {
            std::string_view text;
            std::size_t      chunk_size;
            std::string_view hex;
        };
        constexpr std::array cases{
            fixture{.text = "", .chunk_size = 1, .hex = "7fff"},
            fixture{.text = "A\xc3\xa9", .chunk_size = 2, .hex = "7f614162c3a9ff"},
            fixture{.text = "A\xe2\x82\xac", .chunk_size = 3, .hex = "7f614163e282acff"},
            fixture{.text = "A\xf0\x9f\x98\x80", .chunk_size = 4, .hex = "7f614164f09f9880ff"},
            fixture{.text = "AB\xf0\x9f\x98\x80", .chunk_size = 4, .hex = "7f62414264f09f9880ff"},
            fixture{.text = "ABC\xf0\x9f\x98\x80", .chunk_size = 4, .hex = "7f6341424364f09f9880ff"},
            fixture{.text = "A\xe2\x82\xacZ", .chunk_size = 2, .hex = "7f614163e282ac615aff"},
            fixture{.text = "A\xc3\xa9\xe2\x82\xacZ", .chunk_size = 4, .hex = "7f6341c3a964e282ac5aff"},
            fixture{.text = "\xc3\xa9\xe2\x82\xac\xf0\x9f\x98\x80Z", .chunk_size = 1, .hex = "7f62c3a963e282ac64f09f9880615aff"},
        };

        for (const bool resumable : {false, true}) {
            CAPTURE(resumable);
            for (const auto &test : cases) {
                CAPTURE(test.hex);
                const auto bytes = encode_stream(test.text, resumable, [&](auto &chars) { return as_tstr_range(chars, test.chunk_size); });
                CHECK(to_hex(bytes) == test.hex);
                check_text(bytes, test.text);
            }
        }
    }

    TEST_CASE("the default text range chunk boundary preserves utf8") {
        const auto text = std::string(4095, 'A') + "\xc3\xa9";
        for (const bool resumable : {false, true}) {
            CAPTURE(resumable);
            const auto bytes = encode_stream(text, resumable, [](auto &chars) { return as_tstr_range(chars); });
            REQUIRE(bytes.size() == 4 + 4095 + 4);
            CHECK(to_hex(std::span{bytes}.first(4)) == "7f790fff");
            CHECK(to_hex(std::span{bytes}.last(4)) == "62c3a9ff");
            check_text(bytes, text);
        }
    }

    TEST_CASE("single-pass byte ranges split arbitrary bytes at the requested size") {
        for (const bool resumable : {false, true}) {
            CAPTURE(resumable);
            const auto bytes = encode_stream("A\xc3\xa9\xff", resumable, [](auto &chars) { return as_bstr_range(chars, 2); });
            CHECK(to_hex(bytes) == "5f4241c342a9ffff");
        }
    }

    TEST_CASE("text range encoders leave invalid utf8 validation to callers") {
        for (const bool resumable : {false, true}) {
            CAPTURE(resumable);
            const auto bytes  = encode_stream("\xf0\x9f", resumable, [](auto &chars) { return as_tstr_range(chars, 1); });
            auto       strict = make_decoder(bytes);
            const auto result = validate_item(strict);
            REQUIRE_FALSE(result);
            CHECK(result.error() == status_code::invalid_utf8_sequence);

            std::string decoded;
            REQUIRE(make_decoder(bytes)(decoded));
            CHECK(decoded == "\xf0\x9f");
        }
    }
}
