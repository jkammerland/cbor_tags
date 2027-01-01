#include "range_payload_fixtures.h"
#include "require_optional.h"
#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_message.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec.h>
#include <cstddef>
#include <cstdint>
#include <doctest/doctest.h>
#include <optional>
#include <ranges>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace cbor::tags;

namespace {

using count_options = Options<Option<expected<std::size_t, status_code>>>;

struct scalar_customization {
    unsigned number{1};

    template <typename Encoder> auto encode(Encoder &enc) const { return enc(number); }
    template <typename Decoder> auto decode(Decoder &dec) { return dec(number); }
};

struct integral_tagged : scalar_customization {
    static constexpr std::uint64_t cbor_tag = 100;
};

enum protocol_tag : std::uint64_t { sample_tag = 100 };

struct enum_tagged : scalar_customization {
    static constexpr protocol_tag cbor_tag = sample_tag;
};

struct convertible_tag {
    constexpr operator std::uint64_t() const { return 100; }
};

struct convertible_tagged : scalar_customization {
    static constexpr convertible_tag cbor_tag{};
};

struct mutable_numeric_tag {
    constexpr operator std::uint64_t() { return 100; }
};

struct mutable_conversion_tagged : scalar_customization {
    mutable_numeric_tag cbor_tag;
};

struct rvalue_numeric_tag {
    constexpr operator std::uint64_t() && { return 100; }
};

struct rvalue_conversion_tagged : scalar_customization {
    rvalue_numeric_tag cbor_tag;
};

struct member_static_tagged : scalar_customization {
    static_tag<100> cbor_tag;
};

struct member_dynamic_tagged : scalar_customization {
    dynamic_tag<std::uint64_t> cbor_tag{100};
};

struct adl_integral_tagged : scalar_customization {};
constexpr std::uint64_t cbor_tag(const adl_integral_tagged &) { return 100; }

struct adl_static_tagged : scalar_customization {};
constexpr static_tag<100> cbor_tag(const adl_static_tagged &) { return {}; }

struct adl_dynamic_tagged : scalar_customization {};
constexpr dynamic_tag<std::uint64_t> cbor_tag(const adl_dynamic_tagged &) { return {100}; }

struct member_encoded {
    unsigned                         field{};
    template <typename Encoder> auto encode(Encoder &enc) const { return enc(field); }
};

constexpr auto cbor_tag(const member_encoded &) { return static_tag<7>{}; }

struct adl_record {
    unsigned first{};
    unsigned second{};
};

constexpr auto cbor_tag(const adl_record &) { return static_tag<7>{}; }

template <typename Child> struct range_record {
    Child child;
};

template <typename Child> constexpr auto cbor_tag(const range_record<Child> &) { return static_tag<8>{}; }

template <typename T> using viewed_record = range_record<std::ranges::ref_view<std::array<T, 1>>>;
using marker_array                        = range_record<std::vector<static_tag<7>>>;

template <typename Self> struct complete_marker : codec::encoder_base<Self> {
    using codec::encoder_base<Self>::encode;

    void encode(const static_tag<7> &) { static_cast<Self &>(*this).encode(42U); }

  private:
    friend Self;
    complete_marker() = default;
};

// The resumable hook adapter constructs this codec on behalf of the encoder.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct complete_marker_hook : codec::encoder_base<Self> {
    using codec::encoder_base<Self>::encode;

    resumable<status_code> resumable_encode(const static_tag<7> &) { co_return co_await static_cast<Self &>(*this)(42U); }
};

template <typename Self> struct mutable_marker : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    unsigned number{};

    void        encode(static_tag<7> &) { static_cast<Self &>(*this).encode(42U); }
    status_code decode(static_tag<7> &) { return static_cast<Self &>(*this).decode(number); }

  private:
    friend Self;
    mutable_marker() = default;
};

struct specialized_record {
    unsigned first{};
    unsigned second{};
};

struct numeric_record {
    unsigned field{};
};

std::uint64_t cbor_tag(const numeric_record &) { return 7; }

struct specialized_tagged : scalar_customization {};

struct private_tagged : scalar_customization {
  private:
    friend cbor::tags::Access;

    static_tag<100> cbor_tag;
};

struct conflicting_tags : scalar_customization {
    static constexpr std::uint64_t cbor_tag = 100;
};

[[maybe_unused]] constexpr static_tag<101> cbor_tag(const conflicting_tags &) { return {}; }

// This codec owns the entire item, including its own tag.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct number_codec : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    void encode(const conflicting_tags &value) {
        auto &encoder = static_cast<Self &>(*this);
        encoder.encode(static_tag<7>{});
        encoder.encode(value.number);
    }

    status_code decode(conflicting_tags &value) {
        const auto result = static_cast<Self &>(*this)(static_tag<7>{}, value.number);
        return result ? status_code::success : result.error();
    }

    resumable<status_code> resumable_encode(const conflicting_tags &value) {
        return static_cast<Self &>(*this)(static_tag<7>{}, value.number);
    }

    resumable<status_code> resumable_decode(conflicting_tags &value) { return static_cast<Self &>(*this)(static_tag<7>{}, value.number); }
};

struct function_tagged {
    unsigned number{1};

    static constexpr std::uint64_t cbor_tag() { return 100; }

    // Function metadata keeps the established explicitly tagged customization.
    template <typename Encoder> auto encode(Encoder &enc) const { return enc(static_tag<cbor_tag()>{}, number); }
    template <typename Decoder> auto decode(Decoder &dec) { return dec(static_tag<cbor_tag()>{}, number); }
};

template <typename Self> struct rvalue_tag_codec : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    unsigned rvalue_tag_encodes{};
    unsigned rvalue_tag_decodes{};

    void encode(static_tag<100> &&) {
        ++rvalue_tag_encodes;
        static_cast<Self &>(*this).encode_tag_argument(100);
    }

    void encode(dynamic_tag<std::uint64_t> &&tag) {
        ++rvalue_tag_encodes;
        static_cast<Self &>(*this).encode_tag_argument(tag.cbor_tag);
    }

    status_code decode(static_tag<100> &&tag) {
        ++rvalue_tag_decodes;
        auto &dec                = static_cast<Self &>(*this);
        const auto [major, info] = dec.read_initial_byte();
        return dec.decode(tag, major, info);
    }

    status_code decode(dynamic_tag<std::uint64_t> &&tag) {
        ++rvalue_tag_decodes;
        auto &dec                = static_cast<Self &>(*this);
        const auto [major, info] = dec.read_initial_byte();
        return dec.decode(tag, major, info);
    }

  private:
    friend Self;
    rvalue_tag_codec() = default;
};

template <typename Tagged, typename Options> void check_qualified_numeric_metadata() {
    std::vector<std::byte> output;
    const auto             encoded = make_encoder_with_options<Options>(output)(Tagged{});
    REQUIRE(encoded);
    CHECK_EQ(to_hex(output), "d86401");

    const auto input = to_bytes("d86401");
    Tagged     destination;
    destination.number = 77;
    const auto decoded = make_decoder_with_options<Options>(input)(destination);
    REQUIRE(decoded);
    CHECK_EQ(destination.number, 1U);

    for (const auto &test :
         {std::pair{"186401", status_code::no_match_for_tag_on_buffer}, std::pair{"d86501", status_code::no_match_for_tag}}) {
        CAPTURE(test.first);
        const auto invalid  = to_bytes(test.first);
        destination.number  = 77;
        const auto rejected = make_decoder_with_options<Options>(invalid)(destination);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error() == test.second);
        CHECK_EQ(destination.number, 77U);
    }

    if constexpr (detail::returns_byte_count_v<typename Options::return_type>) {
        CHECK_EQ(*encoded, 3U);
        CHECK_EQ(*decoded, 3U);
    }
}

// Derived codecs can use the public customization concepts unqualified.
struct derived_encoder : decltype(make_encoder(std::declval<std::vector<std::byte> &>())) {
    static_assert(IsClassWithEncodingOverload<self_t, member_static_tagged>);
};

struct derived_decoder : decltype(make_decoder(std::declval<const std::vector<std::byte> &>())) {
    static_assert(IsClassWithDecodingOverload<self_t, member_static_tagged>);
};

static_assert(!IsClassWithTagOverload<scalar_customization>);
static_assert(!IsClassWithTagOverload<conflicting_tags>);
static_assert(IsClassWithTagOverload<integral_tagged>);
static_assert(IsClassWithTagOverload<mutable_conversion_tagged>);
static_assert(IsClassWithTagOverload<rvalue_conversion_tagged>);
static_assert(!IsClassWithTagOverload<function_tagged>);

} // namespace

namespace cbor::tags {

template <> constexpr auto cbor_tag<specialized_record>() { return static_tag<7>{}; }

template <> constexpr auto cbor_tag<specialized_tagged>() { return static_tag<100>{}; }

} // namespace cbor::tags

static_assert(IsClassWithTagOverload<specialized_tagged>);

TEST_SUITE("cbor_wire/custom_class_tags") {
    TEST_CASE("an externally tagged range view accepts elements that supply a complete item") {
        std::vector<std::byte> bytes;

        SUBCASE("built-in integer") {
            std::array values{42U};
            REQUIRE(make_encoder(bytes)(viewed_record<unsigned>{std::views::all(values)}));
        }

        SUBCASE("a codec supplies the item for a marker") {
            std::array values{static_tag<7>{}};
            REQUIRE(make_encoder<complete_marker>(bytes)(viewed_record<static_tag<7>>{std::views::all(values)}));
        }

        SUBCASE("a resumable hook supplies the item for a marker") {
            std::array values{static_tag<7>{}};
            auto       enc    = make_resumable_encoder<complete_marker_hook>(bytes);
            auto       result = enc(viewed_record<static_tag<7>>{std::views::all(values)});
            REQUIRE(result.done());
            REQUIRE(result.result());
        }

        CHECK_EQ(to_hex(bytes), "c881182a");
    }

    TEST_CASE("an indefinite array validates the projection selected by its borrowed range") {
        const auto immutable = std::array{42} | std::views::transform(range_payload::project_integer<true>{});
        auto       writable  = std::array{7} | std::views::transform(range_payload::project_integer<false>{});

        const range_record     first{as_indefinite{immutable}};
        const range_record     second{as_indefinite{writable}};
        std::vector<std::byte> bytes;

        SUBCASE("ordinary") { REQUIRE(make_encoder(bytes)(first, second)); }
        SUBCASE("resumable") {
            auto enc    = make_resumable_encoder(bytes);
            auto result = enc(first, second);
            REQUIRE(result.done());
            REQUIRE(result.result());
        }

        CHECK_EQ(to_hex(bytes), "c89f182affc89f07ff");
    }

    TEST_CASE("a resumable tagged array accepts complete items materialized from proxies") {
        std::vector<bool>      values{true, false};
        const range_record     source{std::views::all(values)};
        std::vector<std::byte> bytes;

        auto enc    = make_resumable_encoder(bytes);
        auto result = enc(source);
        REQUIRE(result.done());
        REQUIRE(result.result());
        CHECK_EQ(to_hex(bytes), "c882f5f4");
    }

    TEST_CASE("a resumable array traverses a materialized view as mutable") {
        auto                   items = std::views::single(7) | std::views::transform(range_payload::project_integer<false>{});
        const range_record     source{range_payload::one_proxy(items)};
        std::vector<std::byte> bytes;

        auto enc    = make_resumable_encoder(bytes);
        auto result = enc(source);
        REQUIRE(result.done());
        REQUIRE(result.result());
        CHECK_EQ(to_hex(bytes), "c8818107");
    }

    TEST_CASE("array payload validation follows the element binding used by each codec") {
        // A ref_view can yield mutable references, but the array encoder binds each element as const.
        using view    = decltype(viewed_record<static_tag<7>>::child);
        using encoder = decltype(make_encoder<mutable_marker>(std::declval<std::vector<std::byte> &>()));
        static_assert(!detail::codec_payload_encodes_one_item<encoder, view>());

        // Decoding supplies a mutable destination, including after an indefinite array reads its child's header.
        for (auto wire : {"c881182a", "c89f182aff"}) {
            CAPTURE(wire);
            const auto   input = to_bytes(wire);
            auto         dec   = make_decoder<mutable_marker>(input);
            marker_array decoded;

            REQUIRE(dec(decoded));
            CHECK_EQ(decoded.child.size(), 1U);
            CHECK_EQ(dec.number, 42U);
            CHECK(dec.tell() == input.cend());
        }
    }

    TEST_CASE_TEMPLATE("a reflected decoder checks the external tag before reading field zero", Record, member_encoded, numeric_record) {
        const Record           source{9};
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(source));
        REQUIRE(bytes == to_bytes("c709"));

        Record decoded{};
        REQUIRE(make_decoder(bytes)(decoded));
        CHECK_EQ(decoded.field, 9U);

        for (auto wire : {"09", "c809"}) {
            CAPTURE(wire);
            const auto invalid = to_bytes(wire);
            Record     rejected{42};
            CHECK_FALSE(make_decoder(invalid)(rejected));
            CHECK_EQ(rejected.field, 42U);
        }
    }

    TEST_CASE_TEMPLATE("external metadata leaves all reflected payload fields intact", Record, adl_record, specialized_record) {
        Record                 source{9, 10};
        std::vector<std::byte> bytes;
        SUBCASE("ordinary") { REQUIRE(make_encoder(bytes)(source)); }
        SUBCASE("resumable") {
            auto enc    = make_resumable_encoder(bytes);
            auto result = enc(source);
            REQUIRE(result.done());
            REQUIRE(result.result());
        }
        REQUIRE(bytes == to_bytes("c782090a"));

        // Exercise direct, consumed-header and already-matched-tag dispatch.
        Record direct{};
        REQUIRE(make_decoder(bytes)(direct));
        CHECK_EQ(direct.first, 9U);
        CHECK_EQ(direct.second, 10U);

        std::optional<Record> optional;
        REQUIRE(make_decoder(bytes)(optional));
        const auto &record = require_optional(optional);
        CHECK_EQ(record.first, 9U);
        CHECK_EQ(record.second, 10U);

        std::variant<int, Record> choice;
        REQUIRE(make_decoder(bytes)(choice));
        REQUIRE(std::holds_alternative<Record>(choice));
        CHECK_EQ(std::get<Record>(choice).first, 9U);
        CHECK_EQ(std::get<Record>(choice).second, 10U);

        std::variant<int, Record> resumed;
        auto                      dec    = make_resumable_decoder(bytes);
        auto                      result = dec(resumed);
        REQUIRE(result.done());
        REQUIRE(result.result());
        REQUIRE(std::holds_alternative<Record>(resumed));
        CHECK_EQ(std::get<Record>(resumed).first, 9U);
        CHECK_EQ(std::get<Record>(resumed).second, 10U);
    }

    TEST_CASE_TEMPLATE("dynamic tag pairs encode one complete item for every unsigned spelling", UInt, unsigned long, unsigned long long,
                       std::uint64_t) {
        static_assert(IsTagOnlyTuple<std::tuple<dynamic_tag<UInt>>>);
        const auto source = make_tag_pair(dynamic_tag<UInt>{7}, 9);
        static_assert(IsTaggedTuple<decltype(source)>);

        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(source));
        REQUIRE(bytes == to_bytes("c709"));

        const auto item = decode_exact<std::pair<static_tag<7>, int>>(bytes);
        REQUIRE(item);
        CHECK_EQ(item->second, 9);

        auto result = make_tag_pair(dynamic_tag<UInt>{7}, 0);
        REQUIRE(make_decoder(bytes)(result));
        CHECK_EQ(std::get<1>(result), 9);
    }

    TEST_CASE("codec extensions preserve dispatch for custom classes, reflected groups and scalars") {
        struct group {
            unsigned first;
            unsigned second;
        };

        // This aggregate's member customization emits a tag through the installed codec.
        static_assert(IsAggregate<member_static_tagged>);
        member_static_tagged tagged;
        tagged.number = 7;

        std::vector<std::byte> bytes;
        auto                   enc = make_encoder<rvalue_tag_codec>(bytes);
        REQUIRE(enc(tagged, group{2, 3}, 1.5));
        CHECK_EQ(to_hex(bytes), "d86407820203fb3ff8000000000000");
        CHECK_EQ(enc.rvalue_tag_encodes, 1U);

        const auto           input = to_bytes("d86407820203fb3ff8000000000000");
        auto                 dec   = make_decoder<rvalue_tag_codec>(input);
        member_static_tagged decoded;
        group                fields{};
        double               scalar{};
        REQUIRE(dec(decoded, fields, scalar));
        CHECK_EQ(decoded.number, 7U);
        CHECK_EQ(fields.first, 2U);
        CHECK_EQ(fields.second, 3U);
        CHECK_EQ(scalar, 1.5);
        CHECK_EQ(dec.rvalue_tag_decodes, 1U);
        CHECK(dec.tell() == input.cend());
    }

    TEST_CASE("a class customization without tag metadata writes only its payload") {
        std::vector<std::byte> output;
        REQUIRE(make_encoder(output)(scalar_customization{}));
        CHECK_EQ(to_hex(output), "01");

        const auto           input = to_bytes("01");
        scalar_customization destination{77};
        REQUIRE(make_decoder(input)(destination));
        CHECK_EQ(destination.number, 1U);
    }

    TEST_CASE("complete item codecs bypass conflicting class tag metadata") {
        conflicting_tags       source;
        std::vector<std::byte> output;
        auto                   input = to_bytes("c701");

        conflicting_tags destination;
        destination.number = 77;

        SUBCASE("ordinary") {
            REQUIRE(make_encoder<number_codec>(output)(source));
            REQUIRE(make_decoder<number_codec>(input)(destination));
        }

        SUBCASE("resumable") {
            auto enc     = make_resumable_encoder<number_codec>(output);
            auto encoded = enc(source);
            REQUIRE(encoded.done());
            REQUIRE(encoded.result());

            auto dec     = make_resumable_decoder<number_codec>(input);
            auto decoded = dec(destination);
            REQUIRE(decoded.done());
            REQUIRE(decoded.result());
        }

        CHECK_EQ(to_hex(output), "c701");
        CHECK_EQ(destination.number, 1U);
    }

    TEST_CASE_TEMPLATE("numeric metadata preserves admitted conversion qualifiers", Tagged, mutable_conversion_tagged,
                       rvalue_conversion_tagged) {
        SUBCASE("default results") { check_qualified_numeric_metadata<Tagged, default_options>(); }
        SUBCASE("byte count results") { check_qualified_numeric_metadata<Tagged, count_options>(); }
    }

    TEST_CASE_TEMPLATE("automatic wrapper tags retain rvalue codec dispatch", Tagged, member_static_tagged, member_dynamic_tagged) {
        std::vector<std::byte> output;
        auto                   enc     = make_encoder_with_options<count_options, rvalue_tag_codec>(output);
        const auto             encoded = enc(Tagged{});
        REQUIRE(encoded);
        CHECK_EQ(*encoded, 3U);
        CHECK_EQ(to_hex(output), "d86401");
        CHECK_EQ(enc.rvalue_tag_encodes, 1U);

        const auto input = to_bytes("d86401");
        auto       dec   = make_decoder_with_options<count_options, rvalue_tag_codec>(input);
        Tagged     destination;
        destination.number = 77;
        const auto decoded = dec(destination);
        REQUIRE(decoded);
        CHECK_EQ(*decoded, 3U);
        CHECK_EQ(destination.number, 1U);
        CHECK_EQ(dec.rvalue_tag_decodes, 1U);
    }

    TEST_CASE_TEMPLATE("custom integral tag metadata encodes and validates a tag item", Options, default_options, count_options) {
        std::vector<std::byte> output;
        integral_tagged        source;
        const auto             encoded = make_encoder_with_options<Options>(output)(source);
        REQUIRE(encoded);
        CHECK_EQ(to_hex(output), "d86401");

        const auto      input = to_bytes("d86401");
        integral_tagged destination;
        destination.number = 77;
        auto       dec     = make_decoder_with_options<Options>(input);
        const auto decoded = dec(destination);
        REQUIRE(decoded);
        CHECK_EQ(destination.number, 1U);
        CHECK(dec.tell() == input.cend());

        if constexpr (detail::returns_byte_count_v<typename Options::return_type>) {
            CHECK_EQ(*encoded, 3U);
            CHECK_EQ(*decoded, 3U);
        }
    }

    TEST_CASE_TEMPLATE("custom integral tags work in variants and nested containers", Options, default_options, count_options) {
        integral_tagged source;
        source.number = 24;
        std::variant<unsigned, integral_tagged> source_variant{source};
        std::vector<std::byte>                  output;
        const auto                              encoded = make_encoder_with_options<Options>(output)(source_variant);
        REQUIRE(encoded);
        CHECK_EQ(to_hex(output), "d8641818");

        const auto                              input = to_bytes("d8641818");
        std::variant<unsigned, integral_tagged> destination{7U};
        const auto                              decoded = make_decoder_with_options<Options>(input)(destination);
        REQUIRE(decoded);
        REQUIRE(std::holds_alternative<integral_tagged>(destination));
        CHECK_EQ(std::get<integral_tagged>(destination).number, 24U);

        // An indefinite container redispatches a consumed initial byte to each customization.
        const auto                   nested_input = to_bytes("9fd86401d8641818ff");
        std::vector<integral_tagged> nested;
        const auto                   nested_decoded = make_decoder_with_options<Options>(nested_input)(nested);
        REQUIRE(nested_decoded);
        REQUIRE_EQ(nested.size(), 2U);
        CHECK_EQ(nested[0].number, 1U);
        CHECK_EQ(nested[1].number, 24U);

        if constexpr (detail::returns_byte_count_v<typename Options::return_type>) {
            CHECK_EQ(*encoded, 4U);
            CHECK_EQ(*decoded, 4U);
            CHECK_EQ(*nested_decoded, 9U);
        }
    }

    TEST_CASE_TEMPLATE("custom enum tag metadata encodes and validates its tag number", Options, default_options, count_options) {
        std::vector<std::byte> output;
        const auto             encoded = make_encoder_with_options<Options>(output)(enum_tagged{});
        REQUIRE(encoded);
        CHECK_EQ(to_hex(output), "d86401");

        const auto  input = to_bytes("d86401");
        enum_tagged destination;
        destination.number = 77;
        const auto decoded = make_decoder_with_options<Options>(input)(destination);
        REQUIRE(decoded);
        CHECK_EQ(destination.number, 1U);

        const auto wrong_tag = to_bytes("d86501");
        destination.number   = 77;
        const auto rejected  = make_decoder_with_options<Options>(wrong_tag)(destination);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error() == status_code::no_match_for_tag);
        CHECK_EQ(destination.number, 77U);

        if constexpr (detail::returns_byte_count_v<typename Options::return_type>) {
            CHECK_EQ(*encoded, 3U);
            CHECK_EQ(*decoded, 3U);
        }
    }

    TEST_CASE_TEMPLATE("custom integral tags reject wrong or malformed tag headers", Options, default_options, count_options) {
        struct failure {
            const char *wire;
            status_code expected_status;
            std::size_t consumed;
        };

        for (const auto &test : {
                 failure{"186401", status_code::no_match_for_tag_on_buffer, 1},
                 failure{"d86501", status_code::no_match_for_tag, 2},
                 failure{"d8", status_code::incomplete, 1},
                 failure{"dc01", status_code::invalid_additional_info, 1},
                 failure{"d864", status_code::incomplete, 2},
                 failure{"d864f5", status_code::no_match_for_uint_on_buffer, 3},
             }) {
            CAPTURE(test.wire);
            const auto      input = to_bytes(test.wire);
            integral_tagged destination;
            destination.number = 77;
            auto       dec     = make_decoder_with_options<Options>(input);
            const auto result  = dec(destination);
            REQUIRE_FALSE(result);
            CHECK(result.error() == test.expected_status);
            CHECK_EQ(destination.number, 77U);
            CHECK(dec.tell() == input.cbegin() + static_cast<std::ptrdiff_t>(test.consumed));
        }
    }

    TEST_CASE_TEMPLATE("single tag sources preserve tag item dispatch", Tagged, member_static_tagged, member_dynamic_tagged,
                       adl_integral_tagged, adl_static_tagged, adl_dynamic_tagged, convertible_tagged, specialized_tagged, private_tagged) {
        std::vector<std::byte> output;
        Tagged                 source;
        REQUIRE(make_encoder(output)(source));
        CHECK_EQ(to_hex(output), "d86401");

        const auto input = to_bytes("d86401");
        Tagged     destination;
        destination.number = 77;
        REQUIRE(make_decoder(input)(destination));
        CHECK_EQ(destination.number, 1U);
    }

    TEST_CASE("runtime member tags validate the caller supplied expected tag") {
        member_dynamic_tagged source;
        source.cbor_tag.cbor_tag = 200;
        std::vector<std::byte> output;
        REQUIRE(make_encoder(output)(source));
        CHECK_EQ(to_hex(output), "d8c801");

        const auto            input = to_bytes("d8c801");
        member_dynamic_tagged destination;
        destination.cbor_tag.cbor_tag = 200;
        destination.number            = 77;
        REQUIRE(make_decoder(input)(destination));
        CHECK_EQ(destination.number, 1U);
        CHECK_EQ(destination.cbor_tag.cbor_tag, 200U);

        member_dynamic_tagged mismatch;
        mismatch.number   = 77;
        const auto result = make_decoder(input)(mismatch);
        REQUIRE_FALSE(result);
        CHECK(result.error() == status_code::no_match_for_tag);
        CHECK_EQ(mismatch.number, 77U);
        CHECK_EQ(mismatch.cbor_tag.cbor_tag, 100U);
    }

    TEST_CASE_TEMPLATE("tag functions retain explicitly tagged customization behavior", Options, default_options, count_options) {
        std::vector<std::byte> output;
        const auto             encoded = make_encoder_with_options<Options>(output)(function_tagged{});
        REQUIRE(encoded);
        CHECK_EQ(to_hex(output), "d86401");

        const auto      input = to_bytes("d86401");
        function_tagged destination;
        destination.number = 77;
        const auto decoded = make_decoder_with_options<Options>(input)(destination);
        REQUIRE(decoded);
        CHECK_EQ(destination.number, 1U);

        if constexpr (detail::returns_byte_count_v<typename Options::return_type>) {
            CHECK_EQ(*encoded, 3U);
            CHECK_EQ(*decoded, 3U);
        }
    }
}
