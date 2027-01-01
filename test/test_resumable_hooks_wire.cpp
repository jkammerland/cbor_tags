#include "resumable_hook_fixture.h"
#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec.h>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <doctest/doctest.h>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

using namespace cbor::tags;
using resumable_test::explicitly_resumable_record;
using resumable_test::explicitly_transcoded_record;

namespace {

using input_chunks  = std::list<std::span<const std::byte>>;
using output_chunks = std::list<std::span<std::byte>>;

auto make_label() { return std::string(40, 'x'); }

// The label is put together in the call, so what the wrapper gets is a temporary
struct relabelled {
    int         id{7};
    std::string label{"abcdefghijklmnopqrstuvwxyz0123456789"};

    template <typename Encoder> resumable<status_code> resumable_encode(Encoder &encoder) const {
        return encoder(wrap_as_array{id, label + "!"});
    }
};

// Resumable encode and transcode adapters construct these mixins.
// Hooks for double only. They negate it, so the bytes show where they ran.
// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct negated_double_encode_hook : codec::encoder_base<Self> {
    using codec::encoder_base<Self>::encode;

    resumable<status_code> resumable_encode(const double &value) {
        const double negated = -value;
        co_return co_await static_cast<Self &>(*this).retry(negated);
    }
};

template <typename Self> struct negated_double_transcode_hook : codec::encoder_base<Self> {
    using codec::encoder_base<Self>::encode;

    resumable<status_code> resumable_transcode(double value) {
        const double negated = -value;
        co_return co_await static_cast<Self &>(*this).retry(negated);
    }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

// Has hooks of its own, and weight_doubling_codec has hooks for it too. The
// mixin doubles the weight on the wire, so the bytes show which of them ran.
struct weighted {
    int id{};
    int weight{};

    bool operator==(const weighted &) const = default;

    template <typename Encoder> auto encode(Encoder &encoder) const { return encoder(wrap_as_array{id, weight}); }
    template <typename Decoder> auto decode(Decoder &decoder) { return decoder(wrap_as_array{id, weight}); }

    template <typename Encoder> resumable<status_code> resumable_encode(Encoder &encoder) const {
        co_return co_await encoder(wrap_as_array{id, weight});
    }

    template <typename Decoder> resumable<status_code> resumable_decode(Decoder &decoder) {
        co_return co_await decoder(wrap_as_array{id, weight});
    }
};

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct weight_doubling_codec : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    void encode(const weighted &value) { static_cast<Self &>(*this).encode(wrap_as_array{value.id, value.weight * 2}); }

    status_code decode(weighted &value) {
        int        id{};
        int        doubled{};
        const auto result = static_cast<Self &>(*this)(wrap_as_array{id, doubled});
        if (!result)
            return result.error();

        value = {.id = id, .weight = doubled / 2};
        return status_code::success;
    }

    resumable<status_code> resumable_encode(const weighted &value) {
        const int doubled = value.weight * 2;
        co_return co_await static_cast<Self &>(*this)(wrap_as_array{value.id, doubled});
    }

    resumable<status_code> resumable_decode(weighted &value) {
        int        id{};
        int        doubled{};
        const auto status = co_await static_cast<Self &>(*this)(wrap_as_array{id, doubled});
        if (status == status_code::success)
            value = {.id = id, .weight = doubled / 2};
        co_return status;
    }
};

// Encodes and decodes weighted{1, 111} with a resumable encoder and decoder
// that have Codecs installed, and expects these bytes in between
template <template <typename> typename... Codecs> void check_weighted_wire(std::string_view expected_hex) {
    const weighted         expected{.id = 1, .weight = 111};
    std::vector<std::byte> wire;

    // Encode
    {
        auto encoder   = make_resumable_encoder<Codecs...>(wire);
        auto operation = encoder(expected);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(to_hex(wire) == expected_hex);
    }

    // Decode what the hex says, not what the encoder wrote
    auto     input = to_bytes(expected_hex);
    weighted actual;
    auto     decoder   = make_resumable_decoder<Codecs...>(input);
    auto     operation = decoder(actual);
    REQUIRE(operation.done());
    REQUIRE(operation.result());
    CHECK(actual == expected);
}

// A mixin's hooks are for the type they name. A type derived from that one is
// another type, and the ordinary encoder and decoder see it that way too
struct int_list : std::vector<int> {
    using std::vector<int>::vector;
};

// Reverses the ints on the wire, so the bytes and the values show whether it ran
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct reversed_ints_codec : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    resumable<status_code> resumable_encode(const std::vector<int> &value) {
        // Not a vector of int, that would come straight back here
        const std::vector<long> reversed(value.rbegin(), value.rend());
        co_return co_await static_cast<Self &>(*this)(reversed);
    }

    resumable<status_code> resumable_decode(std::vector<int> &value) {
        std::vector<long> reversed;
        const auto        status = co_await static_cast<Self &>(*this)(reversed);
        if (status == status_code::success)
            value.assign(reversed.rbegin(), reversed.rend());
        co_return status;
    }
};

// Has hooks of its own, and the mixin has hooks for its base
struct shape {
    int id{};
};

struct circle : shape {
    int radius{};

    template <typename Encoder> resumable<status_code> resumable_encode(Encoder &encoder) const {
        co_return co_await encoder(wrap_as_array{id, radius});
    }

    template <typename Decoder> resumable<status_code> resumable_decode(Decoder &decoder) {
        co_return co_await decoder(wrap_as_array{id, radius});
    }
};

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct shape_codec : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    resumable<status_code> resumable_encode(const shape &value) { return static_cast<Self &>(*this)(value.id); }
    resumable<status_code> resumable_decode(shape &value) { return static_cast<Self &>(*this)(value.id); }
};

// One function visits the fields in both directions, so it isn't const, and the
// hook takes whatever it is given and gets its return type from it. With a
// const point that body doesn't compile, so nothing may ask about one
struct visited_point {
    int x{};
    int y{};

    template <typename Transcoder> auto visit(Transcoder &transcoder) { return transcoder(y, x); }
};

template <typename Transcoder, typename Value>
    requires std::same_as<std::remove_const_t<Value>, visited_point>
auto resumable_transcode(Transcoder &transcoder, Value &value) {
    return value.visit(transcoder);
}

// Same, with a hook that only encodes
struct visited_encode_point {
    int x{};
    int y{};

    template <typename Encoder> auto visit(Encoder &encoder) { return encoder(y, x); }
};

template <typename Encoder, typename Value>
    requires std::same_as<std::remove_const_t<Value>, visited_encode_point>
auto resumable_encode(Encoder &encoder, Value &value) {
    return value.visit(encoder);
}

// Encodes value with Codec installed, expects these bytes, and decodes them back
template <template <typename> typename Codec, typename T> T check_wire_with_codec(const T &value, std::string_view expected_hex) {
    std::vector<std::byte> wire;

    // Encode
    {
        auto encoder   = make_resumable_encoder<Codec>(wire);
        auto operation = encoder(value);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(to_hex(wire) == expected_hex);
    }

    // Decode what the hex says, not what the encoder wrote
    auto input = to_bytes(expected_hex);
    T    actual;
    auto decoder   = make_resumable_decoder<Codec>(input);
    auto operation = decoder(actual);
    REQUIRE(operation.done());
    REQUIRE(operation.result());
    return actual;
}

template <template <typename> typename Hook> void check_mixin_hook_ignores_conversions() {
    std::vector<std::byte> output;
    auto                   encoder   = make_resumable_encoder<Hook>(output);
    auto                   operation = encoder(42, 1.5F, true, 2.5);

    REQUIRE(operation.done());
    REQUIRE(operation.result());
    // int, float and bool keep their own encoding, only the double is negated
    CHECK(to_hex(output) == "182a"
                            "fa3fc00000"
                            "f5"
                            "fbc004000000000000");
}

} // namespace

TEST_SUITE("cbor_wire/resumable") {
    TEST_CASE("nested and transcode hooks retain their declared wire shape") {
        std::vector<std::byte> bytes;
        auto                   encoder = make_resumable_encoder(bytes);
        SUBCASE("nested free hooks") {
            const std::vector<explicitly_resumable_record> records{{.number = 65536, .text = "nested continuation"}};
            REQUIRE(encoder(records).result());
            CHECK(to_hex(bytes) == "81821a00010000736e657374656420636f6e74696e756174696f6e");
        }
        SUBCASE("transcode") {
            const explicitly_transcoded_record record{.number = 65536, .text = "shared continuation"};
            REQUIRE(encoder(record).result());
            CHECK(to_hex(bytes) == "821a000100007373686172656420636f6e74696e756174696f6e");
        }
    }

    TEST_CASE("a mixin encode hook leaves values it would only convert from alone") {
        SUBCASE("encode hook") { check_mixin_hook_ignores_conversions<negated_double_encode_hook>(); }
        SUBCASE("transcode hook") { check_mixin_hook_ignores_conversions<negated_double_transcode_hook>(); }
    }

    TEST_CASE("an installed mixin hook goes before the hooks a type has itself") {
        const weighted expected{.id = 1, .weight = 111};

        // The ordinary encoder and decoder let the installed codec go first
        std::vector<std::byte> reference;
        REQUIRE(make_encoder<weight_doubling_codec>(reference)(expected));
        REQUIRE(to_hex(reference) == "820118de");

        weighted ordinary;
        REQUIRE(make_decoder<weight_doubling_codec>(reference)(ordinary));
        REQUIRE(ordinary == expected);

        SUBCASE("the mixin hook runs") { check_weighted_wire<weight_doubling_codec>("820118de"); }
        SUBCASE("the type's hooks run without a mixin") { check_weighted_wire<>("8201186f"); }
    }

    TEST_CASE("a mutable value's hook is not tried on a const one") {
        visited_point          value{.x = 1, .y = 2};
        std::vector<std::byte> wire;

        // Encode
        {
            auto encoder   = make_resumable_encoder(wire);
            auto operation = encoder(value);
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(to_hex(wire) == "0201");
        }

        // Decode
        visited_point actual;
        auto          decoder   = make_resumable_decoder(wire);
        auto          operation = decoder(actual);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(actual.x == 1);
        CHECK(actual.y == 2);

        // An encode hook goes through the same checks
        visited_encode_point   encode_only{.x = 1, .y = 2};
        std::vector<std::byte> encode_only_wire;
        auto                   encode_only_encoder   = make_resumable_encoder(encode_only_wire);
        auto                   encode_only_operation = encode_only_encoder(encode_only);
        REQUIRE(encode_only_operation.done());
        REQUIRE(encode_only_operation.result());
        CHECK(to_hex(encode_only_wire) == "0201");
    }

    TEST_CASE("a mixin hook for a base type leaves derived values alone in both directions") {
        SUBCASE("the type the hooks name") {
            const std::vector<int> expected{1, 2, 3};
            CHECK(check_wire_with_codec<reversed_ints_codec>(expected, "83030201") == expected);
        }

        SUBCASE("a type derived from it") {
            // Same bytes as the ordinary encoder, which leaves the codec out too
            const int_list         expected{1, 2, 3};
            std::vector<std::byte> reference;
            REQUIRE(make_encoder(reference)(expected));
            REQUIRE(to_hex(reference) == "83010203");

            CHECK(check_wire_with_codec<reversed_ints_codec>(expected, "83010203") == expected);
        }

        SUBCASE("a derived type with hooks of its own") {
            circle expected;
            expected.id     = 7;
            expected.radius = 9;

            const auto actual = check_wire_with_codec<shape_codec>(expected, "820709");
            CHECK(actual.id == expected.id);
            CHECK(actual.radius == expected.radius);
        }
    }

    // An operation goes on after the statement that started it, and so must
    // the values a wrapper was given in that statement
    TEST_CASE("wrap_as_array keeps the temporaries it is given for a resumable encoder") {
        SUBCASE("output that has no room when the operation starts") {
            std::array<std::byte, 64> storage{};
            output_chunks             output;

            auto encoder   = make_resumable_encoder(output);
            auto operation = encoder(wrap_as_array{7, make_label()});
            REQUIRE_FALSE(operation.done());

            output.emplace_back(storage);
            operation.resume();

            REQUIRE(operation.done());
            REQUIRE(operation.result());
            REQUIRE(*operation.result() == 44);

            // 82 07 78 28 and 40 times x
            std::string expected = "82077828";
            for (int index = 0; index < 40; ++index)
                expected += "78";
            CHECK(to_hex(std::span{storage}.first(44)) == expected);
        }

        SUBCASE("a hook that returns its call on a value made in it") {
            const relabelled       value;
            std::vector<std::byte> output;

            auto encoder   = make_resumable_encoder(output);
            auto operation = encoder(value);

            REQUIRE(operation.done());
            REQUIRE(operation.result());

            // 82 07 78 25, then the label with ! behind it
            CHECK(to_hex(output) == "820778256162636465666768696a6b6c6d6e6f707172737475767778797a3031323334353637383921");
        }
    }

    TEST_CASE("wrap_as_array spreads a tuple it can write to and nests any other") {
        std::tuple<int, int>       pair{1, 2};
        const std::tuple<int, int> fixed{1, 2};

        const auto written = [](const auto &...value) {
            std::vector<std::byte> output;
            auto                   encoder = make_encoder(output);
            auto                   result  = encoder(value...);
            REQUIRE(result);
            return to_hex(output);
        };

        CHECK(written(wrap_as_array{pair}) == "820102");
        CHECK(written(wrap_as_array{fixed}) == "81820102");
        CHECK(written(wrap_as_array{std::tuple<int, int>{1, 2}}) == "81820102");

        // Values next to references, and a wrapper that is kept around
        int        number = 3;
        const auto kept   = wrap_as_array{number, std::string{"ab"}, 5};
        number            = 4;
        CHECK(std::get<0>(kept.values_) == number);
        CHECK(written(kept) == "830462616205");

        std::vector<std::byte> output;
        auto                   encoder   = make_resumable_encoder(output);
        auto                   operation = encoder(kept);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(to_hex(output) == "830462616205");
    }

    TEST_CASE("both decoders write the tuple a wrap_as_array spreads") {
        // [1, "ab"]
        const auto input = to_bytes("8201626162");

        std::tuple<int, std::string> ordinary;
        auto                         decoder = make_decoder(input);
        auto                         result  = decoder(wrap_as_array{ordinary});
        REQUIRE(result);
        CHECK(ordinary == std::tuple<int, std::string>{1, "ab"});

        std::tuple<int, std::string> resumed;
        auto                         resumable_decoder = make_resumable_decoder(input);
        auto                         operation         = resumable_decoder(wrap_as_array{resumed});
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(resumed == std::tuple<int, std::string>{1, "ab"});
    }
}
