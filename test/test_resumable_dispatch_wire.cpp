#include "require_optional.h"

#include <algorithm>
#include <array>
#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <cstdint>
#include <doctest/doctest.h>
#include <list>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace ct = cbor::tags;

#if CBOR_TAGS_HAS_NAMED_REFLECTION
// Boost.PFR needs external linkage for field names on MSVC.
namespace resumable_dispatch_test {
struct reading {
    int value;
};
} // namespace resumable_dispatch_test
#endif

// Internal tuple operations have no customization point in the field's namespace.
namespace group_adl_test {
struct field {
    int value;
};

struct record {
    ct::static_tag<10> cbor_tag;
    field              item;
};

void tuple_tail(const std::tuple<const ct::static_tag<10> &, const field &> &) = delete;
void tuple_tail(std::tuple<ct::static_tag<10>, field> &)                       = delete;

template <typename Record, typename Tuple> void aggregate_payload(Tuple &) = delete;
} // namespace group_adl_test

namespace {

struct point {
    int x;
    int y;
};

// The resumable hook adapters need to construct each codec independently of Self.
// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct reverse_point : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;
    // A materialized vector<bool> proxy must never reach a mutable overload.
    void encode(bool &) = delete;

    void encode(std::uint32_t &n) { static_cast<Self &>(*this).encode(std::uint64_t{n} + 1); }
    void encode(std::vector<int> &) { static_cast<Self &>(*this).encode(7); }
    void encode(point &p) { static_cast<Self &>(*this).encode(ct::wrap_as_array{p.y, p.x}); }
};

// Prefix each point with the selected overload so structural encoding cannot match.
template <typename Self> struct point_overloads : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;
    void encode(point &p) { static_cast<Self &>(*this).encode(ct::wrap_as_array{1, p.x, p.y}); }
    void encode(const point &p) { static_cast<Self &>(*this).encode(ct::wrap_as_array{2, p.x, p.y}); }
    void encode(point &&p) { static_cast<Self &>(*this).encode(ct::wrap_as_array{3, p.x, p.y}); }
};

template <typename Self> struct temporary_codec : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;
    void encode(std::string_view &&key) { static_cast<Self &>(*this).encode(std::string{key == "value" ? "v" : "?"}); }
    void encode(point &&p) { static_cast<Self &>(*this).encode(ct::wrap_as_array{p.y, p.x}); }
    void encode(std::uint32_t &&n) { static_cast<Self &>(*this).encode(std::uint64_t{n} + 1); }
};

// A plain mixin would only take a string through a conversion.
template <typename Self> struct view_codec {
    void encode(std::string_view) { static_cast<Self &>(*this).encode(7); }
};

template <typename Self> struct reject_tag : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;
    void observe_encoded_cbor_tag(std::uint64_t tag) {
        if (tag == 10)
            throw ct::detail::encode_status_exception{ct::status_code::size_limit_exceeded};
    }
};

template <typename Self> struct no_explicit_null : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;
    void encode(std::nullptr_t &&) = delete;
};

template <typename Self> struct tagged_group : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;

    void encode(ct::as_array &&header) {
        auto &encoder = static_cast<Self &>(*this);
        encoder.encode(ct::static_tag<7>{});
        encoder.encode(std::as_const(header));
    }
};

template <typename Self> struct replace_tag : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;

    void encode(const ct::static_tag<10> &) { static_cast<Self &>(*this).encode(ct::static_tag<11>{}); }
    void encode(ct::static_tag<10> &) { static_cast<Self &>(*this).encode(ct::static_tag<12>{}); }
    void encode(const ct::dynamic_tag<std::uint64_t> &) { static_cast<Self &>(*this).encode(ct::static_tag<13>{}); }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

struct inline_pair {
    static constexpr std::uint64_t cbor_tag = 10;
    int                            x;
    int                            y;
};

struct field_pair {
    ct::static_tag<10> cbor_tag;
    int                x;
    int                y;
};

struct ten_with_hook {
    static constexpr std::uint64_t cbor_tag = 10;
    int                            value;

    template <typename Encoder> auto encode(Encoder &encoder) const { return encoder(value); }

    template <typename Encoder> ct::resumable<ct::status_code> resumable_encode(Encoder &encoder) const {
        co_return co_await encoder(value);
    }
};

// Obtain the original value category on every call, including after a split.
template <template <typename> typename Codec, typename Make>
void check_encoding_splits(Make make_value, std::initializer_list<unsigned> expected) {
    std::vector<std::byte> wire;
    for (auto byte : expected)
        wire.push_back(static_cast<std::byte>(byte));

    std::vector<std::byte> ordinary;
    REQUIRE(ct::make_encoder<Codec>(ordinary)(make_value()));
    REQUIRE(ordinary == wire);

    for (std::size_t split = 0; split <= wire.size(); ++split) {
        CAPTURE(split);
        std::vector<std::byte>          bytes(wire.size());
        std::list<std::span<std::byte>> output{std::span{bytes}.first(split)};
        auto                            encoder   = ct::make_resumable_encoder<Codec>(output);
        auto                            operation = encoder(make_value());
        if (split != bytes.size()) {
            REQUIRE_FALSE(operation.done());
            output.push_back(std::span{bytes}.subspan(split));
            REQUIRE(operation.resume() == ct::resume_state::done);
        }
        REQUIRE(operation.result());
        CHECK(bytes == wire);
    }
}

struct packet {
    int value{};
    packet() = default;
    explicit packet(int n) : value(n) {}
};

struct derived_packet : packet {
    using packet::packet;
};

// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct packet_category : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;
    void encode(const packet &) { static_cast<Self &>(*this).encode(1U); }
    void encode(packet &&) { static_cast<Self &>(*this).encode(2U); }
};

// Each native hook has exactly the behavior of its matching ordinary overload.
template <typename Self> struct broad_codec : ct::codec::base<Self> {
    using ct::codec::base<Self>::encode;
    using ct::codec::base<Self>::decode;

    template <typename T>
        requires std::same_as<T, packet>
    void encode(const T &value) {
        static_cast<Self &>(*this).encode(value.value + 100);
    }
    template <typename T>
        requires std::same_as<T, packet>
    ct::status_code decode(T &value) {
        int        next{};
        const auto status = static_cast<Self &>(*this).decode(next);
        if (status == ct::status_code::success)
            value.value = next + 100;
        return status;
    }
    template <typename T>
        requires std::same_as<T, packet>
    ct::resumable<ct::status_code> resumable_encode(const T &value) {
        const int next = value.value + 100;
        co_return co_await static_cast<Self &>(*this)(next);
    }
    template <typename T>
        requires std::same_as<T, packet>
    ct::resumable<ct::status_code> resumable_decode(T &value) {
        int        next{};
        const auto status = co_await static_cast<Self &>(*this)(next);
        if (status == ct::status_code::success)
            value.value = next + 100;
        co_return status;
    }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct exact_codec : ct::codec::base<Self> {
    using ct::codec::base<Self>::encode;
    using ct::codec::base<Self>::decode;

    void            encode(const packet &value) { static_cast<Self &>(*this).encode(value.value + 200); }
    ct::status_code decode(packet &value) {
        int        next{};
        const auto status = static_cast<Self &>(*this).decode(next);
        if (status == ct::status_code::success)
            value.value = next + 200;
        return status;
    }
    ct::resumable<ct::status_code> resumable_encode(const packet &value) {
        const int next = value.value + 200;
        co_return co_await static_cast<Self &>(*this)(next);
    }
    ct::resumable<ct::status_code> resumable_decode(packet &value) {
        int        next{};
        const auto status = co_await static_cast<Self &>(*this)(next);
        if (status == ct::status_code::success)
            value.value = next + 200;
        co_return status;
    }
};

template <template <typename> typename... Codecs> void check_overloads() {
    const std::array input{std::byte{0x18}, std::byte{0x2a}};
    packet           ordinary;
    REQUIRE(ct::make_decoder<Codecs...>(input)(ordinary));
    REQUIRE(ordinary.value == 242);

    for (std::size_t split = 0; split <= input.size(); ++split) {
        CAPTURE(split);
        std::list<std::span<const std::byte>> chunks{std::span{input}.first(split)};
        auto                                  decoder = ct::make_resumable_decoder<Codecs...>(chunks);
        std::optional<packet>                 decoded;
        auto                                  operation = decoder(decoded);
        if (split != input.size()) {
            REQUIRE_FALSE(operation.done());
            chunks.push_back(std::span{input}.subspan(split));
            operation.resume();
        }
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        const auto &packet_value = require_optional(decoded);
        CHECK(packet_value.value == 242);
    }

    const packet           value{7};
    const std::array       expected{std::byte{0x18}, std::byte{0xcf}};
    std::vector<std::byte> ordinary_output;
    REQUIRE(ct::make_encoder<Codecs...>(ordinary_output)(value));
    CHECK(std::ranges::equal(ordinary_output, expected));
    for (std::size_t split = 0; split <= expected.size(); ++split) {
        CAPTURE(split);
        std::array<std::byte, 2>        bytes{};
        std::list<std::span<std::byte>> chunks{std::span{bytes}.first(split)};
        auto                            encoder   = ct::make_resumable_encoder<Codecs...>(chunks);
        auto                            operation = encoder(value);
        if (split != bytes.size()) {
            REQUIRE_FALSE(operation.done());
            chunks.push_back(std::span{bytes}.subspan(split));
            operation.resume();
        }
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(bytes == expected);
    }
}

using inner = std::variant<std::uint32_t, std::string>;
using outer = std::variant<inner, bool>;

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct inner_codec : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;
    ct::status_code decode(inner &value, ct::major_type major, std::byte info) {
        if (major == ct::major_type::TextString) {
            std::string text;
            const auto  status = static_cast<Self &>(*this).decode(text, major, info);
            if (status == ct::status_code::success)
                value = std::move(text);
            return status;
        }
        std::uint32_t next{};
        const auto    status = static_cast<Self &>(*this).decode(next, major, info);
        if (status == ct::status_code::success)
            value = next + 1000;
        return status;
    }
};

// Every tag number the decoder tells its observers about
std::vector<std::uint64_t> observed_tags;

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct tag_log : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code observe_decoded_cbor_tag(std::uint64_t tag) {
        observed_tags.push_back(tag);
        return ct::status_code::success;
    }
};

struct ten {
    static constexpr std::uint64_t cbor_tag = 10;
    int                            value{};
};
struct thousand {
    static constexpr std::uint64_t cbor_tag = 1000;
    int                            value{};
};
struct eleven {
    static constexpr std::uint64_t cbor_tag = 11;
    std::string                    text;
};
using tagged_choice = std::variant<ten, thousand, eleven, int>;

// The other direction: an inner's number is written 1000 higher
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct inner_writer : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;
    void encode(const inner &value) {
        auto &self = static_cast<Self &>(*this);
        if (const auto *text = std::get_if<std::string>(&value))
            self.encode(*text);
        else
            self.encode(std::get<std::uint32_t>(value) + 1000);
    }
};

} // namespace

namespace cbor::tags {
template <typename Self> struct resumable_retry_traits<std::uint32_t, reverse_point<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<std::vector<int>, reverse_point<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<point, reverse_point<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<point, point_overloads<Self>> {
    static constexpr bool encode = true;
};

template <typename Self> struct resumable_retry_traits<derived_packet, packet_category<Self>> {
    static constexpr bool encode = true;
};

template <typename Self> struct resumable_retry_traits<std::string_view, temporary_codec<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<point, temporary_codec<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<std::uint32_t, temporary_codec<Self>> {
    static constexpr bool encode = true;
};
template <typename T, typename Self> struct resumable_retry_traits<T, reject_tag<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<as_array, tagged_group<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<static_tag<10>, replace_tag<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<dynamic_tag<std::uint64_t>, replace_tag<Self>> {
    static constexpr bool encode = true;
};

template <typename Self> struct resumable_retry_traits<inner, inner_codec<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<inner, inner_writer<Self>> {
    static constexpr bool encode = true;
};
// tag_log only listens. Reading a header again for it is as good as the first time
template <typename T, typename Self> struct resumable_retry_traits<T, tag_log<Self>> {
    static constexpr bool decode = true;
};
} // namespace cbor::tags

TEST_SUITE("cbor_wire/resumable") {
    TEST_CASE("mutable codec selection matches the argument at every output split") {
        point value{.x = 1, .y = 2};
        check_encoding_splits<reverse_point>([&]() -> point & { return value; }, {0x82, 2, 1});
        check_encoding_splits<reverse_point>([&]() -> const point & { return value; }, {0x82, 1, 2});
        check_encoding_splits<reverse_point>([] { return point{.x = 1, .y = 2}; }, {0x82, 1, 2});
        check_encoding_splits<reverse_point>([] { return std::uint32_t{1}; }, {1});
    }

    TEST_CASE("one codec distinguishes mutable, const and temporary points at every output split") {
        point value{.x = 4, .y = 5};
        check_encoding_splits<point_overloads>([&]() -> point & { return value; }, {0x83, 1, 4, 5});
        check_encoding_splits<point_overloads>([&]() -> const point & { return value; }, {0x83, 2, 4, 5});
        check_encoding_splits<point_overloads>([] { return point{.x = 4, .y = 5}; }, {0x83, 3, 4, 5});
    }

    TEST_CASE("a converted temporary keeps its value category across retries") {
        const derived_packet value{0};
        check_encoding_splits<packet_category>([&]() -> const derived_packet & { return value; }, {1});
        check_encoding_splits<packet_category>([] { return derived_packet{0}; }, {2});
    }

    TEST_CASE("a temporary codec receives owned arguments and generated values as rvalues") {
        check_encoding_splits<temporary_codec>([] { return point{.x = 1, .y = 2}; }, {0x82, 2, 1});
        check_encoding_splits<temporary_codec>([] { return ct::as_array_range(std::views::iota(std::uint32_t{1}, std::uint32_t{3})); },
                                               {0x82, 2, 3});
    }

#if CBOR_TAGS_HAS_NAMED_REFLECTION
    TEST_CASE("named maps pass generated keys to the temporary overload") {
        resumable_dispatch_test::reading data{7};
        check_encoding_splits<temporary_codec>([&] { return ct::as_named_map{data}; }, {0xa1, 0x61, 'v', 7});
    }
#endif

    TEST_CASE("a temporary string keeps the core overload ahead of a converting codec") {
        check_encoding_splits<view_codec>([] { return std::string{"hi"}; }, {0x62, 'h', 'i'});
    }

    TEST_CASE("an ordinary tag observer can reject numeric record metadata") {
        ten                    value{1};
        std::vector<std::byte> ordinary, resumed;
        const auto             result = ct::make_encoder<reject_tag>(ordinary)(value);
        REQUIRE_FALSE(result);
        CHECK(result.error() == ct::status_code::size_limit_exceeded);

        auto encoder   = ct::make_resumable_encoder<reject_tag>(resumed);
        auto operation = encoder(value);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ct::status_code::size_limit_exceeded);
        CHECK(operation.committed_bytes() == 0);
    }

    TEST_CASE("an empty optional writes null without dispatching a nullptr argument") {
        check_encoding_splits<no_explicit_null>([] { return std::optional<int>{}; }, {0xf6});
        check_encoding_splits<no_explicit_null>([] { return std::optional<int>{7}; }, {7});
    }

    TEST_CASE("tag wrappers dispatch only for explicit tags and tagged tuples") {
        struct tagged_field {
            ct::static_tag<10> cbor_tag;
            int                value;
        };
        ten           inline_tag{1};
        tagged_field  field{.cbor_tag = {}, .value = 1};
        ten_with_hook hooked{1};
        auto          tuple = std::tuple{ct::static_tag<10>{}, 1};

        check_encoding_splits<replace_tag>([&]() -> auto & { return inline_tag; }, {0xca, 1});
        check_encoding_splits<replace_tag>([&]() -> auto & { return field; }, {0xca, 1});
        check_encoding_splits<replace_tag>([&]() -> auto & { return hooked; }, {0xca, 1});
        check_encoding_splits<replace_tag>([&]() -> auto & { return tuple; }, {0xcb, 1});
        check_encoding_splits<replace_tag>([&] { return std::tie(field.cbor_tag, field.value); }, {0xcc, 1});
        check_encoding_splits<replace_tag>([&]() -> auto & { return field.cbor_tag; }, {0xcc});
    }

    TEST_CASE("implicit group headers dispatch through the ordinary array header overload") {
        check_encoding_splits<tagged_group>([] { return point{.x = 1, .y = 2}; }, {0xc7, 0x82, 1, 2});
        check_encoding_splits<tagged_group>([] { return std::tuple{1, 2}; }, {0xc7, 0x82, 1, 2});
        check_encoding_splits<tagged_group>([] { return ct::wrap_as_array{1, 2}; }, {0x82, 1, 2});
    }

    TEST_CASE("implicit array headers count only the fields following a tag") {
        check_encoding_splits<tagged_group>([] { return ten{1}; }, {0xca, 1});
        check_encoding_splits<tagged_group>([] { return inline_pair{.x = 1, .y = 2}; }, {0xca, 0xc7, 0x82, 1, 2});
        check_encoding_splits<tagged_group>([] { return field_pair{.cbor_tag = {}, .x = 1, .y = 2}; }, {0xca, 0xc7, 0x82, 1, 2});
        check_encoding_splits<tagged_group>([] { return std::tuple{ct::static_tag<10>{}, 1, 2}; }, {0xca, 0xc7, 0x82, 1, 2});
    }

    TEST_CASE("tagged records and tuples ignore unrelated application tuple helpers") {
        using group_adl_test::record;
        check_encoding_splits<tagged_group>([] { return record{.cbor_tag = {}, .item = {1}}; }, {0xca, 1});
        check_encoding_splits<tagged_group>([] { return std::tuple{ct::static_tag<10>{}, group_adl_test::field{1}}; }, {0xca, 1});

        const std::array bytes{std::byte{0xca}, std::byte{1}};
        record           ordinary{};
        REQUIRE(ct::make_decoder(bytes)(ordinary));
        CHECK(ordinary.item.value == 1);

        std::list<std::span<const std::byte>> input{std::span{bytes}.first(1)};
        auto                                  decoder = ct::make_resumable_decoder(input);
        record                                resumed{};
        auto                                  operation = decoder(resumed);
        REQUIRE_FALSE(operation.done());

        input.emplace_back(std::span{bytes}.last(1));
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(resumed.item.value == 1);
    }

    TEST_CASE("an explicit array around a tuple preserves nested implicit headers") {
        auto pair = std::tuple{1, 2};
        check_encoding_splits<tagged_group>([&] { return ct::wrap_as_array{pair}; }, {0x82, 1, 2});
        check_encoding_splits<tagged_group>([] { return ct::wrap_as_array{std::tuple{1, 2}}; }, {0x81, 0xc7, 0x82, 1, 2});
    }

    TEST_CASE("structural encoders bind nested fields as const and explicit ranges preserve mutable references") {
        auto check = [](auto &value, std::initializer_list<unsigned> expected) {
            std::vector<std::byte> bytes;
            for (auto byte : expected)
                bytes.push_back(static_cast<std::byte>(byte));

            std::vector<std::byte> ordinary, resumed;
            REQUIRE(ct::make_encoder<reverse_point>(ordinary)(value));
            CHECK(ordinary == bytes);
            auto encoder = ct::make_resumable_encoder<reverse_point>(resumed);
            REQUIRE(encoder(value).result());
            CHECK(resumed == bytes);
        };

        point                    value{.x = 1, .y = 2};
        std::optional<point>     optional{value};
        std::variant<point, int> variant{value};
        struct record {
            point field;
        } aggregate{value};
        auto tuple   = std::tie(value);
        auto wrapped = ct::wrap_as_array{value};
        check(optional, {0x82, 1, 2});
        check(variant, {0x82, 1, 2});
        check(aggregate, {0x82, 1, 2});
        check(tuple, {0x82, 1, 2});
        check(wrapped, {0x81, 0x82, 1, 2});

        std::vector<point>   values{value};
        std::span            view{values};
        std::map<int, point> mapping{{3, value}};
        check(values, {0x81, 0x82, 1, 2});
        check(view, {0x81, 0x82, 1, 2});
        check(mapping, {0xa1, 3, 0x82, 1, 2});

        std::vector<std::uint32_t> numbers{1, 2};
        auto                       range = ct::as_array_range(numbers);
        check(numbers, {0x82, 1, 2});
        check(range, {0x82, 2, 3});
        auto bounded_range = ct::as_bounded_size<1, 4>(range);
        check(bounded_range, {0x82, 2, 3});

        // Generated values and materialized proxies cannot bind to a mutable reference.
        auto generated = ct::as_array_range(std::views::iota(std::uint32_t{1}, std::uint32_t{3}));
        check(generated, {0x82, 1, 2});

        auto nested =
            ct::as_array_range(std::views::single(1) | std::views::transform([](int) {
                                   return ct::as_array_range(std::views::iota(1, 3) | std::views::filter([](int) { return true; }));
                               }));
        check(nested, {0x81, 0x9f, 1, 2, 0xff});

        std::vector<bool> flags{true, false};
        auto              bits = ct::as_array_range(flags);
        check(bits, {0x82, 0xf5, 0xf4});

        std::vector<int> items{1, 2};
        auto             fixed   = ct::as_bounded_size<1, 4>(items);
        auto             dynamic = ct::as_bounded_size(items, 1, 4);
        check(items, {7});
        check(fixed, {0x82, 1, 2});
        check(dynamic, {0x82, 1, 2});
    }

    TEST_CASE("mixin overload resolution is independent of installation order") {
        check_overloads<broad_codec, exact_codec>();
        check_overloads<exact_codec, broad_codec>();
    }

    TEST_CASE("nested variant selection preserves the ordinary codec route") {
        const std::array input{std::byte{0x19}, std::byte{0x01}, std::byte{0x00}, std::byte{0x07}};
        inner            direct;
        REQUIRE(ct::make_decoder<inner_codec>(input)(direct));
        REQUIRE(std::get<0>(direct) == 1256);

        // Direct and optional values still use the codec in resumable mode.
        // A value of its own: direct already holds 1256 from above
        inner resumed;
        auto  direct_decoder   = ct::make_resumable_decoder<inner_codec>(input);
        auto  direct_operation = direct_decoder(resumed);
        REQUIRE(direct_operation.done());
        REQUIRE(direct_operation.result());
        CHECK(std::get<0>(resumed) == 1256);
        std::optional<inner> optional;
        auto                 optional_decoder   = ct::make_resumable_decoder<inner_codec>(input);
        auto                 optional_operation = optional_decoder(optional);
        REQUIRE(optional_operation.done());
        REQUIRE(optional_operation.result());
        const auto &inner_value = require_optional(optional);
        CHECK(std::get<0>(inner_value) == 1256);

        outer ordinary;
        int   trailer{};
        REQUIRE(ct::make_decoder<inner_codec>(input)(ordinary, trailer));
        REQUIRE(std::get<0>(std::get<0>(ordinary)) == 256);
        REQUIRE(trailer == 7);

        for (std::size_t split = 0; split <= input.size(); ++split) {
            CAPTURE(split);
            std::list<std::span<const std::byte>> chunks{std::span{input}.first(split)};
            auto                                  decoder = ct::make_resumable_decoder<inner_codec>(chunks);
            outer                                 decoded;
            trailer        = 0;
            auto operation = decoder(decoded, trailer);
            if (split != input.size()) {
                REQUIRE_FALSE(operation.done());
                chunks.push_back(std::span{input}.subspan(split));
                operation.resume();
            }
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == input.size());
            CHECK(std::get<0>(std::get<0>(decoded)) == 256);
            CHECK(trailer == 7);
        }
    }

    TEST_CASE("a tag observer hears once of the tag of a variant alternative") {
        struct sample {
            std::vector<std::byte> wire;
            std::uint64_t          tag;
            std::size_t            alternative;
        };
        const std::array samples{
            // 10(5), 1000(5) with two more bytes of tag number, 11("abc")
            sample{.wire = {std::byte{0xca}, std::byte{0x05}}, .tag = 10, .alternative = 0},
            sample{.wire = {std::byte{0xd9}, std::byte{0x03}, std::byte{0xe8}, std::byte{0x05}}, .tag = 1000, .alternative = 1},
            sample{.wire        = {std::byte{0xcb}, std::byte{0x63}, std::byte{0x61}, std::byte{0x62}, std::byte{0x63}},
                   .tag         = 11,
                   .alternative = 2},
        };

        for (const auto &[wire, tag, alternative] : samples) {
            CAPTURE(tag);
            const std::vector<std::uint64_t> once{tag};

            SUBCASE("from an ordinary decoder") {
                observed_tags.clear();
                tagged_choice decoded;
                auto          decoder = ct::make_decoder<tag_log>(wire);
                auto          result  = decoder(decoded);
                REQUIRE(result);
                CHECK(decoded.index() == alternative);
                CHECK(observed_tags == once);
            }

            SUBCASE("from a resumable decoder over one block of input") {
                observed_tags.clear();
                tagged_choice decoded;
                auto          decoder   = ct::make_resumable_decoder<tag_log>(wire);
                auto          operation = decoder(decoded);
                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(decoded.index() == alternative);
                CHECK(observed_tags == once);
            }

            SUBCASE("from a resumable decoder, with the input split at every byte") {
                for (std::size_t split = 0; split <= wire.size(); ++split) {
                    CAPTURE(split);
                    observed_tags.clear();

                    std::list<std::span<const std::byte>> chunks{std::span{wire}.first(split)};
                    auto                                  decoder = ct::make_resumable_decoder<tag_log>(chunks);
                    tagged_choice                         decoded;
                    auto                                  operation = decoder(decoded);
                    if (split != wire.size()) {
                        REQUIRE_FALSE(operation.done());
                        chunks.push_back(std::span{wire}.subspan(split));
                        operation.resume();
                    }

                    REQUIRE(operation.done());
                    REQUIRE(operation.result());
                    CHECK(decoded.index() == alternative);
                    CHECK(observed_tags == once);
                }
            }
        }
    }

    TEST_CASE("an encoder applies the codec of a variant that is an alternative of another") {
        // The decoders above leave inner's codec out there. Both encoders
        // call it: 7 is written as 1007, which is 19 03 ef
        const outer                  value{inner{std::uint32_t{7}}};
        const std::vector<std::byte> expected{std::byte{0x19}, std::byte{0x03}, std::byte{0xef}};

        std::vector<std::byte> ordinary;
        auto                   encoder = ct::make_encoder<inner_writer>(ordinary);
        auto                   result  = encoder(value);
        REQUIRE(result);
        CHECK(ordinary == expected);

        std::vector<std::byte> resumed;
        auto                   resumable_encoder = ct::make_resumable_encoder<inner_writer>(resumed);
        auto                   operation         = resumable_encoder(value);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(resumed == expected);
    }
}
