#include "require_optional.h"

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
concept CanDecodeFrom = requires(Input &&input) { decode_from<T>(std::forward<Input>(input)); };

template <typename T, typename Input>
concept CanDecodePrefix = requires(Input &&input) { decode_prefix<T>(std::forward<Input>(input)); };

// An unqualified call must not find an allocating overload in the claims namespace.
template <typename T>
concept HasAllocatingEncoder = requires(T &value) { encode_to_bytes(value); };
static_assert(!HasAllocatingEncoder<cwt::claims_set>);

namespace app {
struct packet : bytes {};

// A transport can have its own factory with an unrelated contract.
template <template <typename> typename... Codecs> void                   make_encoder(packet &)              = delete;
template <typename Options, template <typename> typename... Codecs> void make_encoder_with_options(packet &) = delete;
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
static_assert(CanDecodeFrom<views, const bytes &> && CanDecodePrefix<views, bytes &>);
static_assert(!CanDecodeFrom<views, bytes> && !CanDecodePrefix<views, bytes>);
static_assert(!CanDecodeFrom<configured, bytes &> && !CanDecodePrefix<configured, bytes &>);
static_assert(!CanDecodeFrom<const unsigned, bytes &> && !CanDecodePrefix<unsigned &, bytes &>);

TEST_SUITE("roundtrip/message") {

    TEST_CASE("message helpers encode CWT claims into caller storage and decode owned or borrowed fields") {
        const cwt::claims_set claims{.issuer = "station"};
        bytes                 buffer;
        REQUIRE(encode_to<codec::cwt>(buffer, claims));

        const auto owned = decode_from<cwt::claims_set, codec::cwt>(buffer);
        REQUIRE(owned);
        CHECK(owned->issuer == claims.issuer);

        const auto view = decode_from<cwt::claims_view, codec::cwt>(buffer);
        REQUIRE(view);
        CHECK(view->issuer == claims.issuer);

        const void *address = require_optional(view->issuer).data();
        CHECK(std::ranges::any_of(buffer, [address](const std::byte &byte) { return address == &byte; }));
    }

    TEST_CASE("the CWT codec accepts mutable status results through the encoder factory") {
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

        const cwt::claims_set claims{.issuer = "station"};
        bytes                 buffer;
        auto                  encoder = make_encoder_with_options<options, codec::cwt>(buffer);
        auto                  encoded = encoder(claims);
        REQUIRE(encoded.has_value());

        const auto decoded = decode_from<cwt::claims_set, codec::cwt>(buffer);
        REQUIRE(decoded);
        CHECK(decoded->issuer == claims.issuer);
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

        bytes encoded;
        REQUIRE(encode_to(encoded, 42U));
        const auto result = decode_from<unavailable>(encoded);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error().code, status_code::out_of_memory);
    }

} // TEST_SUITE

} // namespace
