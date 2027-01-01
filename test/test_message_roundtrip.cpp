#include <algorithm>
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
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace cbor::tags;
using bytes = std::vector<std::byte>;

template <typename T, typename Input>
concept CanDecodeExact = requires(Input &&input) { decode_exact<T>(std::forward<Input>(input)); };

template <typename T, typename Input>
concept CanDecodePrefix = requires(Input &&input) { decode_prefix<T>(std::forward<Input>(input)); };

namespace app {
struct packet : bytes {};

// A transport can have its own factory with an unrelated contract.
template <typename Options, template <typename> typename... Codecs> void make_decoder_with_options(packet &) = delete;
} // namespace app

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
static_assert(CanDecodeExact<views, const bytes &> && CanDecodePrefix<views, bytes &>);
static_assert(!CanDecodeExact<views, bytes> && !CanDecodePrefix<views, bytes>);
static_assert(!CanDecodeExact<configured, bytes &> && !CanDecodePrefix<configured, bytes &>);
static_assert(!CanDecodeExact<const unsigned, bytes &> && !CanDecodePrefix<unsigned &, bytes &>);

TEST_SUITE("roundtrip/message") {

    TEST_CASE("claims select the CWT codec once with either message helper") {
        cwt::claims_set claims{.issuer = "station"};
        const auto      implicit       = encode_to_bytes(claims);
        const auto      explicit_codec = encode_to_bytes<codec::cwt>(claims);
        const auto      qualified      = cwt::encode_to_bytes(claims);
        REQUIRE(implicit);
        REQUIRE(explicit_codec);
        REQUIRE(qualified);

        for (const auto *bytes : {&*implicit, &*explicit_codec, &*qualified}) {
            const auto decoded = decode_exact<cwt::claims_set, codec::cwt>(*bytes);
            REQUIRE(decoded);
            CHECK(decoded->issuer == claims.issuer);
        }
    }

    TEST_CASE("message helpers return independent owning records from contiguous and non-contiguous input") {
        const record source{.sequence = 42, .labels = {"ready", "", "ok"}};
        const auto   encoded = encode_to_bytes(source);
        static_assert(std::same_as<decltype(encoded), const expected<bytes, status_code>>);
        REQUIRE(encoded);

        auto first = decode_exact<record>(*encoded);
        static_assert(std::same_as<decltype(first), expected<record, decode_error>>);
        REQUIRE(first);
        CHECK_EQ(*first, source);
        first->labels.emplace_back("local");

        const std::list<std::byte> nodes{encoded->begin(), encoded->end()};
        const auto                 second = decode_exact<record>(nodes);
        REQUIRE(second);
        CHECK_EQ(*second, source);
    }

    TEST_CASE("message helpers select the library decoder for application buffers") {
        constexpr unsigned source  = 1000;
        const auto         encoded = encode_to_bytes(source);
        REQUIRE(encoded);

        app::packet input{*encoded};
        const auto  exact = decode_exact<unsigned>(input);
        REQUIRE(exact);
        CHECK_EQ(*exact, source);

        const auto prefix = decode_prefix<unsigned>(input);
        REQUIRE(prefix);
        CHECK_EQ(prefix->value, source);
        CHECK_EQ(prefix->bytes_consumed, encoded->size());
    }

    TEST_CASE("borrowed message fields refer to the supplied input after the decoder is gone") {
        const views source{"alpha", "beta"};
        const auto  encoded = encode_to_bytes(source);
        REQUIRE(encoded);

        const auto result = decode_prefix<views>(*encoded);
        REQUIRE(result);
        REQUIRE_EQ(result->value, source);

        for (const auto label : result->value) {
            const void *address = label.data();
            CHECK(std::ranges::any_of(*encoded, [address](const std::byte &byte) { return address == &byte; }));
        }
    }

    TEST_CASE("message helpers compose move-only codecs and integer options") {
        const auto source  = std::make_unique<unsigned>(256U);
        const auto encoded = encode_to_bytes<codec::unique_ptr>(source, byte_count_options{});
        REQUIRE(encoded);

        using pointer    = std::unique_ptr<unsigned>;
        const auto exact = decode_exact<pointer, codec::unique_ptr>(*encoded, consumed_bytes_decoder_options{});
        REQUIRE(exact);
        REQUIRE(*exact);
        CHECK_EQ(**exact, *source);

        auto prefix = decode_prefix<pointer, codec::unique_ptr>(*encoded, byte_count_options{});
        static_assert(std::same_as<decltype(prefix), expected<decoded_prefix<pointer>, decode_error>>);
        REQUIRE(prefix);
        REQUIRE(prefix->value);
        CHECK_EQ(*prefix->value, *source);

        const auto narrow = decode_exact<std::unique_ptr<std::uint8_t>, codec::unique_ptr>(*encoded, strict_integer_decoder_options{});
        REQUIRE_FALSE(narrow);
        CHECK_EQ(narrow.error().code, status_code::no_match_for_uint_on_buffer);
    }

    TEST_CASE("a group encoded with only a return type decodes with the default options") {
        const record source{.sequence = 42, .labels = {"ready"}};
        const auto   encoded = encode_to_bytes(source, Options<default_expected>{});
        REQUIRE(encoded);

        const auto exact = decode_exact<record>(*encoded);
        REQUIRE(exact);
        CHECK_EQ(*exact, source);

        const auto prefix = decode_prefix<record>(*encoded, byte_count_options{});
        REQUIRE(prefix);
        CHECK_EQ(prefix->value, source);
        CHECK_EQ(prefix->bytes_consumed, encoded->size());
    }

    TEST_CASE("message construction failures return status before decoding") {
        struct unavailable {
            unsigned number = []() -> unsigned { throw std::bad_alloc{}; }();
        };

        const auto encoded = encode_to_bytes(42U);
        REQUIRE(encoded);
        const auto result = decode_exact<unavailable>(*encoded);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error().code, status_code::out_of_memory);
    }

} // TEST_SUITE

} // namespace
