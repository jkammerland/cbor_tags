#include <algorithm>
#include <array>
#include <cbor_tags/cbor_message.h>
#include <cbor_tags/codec/unique_ptr.h>
#include <cbor_tags/cwt/cwt.h>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <doctest/doctest.h>
#include <list>
#include <memory>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace cbor::tags;
using bytes = std::vector<std::byte>;

template <typename T, typename Input>
concept CanDecodeFrom = requires(Input &&input) { decode_from<T>(std::forward<Input>(input)); };

template <typename T, typename Input>
concept CanDecodePrefix = requires(Input &&input) { decode_prefix<T>(std::forward<Input>(input)); };

namespace app {
struct packet : bytes {};

// A transport can have its own factory with an unrelated contract.
template <typename Options, template <typename> typename... Codecs> void make_encoder_with_options(packet &) = delete;
template <typename Options, template <typename> typename... Codecs> void make_decoder_with_options(packet &) = delete;
} // namespace app

template <typename Encoder> struct unavailable_codec {
    void encode(std::nullptr_t) = delete;

  private:
    friend Encoder;
    unavailable_codec() { throw std::bad_alloc{}; }
};

struct configured {
    explicit configured(int);
};

struct record {
    static constexpr std::uint64_t cbor_tag = 321;
    int                            sequence{};
    std::vector<std::string>       labels;
    bool                           operator==(const record &) const = default;
};

// Nested views can borrow even when the outer container owns its elements.
using views = std::vector<std::string_view>;
static_assert(CanDecodeFrom<views, const bytes &> && CanDecodePrefix<views, bytes &>);
static_assert(!CanDecodeFrom<views, bytes> && !CanDecodePrefix<views, bytes>);
static_assert(!CanDecodeFrom<configured, bytes &> && !CanDecodePrefix<configured, bytes &>);
static_assert(!CanDecodeFrom<const unsigned, bytes &> && !CanDecodePrefix<unsigned &, bytes &>);

TEST_SUITE("roundtrip/message") {

    TEST_CASE("encode_to appends consecutive values and counts only the current call") {
        bytes      buffer{std::byte{0xf6}};
        const auto written = encode_to(buffer, 1U, 24U);
        static_assert(std::same_as<decltype(written), const expected<std::size_t, status_code>>);
        REQUIRE(written);
        CHECK_EQ(*written, 3U);
        CHECK_EQ(buffer, (bytes{std::byte{0xf6}, std::byte{0x01}, std::byte{0x18}, std::byte{0x18}}));

        const auto empty = encode_to(buffer);
        REQUIRE(empty);
        CHECK_EQ(*empty, 0U);
        CHECK_EQ(buffer.size(), 4U);
    }

    TEST_CASE("encode_to starts each fixed buffer at zero and reports the written prefix") {
        std::array<std::byte, 4> storage{};
        auto                     output = std::span{storage};
        const auto               first  = encode_to(output, 24U);
        REQUIRE(first);
        CHECK_EQ(*first, 2U);

        const auto second = encode_to(output, 7U);
        REQUIRE(second);
        REQUIRE_EQ(*second, 1U);
        CHECK_EQ(storage, (std::array{std::byte{0x07}, std::byte{0x18}, std::byte{}, std::byte{}}));

        const auto input = output.first(*second);
        const auto value = decode_from<unsigned>(input);
        REQUIRE(value);
        CHECK_EQ(*value, 7U);

        const auto full = decode_from<unsigned>(storage);
        REQUIRE_FALSE(full);
        CHECK_EQ(full.error().code, status_code::trailing_input);
        CHECK_EQ(full.error().byte_offset, 1U);
    }

    TEST_CASE("encode_to reports codec construction failures before writing") {
        bytes      buffer{std::byte{0x01}};
        const auto result = encode_to<unavailable_codec>(buffer, 42U);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::out_of_memory);
        CHECK_EQ(buffer, bytes{std::byte{0x01}});
    }

    TEST_CASE("claims select the CWT codec once with either message helper") {
        cwt::claims_set claims{.issuer = "station"};
        const auto      implicit = encode_to_bytes(claims);
        bytes           buffer;
        const auto      written   = encode_to<codec::cwt>(buffer, claims);
        const auto      qualified = cwt::encode_to_bytes(claims);
        REQUIRE(implicit);
        REQUIRE(written);
        REQUIRE(qualified);

        static_assert(std::same_as<decltype(qualified), const expected<bytes, status_code>>);
        CHECK_EQ(*written, buffer.size());
        CHECK_EQ(buffer, *implicit);
        CHECK_EQ(buffer, *qualified);
        for (const auto *bytes : {&*implicit, &std::as_const(buffer), &*qualified}) {
            const auto decoded = decode_from<cwt::claims_set, codec::cwt>(*bytes);
            REQUIRE(decoded);
            CHECK(decoded->issuer == claims.issuer);
        }
    }

    TEST_CASE("CWT encoding accepts mutable status results and a single-argument function pointer") {
        struct result {
            status_code status{status_code::success};
            result() = default;
            result(cbor::tags::unexpected<status_code> e) : status(e.error()) {}
            bool        has_value() { return status == status_code::success; }
            status_code error() { return status; }
        };
        struct options {
            using is_options  = void;
            using return_type = result;
        };

        expected<bytes, status_code> (*encode_claims)(cwt::claims_set &) = &cwt::encode_to_bytes;
        cwt::claims_set claims{.issuer = "station"};
        const auto      standard = encode_claims(claims);
        REQUIRE(standard);

        const auto custom = cwt::encode_to_bytes(claims, options{});
        REQUIRE(custom);
        CHECK_EQ(*custom, *standard);
    }

    TEST_CASE("message helpers return independent owning records from contiguous and non-contiguous input") {
        const record source{.sequence = 42, .labels = {"ready", "", "ok"}};
        bytes        encoded;
        REQUIRE(encode_to(encoded, source));

        auto first = decode_from<record>(encoded);
        static_assert(std::same_as<decltype(first), expected<record, decode_error>>);
        REQUIRE(first);
        CHECK_EQ(*first, source);
        first->labels.emplace_back("local");

        const std::list<std::byte> nodes{encoded.begin(), encoded.end()};
        const auto                 second = decode_from<record>(nodes);
        REQUIRE(second);
        CHECK_EQ(*second, source);
    }

    TEST_CASE("message helpers select library factories for application buffers") {
        constexpr unsigned source = 1000;
        app::packet        input;
        REQUIRE(encode_to(input, source));
        const auto exact = decode_from<unsigned>(input);
        REQUIRE(exact);
        CHECK_EQ(*exact, source);

        const auto prefix = decode_prefix<unsigned>(input);
        REQUIRE(prefix);
        CHECK_EQ(prefix->value, source);
        CHECK_EQ(prefix->bytes_consumed, input.size());
    }

    TEST_CASE("borrowed message fields refer to the supplied input after the decoder is gone") {
        const views source{"alpha", "beta"};
        bytes       encoded;
        REQUIRE(encode_to(encoded, source));

        const auto result = decode_prefix<views>(encoded);
        REQUIRE(result);
        REQUIRE_EQ(result->value, source);

        for (const auto label : result->value) {
            const void *address = label.data();
            CHECK(std::ranges::any_of(encoded, [address](const std::byte &byte) { return address == &byte; }));
        }
    }

    TEST_CASE("message helpers compose move-only codecs and integer options") {
        const auto source = std::make_unique<unsigned>(256U);
        bytes      encoded;
        REQUIRE(encode_to<codec::unique_ptr>(encoded, source));

        using pointer    = std::unique_ptr<unsigned>;
        const auto exact = decode_from<pointer, codec::unique_ptr>(encoded, consumed_bytes_decoder_options{});
        REQUIRE(exact);
        REQUIRE(*exact);
        CHECK_EQ(**exact, *source);

        auto prefix = decode_prefix<pointer, codec::unique_ptr>(encoded, byte_count_options{});
        static_assert(std::same_as<decltype(prefix), expected<decoded_prefix<pointer>, decode_error>>);
        REQUIRE(prefix);
        REQUIRE(prefix->value);
        CHECK_EQ(*prefix->value, *source);

        const auto narrow = decode_from<std::unique_ptr<std::uint8_t>, codec::unique_ptr>(encoded, strict_integer_decoder_options{});
        REQUIRE_FALSE(narrow);
        CHECK_EQ(narrow.error().code, status_code::no_match_for_uint_on_buffer);
    }

    TEST_CASE("a group encoded with only a return type decodes with the default options") {
        const record source{.sequence = 42, .labels = {"ready"}};
        bytes        encoded;
        auto         encoder = make_encoder_with_options<Options<default_expected>>(encoded);
        REQUIRE(encoder(source));

        const auto exact = decode_from<record>(encoded);
        REQUIRE(exact);
        CHECK_EQ(*exact, source);

        const auto prefix = decode_prefix<record>(encoded, byte_count_options{});
        REQUIRE(prefix);
        CHECK_EQ(prefix->value, source);
        CHECK_EQ(prefix->bytes_consumed, encoded.size());
    }

    TEST_CASE("message construction failures return status before decoding") {
        struct unavailable {
            unsigned number = []() -> unsigned { throw std::bad_alloc{}; }();
        };

        const bytes encoded{std::byte{0x18}, std::byte{0x2a}};
        const auto  result = decode_from<unavailable>(encoded);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error().code, status_code::out_of_memory);
    }

} // TEST_SUITE

} // namespace
