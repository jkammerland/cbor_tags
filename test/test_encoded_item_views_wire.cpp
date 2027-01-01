#include "test_util.h"

#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <cstdint>
#include <doctest/doctest.h>
#include <iterator>
#include <list>
#include <memory>
#include <ranges>
#include <span>
#include <sstream>
#include <tuple>
#include <variant>
#include <vector>

using namespace cbor::tags;

namespace {
template <typename Self> struct record_tags : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    std::vector<std::uint64_t> seen;

    status_code observe_decoded_cbor_tag(std::uint64_t &tag) {
        seen.push_back(tag);
        return status_code::success;
    }

  private:
    friend Self;
    record_tags() = default;
};

struct first_choice {
    static constexpr std::uint64_t cbor_tag = 1;
    encoded_item_view              item;
};

struct second_choice {
    static constexpr std::uint64_t  cbor_tag = 2;
    std::tuple<static_tag<28>, int> payload;
};

struct first_pointer {
    static constexpr std::uint64_t cbor_tag = 1;
};

struct second_view {
    static constexpr std::uint64_t cbor_tag = 2;
    encoded_item_view              item;
};

struct outer_choice {
    static constexpr std::uint64_t            cbor_tag = 2;
    std::variant<first_choice, second_choice> payload;
};

template <typename Self> struct read_then_match : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(outer_choice &out) { return static_cast<Self &>(*this).decode(out.payload); }

    status_code decode(first_pointer &) {
        auto                &dec = static_cast<Self &>(*this);
        as_tag_any           tag;
        std::shared_ptr<int> pointer;
        const auto           result = dec(tag, pointer);
        if (!result)
            return result.error();
        return tag.tag == first_pointer::cbor_tag ? status_code::success : status_code::no_match_for_tag;
    }

    status_code decode(first_choice &out) {
        const auto status = static_cast<Self &>(*this).decode(out.item);
        if (status != status_code::success)
            return status;

        // A first-byte codec may choose its alternative after reading the item.
        auto       bytes = out.item.span();
        as_tag_any tag;
        const auto result = make_decoder(bytes)(tag);
        if (!result)
            return result.error();
        return tag.tag == first_choice::cbor_tag ? status_code::success : status_code::no_match_for_tag;
    }

  private:
    friend Self;
    read_then_match() = default;
};

struct shareable_view {
    static constexpr std::uint64_t cbor_tag = 28;
};

template <typename Self> struct borrow_shareable : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(shareable_view &) {
        typename Self::encoded_item_view item;
        return static_cast<Self &>(*this).decode(item);
    }

  private:
    friend Self;
    borrow_shareable() = default;
};
} // namespace

TEST_SUITE("cbor_wire/encoded_item_views") {
    TEST_CASE("variant fallback cannot replay nested tag observations from a rejected view") {
        const auto                                bytes = to_bytes("c2d81c01");
        std::variant<first_choice, second_choice> choice;

        SUBCASE("a shared pointer table cannot undo a recorded shareable") {
            smart_ptr::shared_ptr_decode_scope table;
            auto                               dec = make_decoder<codec::shared_ptr, read_then_match>(bytes);
            dec.set_shared_ptr_scope(table);
            auto check_rejection = [&](auto &value) {
                const auto result = dec(value);
                REQUIRE_FALSE(result);
                CHECK_EQ(result.error(), status_code::unsupported_operation);
            };

            SUBCASE("the variant reads its own tag") { check_rejection(choice); }
            SUBCASE("a typed pointer precedes the raw view alternative") {
                std::variant<first_pointer, second_view> reverse;
                check_rejection(reverse);
            }
            SUBCASE("an enclosing codec has already reported the tag") {
                std::variant<int, outer_choice> outer;
                check_rejection(outer);
            }

            CHECK_EQ(table.size(), 1U);
        }

        SUBCASE("plain decoders can still try the next alternative") {
            REQUIRE(make_decoder<read_then_match>(bytes)(choice));
            REQUIRE(std::holds_alternative<second_choice>(choice));
            CHECK_EQ(std::get<1>(std::get<second_choice>(choice).payload), 1);
        }
    }

    TEST_CASE("a truncated raw alternative preserves incomplete without repeating tag observations") {
        const auto                         bytes = to_bytes("c1d81c");
        smart_ptr::shared_ptr_decode_scope table;
        auto                               dec = make_decoder<codec::shared_ptr>(bytes);
        dec.set_shared_ptr_scope(table);

        std::variant<first_choice, second_choice> choice;
        const auto                                result = dec(choice);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::incomplete);
        CHECK_EQ(table.size(), 1U);
    }

    TEST_CASE("raw views notify reference-taking observers in wire order") {
        const auto                       bytes = to_bytes("c781d81c01");
        auto                             dec   = make_decoder<record_tags>(bytes);
        decltype(dec)::encoded_item_view item;
        REQUIRE(dec(item));

        const std::vector<std::uint64_t> expected{7, 28};
        CHECK(dec.seen == expected);
        CHECK(dec.tell() == bytes.end());
    }

    TEST_CASE("a raw view rereading a variant tag observes each shareable once") {
        // A wide outer tag, an inner tag, and a byte string containing tag-like bytes.
        const auto                         input = to_bytes("d9001cd81c42d81c");
        smart_ptr::shared_ptr_decode_scope table;
        auto                               decoder = make_decoder<codec::shared_ptr, borrow_shareable>(input);
        decoder.set_shared_ptr_scope(table);
        std::variant<int, shareable_view> decoded;
        REQUIRE(decoder(decoded));
        CHECK(std::holds_alternative<shareable_view>(decoded));
        CHECK_EQ(table.size(), 2U);
        CHECK(decoder.tell() == input.end());
    }

    TEST_CASE("a full table rejects a replayed raw shareable before borrowing its bytes") {
        struct full_table : smart_ptr::shared_ptr_decode_scope {
            // Static dispatch must use the failing insert while retaining the other scope operations.
            // NOLINTNEXTLINE(bugprone-derived-method-shadowing-base-method)
            expected<void, status_code> insert_untracked() { return cbor::tags::unexpected<status_code>{status_code::size_limit_exceeded}; }
        } table;

        const auto input   = to_bytes("d81c19012c");
        auto       decoder = make_decoder<codec::shared_ptr, record_tags, borrow_shareable>(input);
        decoder.set_shared_ptr_scope(table);
        std::variant<int, shareable_view> decoded;
        const auto                        result = decoder(decoded);

        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::size_limit_exceeded);
        CHECK_EQ(decoded.index(), 0U);
        CHECK(decoder.tell() == input.begin());
        CHECK(decoder.seen == std::vector<std::uint64_t>{28});
    }

    TEST_CASE("raw references cannot be rebound to a different shared pointer scope") {
        const auto         bytes = to_bytes("82d81c01d81d00");
        encoded_array_view view{std::span<const std::byte>{bytes}};

        std::vector<std::byte> output;
        const auto             result = make_encoder<codec::shared_ptr>(output)(view);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::unsupported_operation);
        CHECK(output.empty());

        REQUIRE(make_encoder(output)(view));
        CHECK(output == bytes);
    }

    TEST_CASE("shared pointer forwarding needs a complete item on a multipass range") {
        std::vector<std::byte> output;
        auto                   encoder = make_encoder<codec::shared_ptr>(output);

        SUBCASE("single-pass input is left untouched") {
            using iterator = std::istreambuf_iterator<char>;
            using range    = std::ranges::subrange<iterator, iterator, std::ranges::subrange_kind::sized>;
            std::istringstream             input{"a!"};
            basic_encoded_item_view<range> view{range{iterator{input}, iterator{}, 2U}};
            const auto                     result = encoder(view);
            REQUIRE_FALSE(result);
            CHECK_EQ(result.error(), status_code::unsupported_operation);
            CHECK_EQ(input.peek(), 'a');
        }

        SUBCASE("a missing payload fails after recording the header") {
            const auto                         bytes = to_bytes("d81c");
            smart_ptr::shared_ptr_encode_scope table;
            encoder.set_shared_ptr_scope(table);
            const auto result = encoder(encoded_item_view{std::span<const std::byte>{bytes}});
            REQUIRE_FALSE(result);
            CHECK_EQ(result.error(), status_code::incomplete);
            CHECK_EQ(table.size(), 1U);
        }

        SUBCASE("trailing bytes cannot hide an extra shareable") {
            const auto bytes  = to_bytes("01d81c02");
            const auto result = encoder(encoded_item_view{std::span<const std::byte>{bytes}});
            REQUIRE_FALSE(result);
            CHECK_EQ(result.error(), status_code::trailing_input);
        }
        CHECK(output.empty());
    }

    TEST_CASE("consumed header bytes do not claim a complete item for forwarding") {
        const auto input   = to_bytes("c101");
        auto       decoder = make_decoder_with_options<consumed_bytes_decoder_options>(input);
        const auto prefix  = decoder(static_tag<1>{});

        REQUIRE(prefix);
        static_assert(std::same_as<typename decltype(prefix)::value_type, encoded_byte_view_for<decltype(input)>>);
        static_assert(!IsEncodedItemView<typename decltype(prefix)::value_type>);
        CHECK(to_hex(*prefix) == "c1");
        CHECK(prefix->span().data() == input.data());

        // A byte range encodes as a byte string, not an unchecked complete item.
        std::vector<std::byte> output;
        REQUIRE(make_encoder(output)(*prefix));
        CHECK(to_hex(output) == "41c1");

        int        payload{};
        const auto remaining = decoder(payload);
        REQUIRE(remaining);
        CHECK(payload == 1);
        CHECK(to_hex(*remaining) == "01");
    }

    TEST_CASE("consumed byte returns preserve precise header errors and terminal cursors") {
        auto        bytes           = to_bytes("a0");
        status_code expected_status = status_code::no_match_for_array_on_buffer;
        SUBCASE("wrong major type") {}
        SUBCASE("reserved additional information") {
            bytes           = to_bytes("9c");
            expected_status = status_code::invalid_additional_info;
        }
        SUBCASE("truncated argument") {
            bytes           = to_bytes("99ff");
            expected_status = status_code::incomplete;
        }

        auto dec    = make_decoder_with_options<consumed_bytes_decoder_options>(bytes);
        auto result = dec(as_array{0});
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), expected_status);
        // Contiguous fixed-width arguments reject missing bytes before consuming
        // the payload; unsized input consumes the available payload once.
        CHECK(dec.tell() == bytes.begin() + 1);

        const std::list<std::byte> storage(bytes.begin(), bytes.end());
        const std::ranges::subrange<std::list<std::byte>::const_iterator, std::list<std::byte>::const_iterator,
                                    std::ranges::subrange_kind::unsized>
            input{storage.begin(), storage.end()};
        static_assert(!std::ranges::sized_range<decltype(input)>);
        auto unsized_dec    = make_decoder_with_options<consumed_bytes_decoder_options>(input);
        auto unsized_result = unsized_dec(as_array{0});
        REQUIRE_FALSE(unsized_result);
        CHECK_EQ(unsized_result.error(), expected_status);
        CHECK(unsized_dec.tell() == input.end());
    }
}
