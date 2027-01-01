#include "character_traits.h"
#include "test_util.h"

#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_raw_views.h>
#include <cbor_tags/cbor_resumable.h>
#include <cstdint>
#include <deque>
#include <iterator>
#include <list>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace cbor::tags;

namespace raw_view_test {

struct count_read {
    std::size_t &reads;

    const std::byte &operator()(std::byte &byte) const {
        ++reads;
        return byte;
    }
};

using counted_input = std::ranges::transform_view<std::ranges::ref_view<std::vector<std::byte>>, count_read>;
using source        = input_source<counted_input>;

struct derived_item : encoded_item_view {
    using encoded_item_view::encoded_item_view;
};

// This range selects the ordinary encoder's exact byte-string overload.
struct binary_string : encoded_item_view {
    using encoded_item_view::encoded_item_view;
    auto begin() const { return span().begin(); }
    auto end() const { return span().end(); }
};

// Resumable adapters construct the view codecs as intermediate bases.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct view_codec : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    // The array codec applies only after a header. The map codec overrides direct reads.
    status_code decode(encoded_array_view_for<source> &, major_type, std::byte) { return status_code::unsupported_operation; }
    status_code decode(encoded_map_view_for<source> &) { return status_code::unsupported_operation; }
};

std::vector<std::uint64_t>          rejected_tags;
std::vector<std::uint64_t>          tag_attempts;
std::vector<std::vector<std::byte>> observed_items;

// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct observe_item : codec::encoder_base<Self> {
    using codec::encoder_base<Self>::encode;

    template <typename Iterator> void observe_encoded_cbor_item(Iterator first, Iterator last) { observed_items.emplace_back(first, last); }
};

template <typename Self> struct reject_tag : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code observe_decoded_cbor_tag(std::uint64_t tag) {
        rejected_tags.push_back(tag);
        return status_code::unsupported_operation;
    }
};

template <typename Self> struct defer_tag : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code observe_decoded_cbor_tag(std::uint64_t tag) {
        tag_attempts.push_back(tag);
        if (tag == 1000 && !deferred) {
            deferred = true;
            return status_code::incomplete;
        }
        return status_code::success;
    }

    bool deferred{};
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

} // namespace raw_view_test

namespace cbor::tags {
template <typename T, typename Self> struct resumable_retry_traits<T, raw_view_test::view_codec<Self>> {
    static constexpr bool decode = true;
};

// The first complete tag always ends the operation, so incomplete reads have no effects.
template <typename T, typename Self> struct resumable_retry_traits<T, raw_view_test::reject_tag<Self>> {
    static constexpr bool decode = true;
};

template <typename T, typename Self> struct resumable_retry_traits<T, raw_view_test::defer_tag<Self>> {
    static constexpr bool decode = true;
};
} // namespace cbor::tags

namespace {

// The source protocol uses the const iterator as its position. Its difference
// type can be narrower than the absolute size_t offset.
struct distinct_source : input_source<std::deque<std::byte>> {
    using base = input_source<std::deque<std::byte>>;
    struct position_type : base::iterator {
        using difference_type = int;
        position_type()       = default;
        explicit position_type(base::iterator pos) : base::iterator(pos) {}

        // Keep the narrower position type across both prefix and postfix operations.
        // NOLINTBEGIN(bugprone-derived-method-shadowing-base-method)
        position_type &operator++() {
            base::iterator::operator++();
            return *this;
        }
        position_type &operator--() {
            base::iterator::operator--();
            return *this;
        }
        position_type operator++(int) {
            auto copy = *this;
            ++*this;
            return copy;
        }
        position_type operator--(int) {
            auto copy = *this;
            --*this;
            return copy;
        }
        // NOLINTEND(bugprone-derived-method-shadowing-base-method)
    };

    std::deque<std::byte> &bytes;
    explicit distinct_source(std::deque<std::byte> &input) : base(input), bytes(input) {}

    auto begin() { return bytes.begin(); }
    auto end() { return bytes.end(); }

    // The const source must expose the same narrow iterator at every boundary.
    // NOLINTBEGIN(bugprone-derived-method-shadowing-base-method)
    auto begin() const { return position_type{base::begin()}; }
    auto end() const { return position_type{base::end()}; }
    auto committed_position() const noexcept { return position_type{base::committed_position()}; }
    // NOLINTEND(bugprone-derived-method-shadowing-base-method)
};
static_assert(ResumableInputSource<distinct_source>);

using input_chunks = std::list<std::span<const std::byte>>;

template <typename Factory>
concept has_view_types = requires {
    typename Factory::bstr_view_t;
    typename Factory::tstr_view_t;
    typename Factory::encoded_item_view;
    typename Factory::encoded_array_view;
    typename Factory::encoded_map_view;
};

// Both decoder factory kinds name their views, encoders have none.
static_assert(has_view_types<decltype(make_resumable_decoder(std::declval<std::vector<std::byte> &>()))>);
static_assert(
    has_view_types<decltype(make_resumable_decoder(std::declval<decltype(make_input_source(std::declval<input_chunks &>())) &>()))>);
static_assert(!has_view_types<decltype(make_resumable_encoder(std::declval<std::vector<std::byte> &>()))>);

template <typename T> std::vector<std::byte> encode_one(const T &value) {
    std::vector<std::byte> wire;
    REQUIRE(make_encoder(wire)(value));
    return wire;
}

template <typename Range> std::vector<std::byte> copy_bytes(const Range &range) { return {range.begin(), range.end()}; }

// What the views should hold, each piece encoded on its own.
struct borrowed_message {
    std::string                text = "station";
    std::vector<std::byte>     blob;
    std::vector<std::uint32_t> values{1, 10, 1000, 100000};
    std::map<std::string, int> entries{{"a", 1}, {"b", 2}};
    int                        tail = 1000;

    borrowed_message() {
        for (std::size_t index = 0; index < 300; ++index)
            blob.push_back(static_cast<std::byte>(index & 0xff));
    }

    std::vector<std::byte> wire() const {
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(text, blob, values, entries, tail));
        return bytes;
    }
};

template <typename Text, typename Blob, typename Array, typename Map, typename Item>
void check_views(const borrowed_message &sent, const Text &text, const Blob &blob, const Array &array, const Map &map, const Item &item) {
    CHECK(std::string(text) == sent.text);
    CHECK(std::vector<std::byte>(blob) == sent.blob);
    CHECK(copy_bytes(array.bytes()) == encode_one(sent.values));
    CHECK(copy_bytes(map.bytes()) == encode_one(sent.entries));
    CHECK(copy_bytes(item.bytes()) == encode_one(sent.tail));
}

} // namespace

TEST_SUITE("cbor_wire/resumable") {

    TEST_CASE("decoder view aliases borrow from chunked input at every split") {
        const borrowed_message sent;
        const auto             wire = sent.wire();

        for (std::size_t cut = 0; cut <= wire.size(); ++cut) {
            CAPTURE(cut);
            input_chunks storage;
            auto         source  = make_input_source(storage);
            auto         decoder = make_resumable_decoder(source);

            decltype(decoder)::tstr_view_t        text;
            decltype(decoder)::bstr_view_t        blob;
            decltype(decoder)::encoded_array_view array;
            decltype(decoder)::encoded_map_view   map;
            decltype(decoder)::encoded_item_view  item;
            {
                auto operation = decoder(text, blob, array, map, item);
                storage.emplace_back(std::span<const std::byte>{wire}.first(cut));
                operation.resume();
                storage.emplace_back(std::span<const std::byte>{wire}.subspan(cut));
                operation.resume();
                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(*operation.result() == wire.size());
            }

            // The views point into the source, not the operation.
            check_views(sent, text, blob, array, map, item);
        }
    }

    TEST_CASE("decoder view aliases survive storage reallocation") {
        const borrowed_message sent;
        const auto             wire = sent.wire();

        std::vector<std::byte> input;
        auto                   decoder = make_resumable_decoder(input);

        decltype(decoder)::tstr_view_t        text;
        decltype(decoder)::bstr_view_t        blob;
        decltype(decoder)::encoded_array_view array;
        decltype(decoder)::encoded_map_view   map;
        decltype(decoder)::encoded_item_view  item;
        {
            // One byte per resume, so the vector reallocates under the decode.
            auto operation = decoder(text, blob, array, map, item);
            for (const auto byte : wire) {
                REQUIRE_FALSE(operation.done());
                input.push_back(byte);
                operation.resume();
            }
            REQUIRE(operation.done());
            REQUIRE(operation.result());
        }

        input.reserve(input.capacity() * 2 + 1);
        check_views(sent, text, blob, array, map, item);
    }

    TEST_CASE("raw views follow the source's const position across refresh") {
        std::deque<std::byte>                 bytes{std::byte{0x81}};
        distinct_source                       source{bytes};
        auto                                  decoder = make_resumable_decoder(source);
        decltype(decoder)::encoded_array_view view;

        auto operation = decoder(view);
        REQUIRE_FALSE(operation.done());
        bytes.push_back(std::byte{0x01});
        REQUIRE(operation.resume() == resume_state::done);
        REQUIRE(operation.result());
        CHECK(copy_bytes(view.bytes()) == to_bytes("8101"));
    }

    TEST_CASE("raw view codecs retain direct and contextual dispatch") {
        auto        bytes = to_bytes("80");
        std::size_t reads{};
        auto        counted = bytes | std::views::transform(raw_view_test::count_read{reads});
        auto        decoder = make_resumable_decoder<raw_view_test::view_codec>(counted);

        SUBCASE("a header codec owns the optional payload") {
            std::optional<decltype(decoder)::encoded_array_view> value;
            auto                                                 operation = decoder(value);
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::unsupported_operation);
        }
        SUBCASE("a direct codec runs before the built-in major check") {
            decltype(decoder)::encoded_map_view value;
            auto                                operation = decoder(value);
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::unsupported_operation);
        }
    }

    TEST_CASE("forwarding a raw item reports the complete item once across output suspension") {
        const auto              wire = encode_one(make_tag_pair(static_tag<1000>{}, 7));
        const encoded_item_view item{std::span{wire}};
        std::vector<std::byte>  output;
        raw_view_test::observed_items.clear();

        SUBCASE("ordinary encoder") { REQUIRE(make_encoder<raw_view_test::observe_item>(output)(item)); }

        SUBCASE("resumable encoder") {
            output.resize(wire.size());
            std::list<std::span<std::byte>> chunks{std::span{output}.first(1)};
            auto                            encoder   = make_resumable_encoder<raw_view_test::observe_item>(chunks);
            auto                            operation = encoder(item);
            REQUIRE_FALSE(operation.done());
            REQUIRE(raw_view_test::observed_items.size() == 1);
            CHECK(raw_view_test::observed_items.front() == wire);

            chunks.emplace_back(std::span{output}.subspan(1));
            operation.resume();
            REQUIRE(operation.done());
            REQUIRE(operation.result());
        }

        CHECK(output == wire);
        REQUIRE(raw_view_test::observed_items.size() == 1);
        CHECK(raw_view_test::observed_items.front() == wire);
    }

    TEST_CASE("a derived raw view reports its item once when output starts empty") {
        const auto                        wire = to_bytes("182a");
        const raw_view_test::derived_item item{std::span{wire}};
        std::vector<std::byte>            output(wire.size());
        std::list<std::span<std::byte>>   chunks;
        raw_view_test::observed_items.clear();

        auto encoder   = make_resumable_encoder<raw_view_test::observe_item>(chunks);
        auto operation = encoder(item);
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 0);
        REQUIRE(raw_view_test::observed_items.size() == 1);
        CHECK(raw_view_test::observed_items.front() == wire);

        chunks.emplace_back(std::span{output}.first(1));
        REQUIRE(operation.resume() == resume_state::need_output);
        CHECK(operation.committed_bytes() == 1);
        CHECK(output.front() == wire.front());

        chunks.emplace_back(std::span{output}.subspan(1));
        REQUIRE(operation.resume() == resume_state::done);
        REQUIRE(operation.result());
        CHECK(operation.committed_bytes() == wire.size());
        CHECK(output == wire);
        CHECK(raw_view_test::observed_items.size() == 1);
    }

    TEST_CASE("more specific overloads still win against a raw view base") {
        const auto             bytes = to_bytes("182a");
        std::vector<std::byte> output;
        raw_view_test::observed_items.clear();

        auto encoder = make_resumable_encoder<raw_view_test::observe_item>(output);
        SUBCASE("a byte string is an exact match") {
            const raw_view_test::binary_string value{std::span{bytes}};
            REQUIRE(encoder(value).result());
            CHECK(output == to_bytes("42182a"));
        }

        SUBCASE("the non-template header overload wins for two bases") {
            struct header : encoded_item_view, as_array {
                explicit header(std::span<const std::byte> data) : encoded_item_view{data}, as_array{0} {}
            };
            const header value{bytes};
            REQUIRE(encoder(value).result());
            CHECK(output == to_bytes("80"));
        }

        CHECK(raw_view_test::observed_items.empty());
    }

    TEST_CASE("only observed raw items need a forward range for direct forwarding") {
        using iterator = std::istreambuf_iterator<char>;
        using range    = std::ranges::subrange<iterator, iterator, std::ranges::subrange_kind::sized>;
        std::istringstream             input{"a!"};
        basic_encoded_item_view<range> item{range{iterator{input}, iterator{}, 2U}};
        std::vector<std::byte>         output;

        SUBCASE("the observer leaves single-pass input untouched") {
            auto encoder   = make_resumable_encoder<raw_view_test::observe_item>(output);
            auto operation = encoder(item);
            REQUIRE(operation.done());
            CHECK(operation.result() == cbor::tags::unexpected<status_code>{status_code::unsupported_operation});
            CHECK(operation.committed_bytes() == 0);
            CHECK(output.empty());
            CHECK(input.peek() == 'a');
        }

        SUBCASE("forwarding alone can consume a single-pass source") {
            auto encoder   = make_resumable_encoder(output);
            auto operation = encoder(item);
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(output == to_bytes("6121"));
        }

        SUBCASE("a derived view retains single-pass progress across a split") {
            struct stream_item : basic_encoded_item_view<range> {
                using basic_encoded_item_view<range>::basic_encoded_item_view;
            };

            stream_item derived{range{iterator{input}, iterator{}, 2U}};
            output.resize(2);
            std::list<std::span<std::byte>> chunks{std::span{output}.first(1)};
            auto                            encoder   = make_resumable_encoder(chunks);
            auto                            operation = encoder(derived);
            REQUIRE_FALSE(operation.done());
            CHECK(operation.committed_bytes() == 1);
            CHECK(output.front() == std::byte{0x61});

            chunks.emplace_back(std::span{output}.subspan(1));
            REQUIRE(operation.resume() == resume_state::done);
            REQUIRE(operation.result());
            CHECK(operation.committed_bytes() == 2);
            CHECK(output == to_bytes("6121"));
        }
    }

    TEST_CASE("encoded item views report a rejected tag exactly once") {
        const auto wire      = encode_one(make_tag_pair(static_tag<1000>{}, 7));
        const auto rejection = cbor::tags::unexpected<status_code>{status_code::unsupported_operation};
        raw_view_test::rejected_tags.clear();

        SUBCASE("ordinary decoder") {
            auto                                 decoder = make_decoder<raw_view_test::reject_tag>(wire);
            decltype(decoder)::encoded_item_view view;
            CHECK(decoder(view) == rejection);
        }

        const auto check_resumable = [&](std::vector<std::byte> input) {
            auto                                 decoder = make_resumable_decoder<raw_view_test::reject_tag>(input);
            decltype(decoder)::encoded_item_view view;
            auto                                 operation = decoder(view);

            // Rejection may finish the operation as soon as the multibyte tag arrives.
            while (!operation.done() && input.size() < wire.size()) {
                input.push_back(wire[input.size()]);
                operation.resume();
            }

            REQUIRE(operation.done());
            CHECK(operation.result() == rejection);
            CHECK(operation.committed_bytes() == 0);
            CHECK(view.size() == 0);
        };

        SUBCASE("resumable decoder with complete input") { check_resumable(wire); }
        SUBCASE("resumable decoder with one byte at a time") { check_resumable({}); }

        CHECK(raw_view_test::rejected_tags == std::vector<std::uint64_t>{1000});
    }

    TEST_CASE("an incomplete tag observer resumes before publishing a raw map") {
        // The key's tag succeeds before its payload arrives. The value's tag
        // defers once, with its payload still missing at the end of the map.
        const auto             wire = to_bytes("a1c701d903e802");
        std::vector<std::byte> input;
        raw_view_test::tag_attempts.clear();

        auto                                decoder = make_resumable_decoder<raw_view_test::defer_tag>(input);
        decltype(decoder)::encoded_map_view view;
        auto                                operation = decoder(view);
        for (const auto byte : wire) {
            REQUIRE_FALSE(operation.done());
            CHECK(operation.committed_bytes() == 0);
            CHECK(view.size() == 0);
            input.push_back(byte);
            operation.resume();
        }

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(operation.committed_bytes() == wire.size());
        CHECK(copy_bytes(view.bytes()) == wire);
        CHECK(raw_view_test::tag_attempts == std::vector<std::uint64_t>{7, 1000, 1000});
    }

    TEST_CASE("raw views reject the wrong major before waiting for a length") {
        auto input   = to_bytes("5a");
        auto decoder = make_resumable_decoder(input);
        auto check   = [&](auto &view, status_code expected) {
            auto operation = decoder(view);
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == expected);
            CHECK(operation.committed_bytes() == 0);
        };

        decltype(decoder)::encoded_array_view array;
        decltype(decoder)::encoded_map_view   map;
        check(array, status_code::no_match_for_array_on_buffer);
        check(map, status_code::no_match_for_map_on_buffer);
    }

    TEST_CASE("fragmented raw arrays scan a linear number of bytes") {
        const auto check = []<template <typename> typename... Codecs>() {
            for (const std::size_t count : {256U, 512U, 1024U}) {
                CAPTURE(count);
                const auto             wire = encode_one(std::vector<int>(count, 1));
                std::vector<std::byte> input;
                input.reserve(wire.size());

                // Count source reads before inspecting the borrowed view.
                std::size_t                                    reads{};
                auto                                           counted = input | std::views::transform(raw_view_test::count_read{reads});
                auto                                           decoder = make_resumable_decoder<Codecs...>(counted);
                typename decltype(decoder)::encoded_array_view view;
                auto                                           operation = decoder(view);
                for (const auto byte : wire) {
                    REQUIRE_FALSE(operation.done());
                    REQUIRE(operation.committed_bytes() == 0);
                    REQUIRE(view.size() == 0);
                    input.push_back(byte);
                    operation.resume();
                }

                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(*operation.result() == wire.size());
                CHECK(reads >= count);
                CHECK(reads <= 3 * wire.size());
                CHECK(copy_bytes(view.bytes()) == wire);
            }
        };

        check.operator()<>();
        check.operator()<raw_view_test::view_codec>();
    }

    TEST_CASE("raw views retain partial arguments and chunks without publishing a prefix") {
        // A tagged indefinite map contains a long integer key and an array
        // with chunked text, a byte string and a floating-point value.
        const auto                           wire   = to_bytes("d864bf1b0102030405060708837f780261626163ff590003010203fa3f800000ff");
        const auto                           prefix = to_bytes("01");
        input_chunks                         storage{prefix};
        auto                                 decoder = make_resumable_decoder(storage);
        decltype(decoder)::encoded_item_view view;
        auto                                 operation = decoder(view, view);
        for (std::size_t index = 0; index < wire.size(); ++index) {
            REQUIRE_FALSE(operation.done());
            REQUIRE(operation.committed_bytes() == prefix.size());
            REQUIRE(copy_bytes(view.bytes()) == prefix);
            storage.emplace_back(std::span{wire}.subspan(index, 1));
            operation.resume();
        }

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == prefix.size() + wire.size());
        CHECK(copy_bytes(view.bytes()) == wire);
    }

    TEST_CASE("raw views reject malformed fragments without committing the item") {
        const auto check = [](const std::vector<std::byte> &wire, status_code expected) {
            std::vector<std::byte>               input;
            auto                                 decoder = make_resumable_decoder(input);
            decltype(decoder)::encoded_item_view view;
            auto                                 operation = decoder(view);
            for (const auto byte : wire) {
                REQUIRE_FALSE(operation.done());
                input.push_back(byte);
                operation.resume();
            }
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == expected);
            CHECK(operation.committed_bytes() == 0);
            CHECK(view.size() == 0);
        };

        check(to_bytes("bf01ff"), status_code::malformed_structure);
        check(to_bytes("5f410161"), status_code::malformed_structure);
        check(to_bytes("81dc"), status_code::invalid_additional_info);
        check(to_bytes("bb8000000000000000"), status_code::size_limit_exceeded);
        check(std::vector<std::byte>(257, std::byte{0x81}), status_code::size_limit_exceeded);
    }

    TEST_CASE("contiguous borrowed views fail on the header instead of waiting for the payload") {
        // Every resumable source is non-contiguous, so these can never succeed.
        // The payload is 3 bytes and only 1 is there.
        const auto bytes = to_bytes("4361");
        const auto text  = to_bytes("6361");

        auto check = [](std::span<const std::byte> wire, auto &&target) {
            input_chunks storage{wire};
            auto         source    = make_input_source(storage);
            auto         operation = make_resumable_decoder(source)(target);
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::contiguous_view_on_non_contiguous_data);
        };

        std::span<const std::byte> span;
        check(bytes, span);
        check(bytes, as_bounded_size<1, 4>(span));
        check(bytes, as_bounded_size(span, 1, 4));
        CHECK(span.empty());

        test_util::basic_string_view<std::byte> byte_view;
        check(bytes, byte_view);

        std::string_view string_view;
        check(text, string_view);
        check(text, as_bounded_size<1, 4>(string_view));
        CHECK(string_view.empty());
    }
}
