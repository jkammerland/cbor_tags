#include <array>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <doctest/doctest.h>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <variant>
#include <vector>

using namespace cbor::tags;

namespace {

struct empty_item {};
struct recursive_item {
    std::vector<recursive_item> children;
};

struct null_item {
    template <typename Decoder> auto decode(Decoder &dec) {
        std::nullptr_t value{};
        return dec(value);
    }
};

template <typename Self> struct mutable_item_codec : codec::encoder_base<Self> {
    using codec::encoder_base<Self>::encode;

    void encode(empty_item &) { static_cast<Self &>(*this).encode(nullptr); }

  private:
    friend Self;
    mutable_item_codec() = default;
};

struct empty_item_less {
    bool operator()(const empty_item &, const empty_item &) const { return false; }
};

struct pair_item {
    unsigned first;
    unsigned second;
};
struct tagged_pair_item {
    static constexpr std::uint64_t cbor_tag = 42;
    unsigned                       first;
    unsigned                       second;
};

// This codec deliberately gives an otherwise empty aggregate one complete item.
template <typename Self> struct empty_item_codec : codec::base<Self> {
    using codec::base<Self>::encode;
    using codec::base<Self>::decode;

    void encode(const empty_item &) { static_cast<Self &>(*this).encode(nullptr); }

    status_code decode(empty_item &) {
        std::nullptr_t value{};
        return static_cast<Self &>(*this).decode(value);
    }

    status_code decode(empty_item &, major_type major, std::byte info) {
        std::nullptr_t value{};
        return static_cast<Self &>(*this).decode(value, major, info);
    }

  private:
    friend Self;
    empty_item_codec() = default;
};

// Preserve the installed mixin's original Self, including its constraints.
template <typename Self, unsigned Value> struct configured_encoder {
    auto encode(const empty_item &)
        requires std::derived_from<Self, configured_encoder>
    {
        return static_cast<Self &>(*this).encode(Value);
    }

    auto write_value() { return static_cast<Self &>(*this)(Value); }

    // The core array overload hides this identical signature.
    template <IsArray T> void encode(const T &) { static_cast<Self &>(*this).encode(Value); }

  private:
    friend Self;
    configured_encoder() = default;
};

// Looking up a member customization can instantiate its deduced return type.
struct uses_codec_helper {
    template <typename Encoder> auto encode(Encoder &enc) const { return enc.write_value(); }
};

template <typename Self> using configured = configured_encoder<Self, 7>;
using configured_output                   = decltype(make_encoder<configured>(std::declval<std::vector<std::byte> &>()));
static_assert(detail::BoundEncoderOverride<configured_output, const empty_item &>);
static_assert(!detail::BoundEncoderOverride<configured_output, const std::vector<empty_item> &>);
static_assert(!detail::BoundEncoderOverride<configured_output, const uses_codec_helper &>);

template <typename T> void check_empty_wire(T &value, const std::vector<std::byte> &wire) {
    std::vector<std::byte> bytes;
    auto                   enc = make_encoder(bytes);
    REQUIRE(enc(value));
    CHECK(bytes == wire);

    auto dec = make_decoder(wire);
    REQUIRE(dec(value));
    CHECK(dec.tell() == wire.end());
}

template <typename T> void check_count_wire(const std::vector<std::byte> &wire, std::size_t count) {
    T    value;
    auto dec = make_decoder(wire);
    REQUIRE(dec(value));
    CHECK_EQ(value.size(), count);
    CHECK(dec.tell() == wire.end());
}

template <typename T> void check_pair_wire(const std::vector<std::byte> &wire) {
    std::vector<T>         value{{1, 2}};
    std::vector<std::byte> bytes;
    const auto             count = make_encoder_with_options<Options<return_byte_count>>(bytes)(value);
    REQUIRE(count);
    CHECK_EQ(*count, wire.size());
    CHECK(bytes == wire);

    std::vector<T> decoded;
    auto           dec = make_decoder_with_options<Options<default_expected>>(wire);
    REQUIRE(dec(decoded));
    REQUIRE_EQ(decoded.size(), 1U);
    CHECK_EQ(decoded.front().first, 1U);
    CHECK_EQ(decoded.front().second, 2U);
    CHECK(dec.tell() == wire.end());
}

} // namespace

#if CBOR_TAGS_HAS_NAMED_REFLECTION
namespace named_shape_test {
struct record {
    unsigned   id;
    empty_item value;
};

template <typename Self> struct const_item_hook : codec::encoder_base<Self> {
    using codec::encoder_base<Self>::encode;

    template <typename T>
        requires std::same_as<T, const empty_item>
    resumable<status_code> resumable_encode(T &) {
        return static_cast<Self &>(*this)(nullptr);
    }
};

struct hook_item {
    template <typename Encoder> resumable<status_code> resumable_encode(Encoder &enc) const { return enc(nullptr); }
    template <typename Decoder> resumable<status_code> resumable_decode(Decoder &dec) {
        std::nullptr_t value{};
        co_return co_await dec(value);
    }
};
struct hook_record {
    unsigned  id;
    hook_item value;
};
} // namespace named_shape_test
#endif

TEST_SUITE("cbor_wire/container_item_shape") {
#if CBOR_TAGS_HAS_NAMED_REFLECTION
    TEST_CASE("named maps require exactly one item from the selected field codec") {
        std::vector<std::byte>         bytes;
        const named_shape_test::record source{9, {}};
        REQUIRE(make_encoder<empty_item_codec>(bytes)(as_named_map{source}));
        named_shape_test::record result{};
        REQUIRE(make_decoder<empty_item_codec>(bytes)(as_named_map{result}));
        CHECK_EQ(result.id, 9U);

        REQUIRE_FALSE(bytes.empty());
        bytes.pop_back();
        const auto truncated = make_decoder<empty_item_codec>(bytes)(as_named_map{result});
        REQUIRE_FALSE(truncated);
        CHECK_EQ(truncated.error(), status_code::incomplete);
    }

    TEST_CASE("resumable named fields select a const-only hook") {
        std::vector<std::byte>         bytes;
        const named_shape_test::record source{9, {}};
        auto                           enc    = make_resumable_encoder<named_shape_test::const_item_hook>(bytes);
        auto                           result = enc(as_named_map{source});
        REQUIRE(result.done());
        REQUIRE(result.result());

        named_shape_test::record decoded{};
        REQUIRE(make_decoder<empty_item_codec>(bytes)(as_named_map{decoded}));
        CHECK_EQ(decoded.id, source.id);
    }

    TEST_CASE("named map field validation honors resumable hooks") {
        std::vector<std::byte>        bytes;
        named_shape_test::hook_record source{9, {}};
        auto                          enc     = make_resumable_encoder(bytes);
        auto                          encoded = enc(as_named_map{source});
        REQUIRE(encoded.done());
        REQUIRE(encoded.result());

        named_shape_test::hook_record result{};
        auto                          dec     = make_resumable_decoder(bytes);
        auto                          decoded = dec(as_named_map{result});
        REQUIRE(decoded.done());
        REQUIRE(decoded.result());
        CHECK_EQ(result.id, 9U);
    }
#endif

    TEST_CASE("shared pointers accept complete custom payloads in the selected direction") {
        const auto             source = std::make_shared<empty_item>();
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder<codec::shared_ptr, mutable_item_codec>(bytes)(source));
        REQUIRE(bytes == std::vector{std::byte{0xd8}, std::byte{0x1c}, std::byte{0xf6}});

        std::shared_ptr<null_item> decoded;
        REQUIRE(make_decoder<codec::shared_ptr>(bytes)(decoded));
        CHECK(static_cast<bool>(decoded));
    }

    using empty_array = std::array<empty_item, 0>;
    TEST_CASE_TEMPLATE("shared pointers accept empty arrays and finite recursive values", Value, empty_array, recursive_item) {
        const std::vector<std::byte> bytes{std::byte{0xd8}, std::byte{0x1c}, std::byte{0x80}};
        std::shared_ptr<Value>       decoded;
        REQUIRE(make_decoder<codec::shared_ptr>(bytes)(decoded));
        REQUIRE(static_cast<bool>(decoded));

        std::vector<std::byte> output;
        REQUIRE(make_encoder<codec::shared_ptr>(output)(decoded));
        CHECK(output == bytes);
    }

    TEST_CASE("a shareable header alone never completes a reference table entry") {
        const std::vector<std::byte>       bytes{std::byte{0xd8}, std::byte{0x1c}};
        smart_ptr::shared_ptr_decode_scope table;
        auto                               dec = make_decoder<codec::shared_ptr>(bytes);
        dec.set_shared_ptr_scope(table);

        std::shared_ptr<int> value;
        const auto           result = dec(value);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::incomplete);

        // A terminal failure may leave a partially initialized entry.
        const auto entry = table.resolve(0);
        REQUIRE(entry);
        CHECK_EQ(entry->state, smart_ptr::shared_ptr_entry_state::encoding);
    }

    TEST_CASE("multi-field groups occupy one array item inside containers") {
        check_pair_wire<pair_item>({std::byte{0x81}, std::byte{0x82}, std::byte{0x01}, std::byte{0x02}});
        check_pair_wire<tagged_pair_item>(
            {std::byte{0x81}, std::byte{0xD8}, std::byte{0x2A}, std::byte{0x82}, std::byte{0x01}, std::byte{0x02}});
    }

    TEST_CASE("only zero-input iterations require a bound") {
        // One map side may be zero-width when the other side consumes input.
        const std::vector<std::byte> map_wire{std::byte{0xA3}, std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
        check_count_wire<std::multimap<empty_item, unsigned, empty_item_less>>(map_wire, 3);
        check_count_wire<std::map<unsigned, empty_item>>(map_wire, 3);

        const std::vector<std::byte>                         missing_map_payload{std::byte{0xA3}};
        std::multimap<empty_item, unsigned, empty_item_less> map;
        auto                                                 dec    = make_decoder(missing_map_payload);
        const auto                                           result = dec(map);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::incomplete);
        CHECK(map.empty());

        // Each iteration consumes the group header, even with zero-width members.
        const std::vector<std::byte> array_wire{std::byte{0x83}, std::byte{0x80}, std::byte{0x80}, std::byte{0x80}};
        check_count_wire<std::deque<as_array_any>>(array_wire, 3);
        check_count_wire<std::deque<std::tuple<empty_item, empty_item>>>(
            {std::byte{0x83}, std::byte{0x82}, std::byte{0x82}, std::byte{0x82}}, 3);
    }

    TEST_CASE("optional and variant entry points consume their own headers") {
        const std::vector<std::byte>          nulls{std::byte{0x83}, std::byte{0xF6}, std::byte{0xF6}, std::byte{0xF6}};
        std::deque<std::optional<empty_item>> values;
        auto                                  dec = make_decoder(nulls);
        REQUIRE(dec(values));
        REQUIRE_EQ(values.size(), 3U);
        CHECK_FALSE(values[0].has_value());
        CHECK_FALSE(values[1].has_value());
        CHECK_FALSE(values[2].has_value());
        CHECK(dec.tell() == nulls.end());

        using variant_type = std::variant<unsigned, std::string>;
        check_count_wire<std::deque<variant_type>>({std::byte{0x82}, std::byte{0x01}, std::byte{0x61}, std::byte{0x78}}, 2);

        const std::vector<std::byte>          missing_payload{std::byte{0x83}};
        auto                                  missing_dec = make_decoder(missing_payload);
        std::deque<std::optional<empty_item>> missing;
        const auto                            result = missing_dec(missing);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::incomplete);
        CHECK(missing.empty());
    }

    TEST_CASE("zero-width children in reservable containers need no trailing bytes") {
        using bounded_vector = max_size<std::vector<empty_item>, 2>;
        for (const auto &wire : {std::vector{std::byte{0x82}}, std::vector{std::byte{0x82}, std::byte{1}, std::byte{2}}}) {
            bounded_vector value;
            auto           dec = make_decoder(wire);
            REQUIRE(dec(value));
            CHECK_EQ(value.value().size(), 2U);
            CHECK_EQ(dec.byte_offset(), 1U);
        }

        // Each integer key consumes a byte, while its mapped value consumes none.
        const std::vector<std::byte>             wire{std::byte{0xa1}, std::byte{1}};
        std::unordered_map<unsigned, empty_item> map;
        auto                                     dec = make_decoder(wire);
        REQUIRE(dec(map));
        CHECK(map.contains(1U));
        CHECK(dec.tell() == wire.end());
    }

    TEST_CASE("explicit count bounds permit zero-byte entries and reject excess counts") {
        const std::vector<std::byte>               array_wire{std::byte{0x83}};
        bounded_size<std::deque<empty_item>, 0, 3> value;
        auto                                       dec = make_decoder(array_wire);
        REQUIRE(dec(value));
        CHECK_EQ(value.value().size(), 3U);
        CHECK(dec.tell() == array_wire.end());

        std::deque<empty_item> dynamic;
        auto                   bounded_dynamic = dynamic_bounded_size<decltype(dynamic) &>{dynamic, 0, 3};
        auto                   dynamic_dec     = make_decoder(array_wire);
        REQUIRE(dynamic_dec(bounded_dynamic));
        CHECK_EQ(dynamic.size(), 3U);

        const std::vector<std::byte>                                               map_wire{std::byte{0xA3}};
        bounded_size<std::multimap<empty_item, empty_item, empty_item_less>, 0, 3> map;
        auto                                                                       map_dec = make_decoder(map_wire);
        REQUIRE(map_dec(map));
        CHECK_EQ(map.value().size(), 3U);
        CHECK(map_dec.tell() == map_wire.end());

        const std::vector<std::byte>               excess{std::byte{0x84}};
        bounded_size<std::deque<empty_item>, 0, 3> rejected;
        auto                                       rejected_dec = make_decoder(excess);
        const auto                                 result       = rejected_dec(rejected);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::size_limit_exceeded);
        CHECK(rejected.value().empty());

        auto       dynamic_rejected     = dynamic_bounded_size<decltype(dynamic) &>{dynamic, 0, 2};
        auto       dynamic_rejected_dec = make_decoder(array_wire);
        const auto dynamic_result       = dynamic_rejected_dec(dynamic_rejected);
        REQUIRE_FALSE(dynamic_result);
        CHECK_EQ(dynamic_result.error(), status_code::size_limit_exceeded);
        CHECK_EQ(dynamic.size(), 3U);
    }

    TEST_CASE("fixed nonzero targets and explicitly indefinite decoding remain available") {
        check_count_wire<std::array<empty_item, 3>>({std::byte{0x83}}, 3);

        const std::vector<std::byte> wire{std::byte{0x9F}, std::byte{0xFF}};
        std::deque<empty_item>       raw;
        auto                         value = as_indefinite{raw};
        auto                         dec   = make_decoder(wire);
        REQUIRE(dec(value));
        CHECK(raw.empty());
        CHECK(dec.tell() == wire.end());
    }

    TEST_CASE("fixed empty containers and static zero bounds have no children") {
        std::array<empty_item, 0> fixed{};
        check_empty_wire(fixed, {std::byte{0x80}});

        std::span<empty_item, 0> span{fixed};
        check_empty_wire(span, {std::byte{0x80}});

        bounded_size<std::deque<empty_item>, 0, 0> array;
        check_empty_wire(array, {std::byte{0x80}});

        bounded_size<std::map<empty_item, empty_item, empty_item_less>, 0, 0> map;
        check_empty_wire(map, {std::byte{0xA0}});

        std::deque<empty_item>                         raw_array;
        auto                                           indefinite_array = as_indefinite{raw_array};
        bounded_size<decltype(indefinite_array), 0, 0> bounded_array{indefinite_array};
        check_empty_wire(bounded_array, {std::byte{0x9F}, std::byte{0xFF}});

        std::map<empty_item, empty_item, empty_item_less> raw_map;
        auto                                              indefinite_map = as_indefinite{raw_map};
        bounded_size<decltype(indefinite_map), 0, 0>      bounded_map{indefinite_map};
        check_empty_wire(bounded_map, {std::byte{0xBF}, std::byte{0xFF}});
    }

    TEST_CASE("a static zero bound rejects actual children") {
        bounded_size<std::deque<empty_item>, 0, 0> value;
        value.value().emplace_back();

        std::vector<std::byte> bytes;
        auto                   enc    = make_encoder(bytes);
        const auto             result = enc(value);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::size_limit_exceeded);
        CHECK(bytes.empty());

        for (const auto &wire : {std::vector<std::byte>{std::byte{0x81}, std::byte{0xF6}},
                                 std::vector<std::byte>{std::byte{0x9F}, std::byte{0xF6}, std::byte{0xFF}}}) {
            bounded_size<std::deque<empty_item>, 0, 0> decoded;
            auto                                       dec    = make_decoder(wire);
            const auto                                 result = dec(decoded);
            REQUIRE_FALSE(result);
            CHECK_EQ(result.error(), status_code::size_limit_exceeded);
            CHECK(decoded.value().empty());
        }
    }

    TEST_CASE("a standalone empty aggregate retains its zero-width representation") {
        empty_item             value;
        std::vector<std::byte> bytes;
        auto                   enc = make_encoder(bytes);
        REQUIRE(enc(value));
        CHECK(bytes.empty());

        auto dec = make_decoder(bytes);
        REQUIRE(dec(value));
        CHECK(dec.tell() == bytes.cbegin());
    }

    TEST_CASE("custom item codecs compose through definite bounded and indefinite containers") {
        std::deque<empty_item> array(2);
        std::vector<std::byte> bytes;
        auto                   enc = make_encoder<empty_item_codec>(bytes);
        REQUIRE(enc(array));
        CHECK(bytes == std::vector<std::byte>{std::byte{0x82}, std::byte{0xF6}, std::byte{0xF6}});

        std::deque<empty_item> decoded;
        auto                   dec = make_decoder<empty_item_codec>(bytes);
        REQUIRE(dec(decoded));
        CHECK_EQ(decoded.size(), 2U);

        bytes.clear();
        auto indefinite = as_indefinite{array};
        REQUIRE(enc(indefinite));
        CHECK(bytes == std::vector<std::byte>{std::byte{0x9F}, std::byte{0xF6}, std::byte{0xF6}, std::byte{0xFF}});

        decoded.clear();
        auto decoded_indefinite = as_indefinite{decoded};
        auto indefinite_dec     = make_decoder<empty_item_codec>(bytes);
        REQUIRE(indefinite_dec(decoded_indefinite));
        CHECK_EQ(decoded.size(), 2U);

        bytes.clear();
        bounded_size<std::deque<empty_item>, 0, 2> bounded{array};
        REQUIRE(enc(bounded));
        CHECK(bytes == std::vector<std::byte>{std::byte{0x82}, std::byte{0xF6}, std::byte{0xF6}});

        bounded_size<std::deque<empty_item>, 0, 2> decoded_bounded;
        auto                                       bounded_dec = make_decoder<empty_item_codec>(bytes);
        REQUIRE(bounded_dec(decoded_bounded));
        CHECK_EQ(decoded_bounded.value().size(), 2U);

        bytes.clear();
        std::map<empty_item, empty_item, empty_item_less> map{{empty_item{}, empty_item{}}};
        REQUIRE(enc(map));
        CHECK(bytes == std::vector<std::byte>{std::byte{0xA1}, std::byte{0xF6}, std::byte{0xF6}});

        std::map<empty_item, empty_item, empty_item_less> decoded_map;
        auto                                              map_dec = make_decoder<empty_item_codec>(bytes);
        REQUIRE(map_dec(decoded_map));
        CHECK_EQ(decoded_map.size(), 1U);
    }
}
