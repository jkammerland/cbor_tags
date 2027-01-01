#include "test_util.h"

#include <algorithm>
#include <array>
#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <span>
#include <string_view>
#include <vector>

namespace {
namespace ct = cbor::tags;

enum class unit : std::uint16_t { none = 0, celsius = 1000 };

// The retry frame exists by now. Waiting for the rest of a number needs
// nothing else, and an exception would ask for its message.
ct::resume_state resume_without_allocation(auto &operation) {
    ct::test::detail::allocation_failure_guard guard;
    return operation.resume();
}

template <typename T> struct decode_setup {
    T initial{};
};

template <typename T> void check_decode_byte_by_byte(std::string_view hex, const T &expected, const decode_setup<T> &setup = {}) {
    CAPTURE(hex);
    const auto             wire = to_bytes(hex);
    std::vector<std::byte> input;
    input.reserve(wire.size() + 1);
    auto value     = setup.initial;
    auto decoder   = ct::make_resumable_decoder(input);
    auto operation = decoder(value);
    REQUIRE_FALSE(operation.done());

    for (std::size_t have = 1; have != wire.size(); ++have) {
        CAPTURE(have);
        input.push_back(wire[have - 1]);
        REQUIRE(resume_without_allocation(operation) == ct::resume_state::need_input);
        CHECK(operation.committed_bytes() == 0);
        CHECK(to_hex(operation.remaining_input()) == to_hex(std::span{wire}.first(have)));
        CHECK(value == setup.initial);
    }

    // A trailing item must stay unread.
    input.insert(input.end(), {wire.back(), std::byte{9}});
    REQUIRE(resume_without_allocation(operation) == ct::resume_state::done);
    REQUIRE(operation.result());
    CHECK(*operation.result() == wire.size());
    CHECK(to_hex(operation.remaining_input()) == "09");
    CHECK(value == expected);
}

template <typename T> void check_rejected(std::string_view hex, ct::status_code expected) {
    CAPTURE(hex);
    const auto wire = to_bytes(hex);
    T          value{};
    auto       decoder   = ct::make_resumable_decoder(wire);
    auto       operation = decoder(value);
    REQUIRE(operation.done());
    REQUIRE_FALSE(operation.result());
    CHECK(operation.result().error() == expected);
    CHECK(operation.committed_bytes() == 0);
}

// Gives the encoder one more byte of room per step. Whole items are committed,
// a number that does not fit yet leaves nothing behind.
template <typename T> void check_encode_byte_by_byte(const T &value, std::string_view hex, std::vector<std::size_t> commits) {
    CAPTURE(hex);
    const auto                      wire = to_bytes(hex);
    std::vector<std::byte>          storage(wire.size());
    std::list<std::span<std::byte>> output;
    auto                            encoder   = ct::make_resumable_encoder(output);
    auto                            operation = encoder(value);
    REQUIRE_FALSE(operation.done());

    std::vector<std::size_t> observed;
    for (std::size_t room = 0; room != wire.size(); ++room) {
        CAPTURE(room);
        REQUIRE_FALSE(operation.done());
        output.emplace_back(std::span{storage}.subspan(room, 1));
        operation.resume();
        if (observed.empty() || observed.back() != operation.committed_bytes())
            observed.push_back(operation.committed_bytes());
    }

    REQUIRE(operation.done());
    REQUIRE(operation.result());
    CHECK(*operation.result() == wire.size());
    CHECK(to_hex(storage) == hex);
    CHECK(observed == commits);
}

// Takes only the shortest form, which the header alone decides.
template <typename Self> struct short_integers : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code decode(int &value, ct::major_type major, std::byte info) {
        if (major != ct::major_type::UnsignedInteger || info >= std::byte{24})
            return ct::status_code::no_match_for_int_on_buffer;
        value = std::to_integer<int>(info);
        return ct::status_code::success;
    }

  private:
    // Both resumable contexts inherit the codec through the encode mixin.
    friend Self;
    template <typename, bool> friend struct ct::detail::resumable_encode_mixin;
    short_integers() = default;
};

// Takes the temporary that an enum's underlying integer is encoded from.
template <typename Self> struct offset_temporaries : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;

    void encode(int &&value) { static_cast<Self &>(*this).encode_major_and_size(static_cast<std::uint64_t>(value) + 1000, std::byte{}); }

  private:
    friend Self;
    template <typename, bool> friend struct ct::detail::resumable_encode_mixin;
    offset_temporaries() = default;
};

template <typename Self> struct offset_integer : ct::codec::encoder_base<Self> {
    using ct::codec::encoder_base<Self>::encode;

    void encode(ct::positive &value) { static_cast<Self &>(*this).encode_major_and_size(value + 10, std::byte{}); }

  private:
    friend Self;
    template <typename, bool> friend struct ct::detail::resumable_encode_mixin;
    offset_integer() = default;
};

template <typename Self> struct reject_tag : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code decode(ct::static_tag<300> &&) { return ct::status_code::unsupported_operation; }

  private:
    friend Self;
    template <typename, bool> friend struct ct::detail::resumable_encode_mixin;
    reject_tag() = default;
};

template <typename T> void check_integer_codec(T &value, std::string_view expected) {
    std::vector<std::byte> ordinary;
    REQUIRE(ct::make_encoder<offset_integer>(ordinary)(value));
    CHECK(to_hex(ordinary) == expected);

    auto check_resumable = [&](auto &output) {
        auto encoder   = ct::make_resumable_encoder<offset_integer>(output);
        auto operation = encoder(value);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        REQUIRE(operation.committed_bytes() == expected.size() / 2);
        CHECK(to_hex(std::span{output}.first(operation.committed_bytes())) == expected);
    };

    std::vector<std::byte>   growing;
    std::array<std::byte, 9> bounded{};
    check_resumable(growing);
    check_resumable(bounded);
}

enum class level : int { low = 5 };

struct class_tagged {
    static constexpr std::uint64_t cbor_tag{300};
    int                            value{};
};

struct header_and_fields {
    template <typename Encoder> ct::resumable<ct::status_code> resumable_encode(Encoder &encoder) const {
        co_return co_await encoder(ct::as_array{2}, 70000, 1.5F);
    }
};

} // namespace

namespace cbor::tags {
template <typename Self> struct resumable_retry_traits<int, short_integers<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<int, offset_temporaries<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<positive, offset_integer<Self>> {
    static constexpr bool encode = true;
};
template <typename Self> struct resumable_retry_traits<static_tag<300>, reject_tag<Self>> {
    static constexpr bool decode = true;
};
} // namespace cbor::tags

TEST_SUITE("cbor_wire/resumable") {
    TEST_CASE("integer encoding dispatches the nested positive codec on bounded output") {
        ct::integer positive{ct::positive{1}};
        ct::integer negative{ct::negative{1}};
        check_integer_codec(positive, "0b");
        check_integer_codec(negative, "20");
    }

    TEST_CASE("map encoding preserves mutable mapped references") {
        ct::positive                  value{1};
        std::map<int, ct::positive &> values{{1, value}};
        check_integer_codec(values, "a1010b");
    }

    TEST_CASE("a temporary tag codec can reject a split tag immediately") {
        const auto   wire = to_bytes("d9");
        class_tagged value;
        auto         decoder   = ct::make_resumable_decoder<reject_tag>(wire);
        auto         operation = decoder(value);

        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ct::status_code::unsupported_operation);
        CHECK(operation.committed_bytes() == 0);
    }

    TEST_CASE("numbers cut off at any byte wait without allocating") {
        check_decode_byte_by_byte<std::uint32_t>("1a00011170", 70000);
        check_decode_byte_by_byte<std::uint8_t>("1b0000000000000007", 7);
        check_decode_byte_by_byte<std::int64_t>("3b000000012a05f1ff", -5000000000);
        check_decode_byte_by_byte<ct::negative>("3a0001116f", ct::negative{70000}, {.initial = ct::negative{1}});
        check_decode_byte_by_byte<ct::float16_t>("f93e00", ct::float16_t{1.5F});
        check_decode_byte_by_byte<float>("fa3fc00000", 1.5F);
        check_decode_byte_by_byte<double>("fb4004000000000000", 2.5);
        check_decode_byte_by_byte<ct::simple>("f8c8", ct::simple{200});
        check_decode_byte_by_byte<unit>("1903e8", unit::celsius);
    }

    TEST_CASE("a header of the wrong type fails before its argument arrives") {
        check_rejected<std::uint32_t>("39", ct::status_code::no_match_for_uint_on_buffer);
        check_rejected<int>("5a0001", ct::status_code::no_match_for_int_on_buffer);
        check_rejected<double>("fa3f", ct::status_code::no_match_for_tag_simple_on_buffer);
        check_rejected<float>("19", ct::status_code::no_match_for_simple_on_buffer);
        check_rejected<unit>("fb40", ct::status_code::no_match_for_enum_on_buffer);
        check_rejected<int>("1c", ct::status_code::invalid_additional_info);
    }

    TEST_CASE("a codec can turn down a header before its argument arrives") {
        const auto wire = to_bytes("19");
        int        value{};
        auto       decoder   = ct::make_resumable_decoder<short_integers>(wire);
        auto       operation = decoder(value);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ct::status_code::no_match_for_int_on_buffer);
    }

    TEST_CASE("fixed group headers and class tags wait without allocating") {
        auto check = [](std::string_view hex, auto value) {
            CAPTURE(hex);
            const auto             wire = to_bytes(hex);
            std::vector<std::byte> input;
            input.reserve(wire.size());
            auto decoder   = ct::make_resumable_decoder(input);
            auto operation = decoder(value);
            for (std::size_t index = 0; index != 3; ++index) {
                REQUIRE_FALSE(operation.done());
                CHECK(operation.committed_bytes() == 0);
                input.push_back(wire[index]);
                if (index != 2)
                    REQUIRE(resume_without_allocation(operation) == ct::resume_state::need_input);
            }
            input.insert(input.end(), wire.begin() + 3, wire.end());
            REQUIRE(operation.resume() == ct::resume_state::done);
            REQUIRE(operation.result());
            CHECK(*operation.result() == wire.size());
        };

        check("99012c", ct::as_array{300});
        check("b9012c", ct::as_map{300});
        check("d9012c07", class_tagged{});
    }

    TEST_CASE("a borrowed string waits for all of its text without allocating") {
        auto input = to_bytes("6568");
        input.reserve(8);
        auto                                    decoder = ct::make_resumable_decoder(input);
        typename decltype(decoder)::tstr_view_t text;
        auto                                    operation = decoder(text);
        REQUIRE_FALSE(operation.done());
        for (const char letter : std::string_view{"ell"}) {
            input.push_back(static_cast<std::byte>(letter));
            REQUIRE(resume_without_allocation(operation) == ct::resume_state::need_input);
            CHECK(operation.committed_bytes() == 0);
        }

        input.push_back(std::byte{'o'});
        REQUIRE(resume_without_allocation(operation) == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(to_hex(text.range) == "68656c6c6f");
    }

    TEST_CASE("borrowed strings fail as soon as their header rules them out") {
        const auto header  = to_bytes("6a");
        auto       decoder = ct::make_resumable_decoder(header);
        {
            typename decltype(decoder)::tstr_view_t text;
            auto                                    operation = decoder(ct::as_bounded_size<0, 4>(text));
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == ct::status_code::size_limit_exceeded);
        }

        // A contiguous view cannot point into this input at all.
        const auto       split = to_bytes("78");
        auto             other = ct::make_resumable_decoder(split);
        std::string_view text;
        auto             operation = other(text);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ct::status_code::contiguous_view_on_non_contiguous_data);
    }

    TEST_CASE("a split mapped value keeps the key that came before it") {
        for (const std::string_view hex : {"a11a00011170fb4004000000000000", "bf1a00011170fb4004000000000000ff"}) {
            CAPTURE(hex);
            const auto             wire = to_bytes(hex);
            std::vector<std::byte> input{wire.begin(), wire.begin() + 7};
            std::map<int, double>  values;
            auto                   decoder   = ct::make_resumable_decoder(input);
            auto                   operation = decoder(values);
            REQUIRE_FALSE(operation.done());
            CHECK(operation.committed_bytes() == 6);
            CHECK(to_hex(operation.remaining_input()) == "fb");
            CHECK(values.empty());

            input.insert(input.end(), wire.begin() + 7, wire.end());
            REQUIRE(operation.resume() == ct::resume_state::done);
            REQUIRE(operation.result());
            CHECK(operation.committed_bytes() == wire.size());
            CHECK(values == std::map<int, double>{{70000, 2.5}});
        }
    }

    TEST_CASE("an element past the bound fails before its argument arrives") {
        auto             input = to_bytes("9f0102");
        std::vector<int> values;
        auto             decoder   = ct::make_resumable_decoder(input);
        auto             operation = decoder(ct::as_bounded_size<0, 2>(values));
        REQUIRE_FALSE(operation.done());

        input.push_back(std::byte{0x19});
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ct::status_code::size_limit_exceeded);
        CHECK(values == std::vector<int>{1, 2});
    }

    TEST_CASE("validation waits for a split number without allocating") {
        const auto             wire = to_bytes("fb4004000000000000");
        std::vector<std::byte> input;
        input.reserve(wire.size());
        auto source    = ct::make_input_source(input);
        auto operation = ct::make_resumable_validator(source);
        input.push_back(wire.front());
        REQUIRE(operation.resume() == ct::resume_state::need_input);

        for (std::size_t index = 1; index != wire.size(); ++index) {
            CHECK(operation.committed_bytes() == 0);
            input.push_back(wire[index]);
            resume_without_allocation(operation);
        }

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(operation.committed_bytes() == wire.size());
    }

    TEST_CASE("numbers and headers are written whole once the output has room") {
        check_encode_byte_by_byte(std::uint32_t{70000}, "1a00011170", {0, 5});
        check_encode_byte_by_byte(std::int64_t{-5000000000}, "3b000000012a05f1ff", {0, 9});
        check_encode_byte_by_byte(2.5, "fb4004000000000000", {0, 9});
        check_encode_byte_by_byte(ct::float16_t{1.5F}, "f93e00", {0, 3});
        check_encode_byte_by_byte(ct::simple{200}, "f8c8", {0, 2});
        check_encode_byte_by_byte(unit::celsius, "1903e8", {0, 3});
        check_encode_byte_by_byte(std::vector<int>{1, 70000}, "82011a00011170", {1, 2, 7});
        check_encode_byte_by_byte(std::map<int, double>{{70000, 2.5}}, "a11a00011170fb4004000000000000", {1, 6, 15});
        check_encode_byte_by_byte(header_and_fields{}, "821a00011170fa3fc00000", {1, 6, 11});
    }
    TEST_CASE("an enum still reaches a codec for temporaries of its underlying integer") {
        std::vector<std::byte>            storage(8);
        std::vector<std::span<std::byte>> output{storage};
        auto                              encoder   = ct::make_resumable_encoder<offset_temporaries>(output);
        auto                              operation = encoder(level::low);
        REQUIRE(operation.result());
        CHECK(to_hex(std::span{storage}.first(operation.committed_bytes())) == "1903ed");
    }

    TEST_CASE("a string length waits for room before any payload byte is written") {
        const std::vector<std::byte>    value(300, std::byte{7});
        std::vector<std::byte>          storage(303, std::byte{0xaa});
        std::list<std::span<std::byte>> output{std::span{storage}.first(2)};
        auto                            encoder   = ct::make_resumable_encoder(output);
        auto                            operation = encoder(value);
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 0);

        output.emplace_back(std::span{storage}.subspan(2, 2));
        REQUIRE(operation.resume() == ct::resume_state::need_output);
        CHECK(operation.committed_bytes() == 4);
        CHECK(to_hex(std::span{storage}.first(5)) == "59012c07aa");

        output.emplace_back(std::span{storage}.subspan(4));
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(std::ranges::all_of(std::span{storage}.subspan(3), [](std::byte byte) { return byte == std::byte{7}; }));
    }
}
