#include "resumable_typed_array_fixture.h"
#include "test_util.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec/typed_array.h>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <list>
#include <memory>
#include <ranges>
#include <span>
#include <vector>

using namespace cbor::tags;

namespace {

using input_chunks  = std::list<std::span<const std::byte>>;
using output_chunks = std::list<std::span<std::byte>>;
using array_type    = rfc8746::typed_array<std::uint16_t>;

std::size_t tag_calls{};

// Resumable adapters construct the tag observers as intermediate bases.
// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct counting_tag : codec::encoder_base<Self> {
    using codec::encoder_base<Self>::encode;

    void encode(static_tag<64>) {
        ++tag_calls;
        static_cast<Self &>(*this).encode_tag_argument(64);
    }
};

template <typename Self> struct rejecting_typed_array_tag : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    status_code observe_decoded_cbor_tag(std::uint64_t) { return status_code::size_limit_exceeded; }

    void observe_encoded_cbor_tag(std::uint64_t) { throw cbor::tags::detail::encode_status_exception{status_code::size_limit_exceeded}; }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

constexpr std::array encoded{std::byte{0xd8}, std::byte{0x45}, std::byte{0x44}, std::byte{0x34},
                             std::byte{0x12}, std::byte{0xcd}, std::byte{0xab}};

void check_bad_typed_array_header(std::initializer_list<std::byte> bytes, status_code expected) {
    for (std::size_t cut = 0; cut <= bytes.size(); ++cut) {
        CAPTURE(cut);
        input_chunks chunks;
        auto         source = make_input_source(chunks);
        array_type   actual{99};
        auto         operation = make_resumable_decoder<codec::typed_array>(source)(actual);
        const auto   input     = std::span{bytes.begin(), bytes.size()};
        chunks.emplace_back(input.first(cut));
        operation.resume();
        if (!operation.done()) {
            chunks.emplace_back(input.subspan(cut));
            operation.resume();
        }
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == expected);
        CHECK(actual.values() == std::vector<std::uint16_t>{99});
    }
}

// Only max_size() differs from std::allocator
template <typename T> struct capped_allocator {
    using value_type = T;

    capped_allocator() = default;
    template <typename U> constexpr capped_allocator(const capped_allocator<U> &) noexcept {}

    T                        *allocate(std::size_t count) { return std::allocator<T>{}.allocate(count); }
    void                      deallocate(T *pointer, std::size_t count) noexcept { std::allocator<T>{}.deallocate(pointer, count); }
    [[nodiscard]] std::size_t max_size() const noexcept { return 1; }

    friend bool operator==(const capped_allocator &, const capped_allocator &) = default;
};

// Rejects at every split with the ordinary status, before committing input or
// touching the destination. make_value wraps a fresh copy of initial.
template <typename Storage, typename MakeValue>
void check_rejected_destination(std::span<const std::byte> bytes, const Storage &initial, MakeValue make_value, status_code expected) {
    Storage ordinary_storage = initial;
    auto    ordinary_value   = make_value(ordinary_storage);
    auto    ordinary         = make_decoder<codec::typed_array>(bytes)(ordinary_value);
    REQUIRE_FALSE(ordinary);
    CHECK(ordinary.error() == expected);

    for (std::size_t cut = 0; cut <= bytes.size(); ++cut) {
        CAPTURE(cut);
        input_chunks chunks;
        auto         source    = make_input_source(chunks);
        Storage      storage   = initial;
        auto         operation = make_resumable_decoder<codec::typed_array>(source)(make_value(storage));
        chunks.emplace_back(bytes.first(cut));
        operation.resume();
        if (!operation.done()) {
            chunks.emplace_back(bytes.subspan(cut));
            operation.resume();
        }

        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == expected);
        CHECK(source.committed_position().offset() == 0);
        CHECK(std::ranges::equal(resumable_test::stored_values(storage), resumable_test::stored_values(initial)));
    }
}

// Same for views. Ordinary decoding over contiguous bytes needs a span view,
// but checks in the same order.
template <typename MakeValue> void check_rejected_view(std::span<const std::byte> bytes, MakeValue make_value, status_code expected) {
    rfc8746::typed_array_view<std::uint16_t> ordinary_view;
    decltype(auto)                           ordinary_value = make_value(ordinary_view);
    auto                                     ordinary       = make_decoder<codec::typed_array>(bytes)(ordinary_value);
    REQUIRE_FALSE(ordinary);
    CHECK(ordinary.error() == expected);

    for (std::size_t cut = 0; cut <= bytes.size(); ++cut) {
        CAPTURE(cut);
        input_chunks                                                    chunks;
        auto                                                            source  = make_input_source(chunks);
        auto                                                            decoder = make_resumable_decoder<codec::typed_array>(source);
        rfc8746::typed_array_view_for<std::uint16_t, decltype(decoder)> view;
        auto                                                            operation = decoder(make_value(view));
        chunks.emplace_back(bytes.first(cut));
        operation.resume();
        if (!operation.done()) {
            chunks.emplace_back(bytes.subspan(cut));
            operation.resume();
        }

        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == expected);
        CHECK(source.committed_position().offset() == 0);
        CHECK(view.size() == 0);
    }
}

} // namespace

// This observer always rejects before mutating state, including on retries of
// the tagged header. It has no successful external effects to roll back.
namespace cbor::tags {
template <typename T, typename Self> struct resumable_retry_traits<T, rejecting_typed_array_tag<Self>> {
    static constexpr bool encode = true;
    static constexpr bool decode = true;
};

template <typename Self> struct resumable_retry_traits<static_tag<64>, counting_tag<Self>> {
    static constexpr bool encode = true;
};
} // namespace cbor::tags

TEST_SUITE("cbor_wire/resumable_typed_array") {
    TEST_CASE("a declared tag encoder can repeat until the typed array header commits") {
        const auto                expected = to_bytes("d840420102");
        std::vector<std::uint8_t> values{1, 2};

        for (std::size_t split = 0; split <= expected.size(); ++split) {
            CAPTURE(split);
            tag_calls = 0;

            std::vector<std::byte> bytes(expected.size());
            output_chunks          output{std::span{bytes}.first(split)};
            auto                   encoder   = make_resumable_encoder<counting_tag, codec::typed_array>(output);
            auto                   operation = encoder(rfc8746::as_typed_array(values));

            if (split != bytes.size()) {
                REQUIRE_FALSE(operation.done());
                output.emplace_back(std::span{bytes}.subspan(split));
                operation.resume();
            }

            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == expected.size());
            CHECK(bytes == expected);

            // The tag takes two bytes. A third byte commits the complete header.
            CHECK(tag_calls == (split < 3 ? 2 : 1));
        }
    }

    TEST_CASE("big endian floating payloads preserve independently specified nan bits") {
        using float_array = rfc8746::typed_array<float, rfc8746::typed_array_byte_order::big>;
        const std::array  bytes{std::byte{0xd8}, std::byte{0x51}, std::byte{0x48}, std::byte{0x7f}, std::byte{0xc1}, std::byte{0x23},
                                std::byte{0x45}, std::byte{0x80}, std::byte{0x00}, std::byte{0x00}, std::byte{0x00}};
        const float_array expected{std::bit_cast<float>(std::uint32_t{0x7fc12345}), -0.0F};
        for (std::size_t cut = 0; cut <= bytes.size(); ++cut) {
            CAPTURE(cut);
            input_chunks chunks;
            auto         source = make_input_source(chunks);
            float_array  actual;
            auto         decoder = make_resumable_decoder<codec::typed_array>(source)(actual);
            chunks.emplace_back(std::span{bytes}.first(cut));
            decoder.resume();
            if (!decoder.done()) {
                chunks.emplace_back(std::span{bytes}.subspan(cut));
                decoder.resume();
            }
            REQUIRE(decoder.result());
            REQUIRE(actual.values().size() == 2);
            CHECK(std::bit_cast<std::uint32_t>(actual.values()[0]) == 0x7fc12345);
            CHECK(std::bit_cast<std::uint32_t>(actual.values()[1]) == 0x80000000);

            std::array<std::byte, bytes.size()> output;
            output_chunks                       output_storage;
            auto                                sink    = make_output_buffer(output_storage);
            auto                                encoder = make_resumable_encoder<codec::typed_array>(sink)(expected);
            output_storage.emplace_back(std::span{output}.first(cut));
            encoder.resume();
            if (!encoder.done()) {
                output_storage.emplace_back(std::span{output}.subspan(cut));
                encoder.resume();
            }
            REQUIRE(encoder.result());
            CHECK(output == bytes);
        }
    }

    TEST_CASE("typed array headers preserve ordinary tag and definite byte string validation") {
        check_bad_typed_array_header({std::byte{0x80}}, status_code::no_match_for_tag_on_buffer);
        check_bad_typed_array_header({std::byte{0xd8}, std::byte{0x46}}, status_code::no_match_for_tag);
        check_bad_typed_array_header({std::byte{0xdf}}, status_code::invalid_additional_info);
        check_bad_typed_array_header({std::byte{0xd8}, std::byte{0x45}, std::byte{0x80}}, status_code::no_match_for_bstr_on_buffer);
        check_bad_typed_array_header({std::byte{0xd8}, std::byte{0x45}, std::byte{0x5f}}, status_code::no_match_for_bstr_on_buffer);
        check_bad_typed_array_header({std::byte{0xd8}, std::byte{0x45}, std::byte{0x5c}}, status_code::invalid_additional_info);
        check_bad_typed_array_header({std::byte{0xd8}, std::byte{0x45}, std::byte{0x43}}, status_code::unexpected_group_size);
    }

    TEST_CASE("ordinary tag observer rejection propagates through resumable typed array headers") {
        for (std::size_t cut = 0; cut <= encoded.size(); ++cut) {
            CAPTURE(cut);
            input_chunks chunks;
            auto         source = make_input_source(chunks);
            array_type   actual{99};
            auto         decoder = make_resumable_decoder<rejecting_typed_array_tag, codec::typed_array>(source)(actual);
            chunks.emplace_back(std::span{encoded}.first(cut));
            decoder.resume();
            if (!decoder.done()) {
                chunks.emplace_back(std::span{encoded}.subspan(cut));
                decoder.resume();
            }
            REQUIRE(decoder.done());
            REQUIRE_FALSE(decoder.result());
            CHECK(decoder.result().error() == status_code::size_limit_exceeded);
            CHECK(actual.values() == std::vector<std::uint16_t>{99});
            CHECK(source.committed_position().offset() == 0);
        }

        const array_type                      expected{0x1234, 0xabcd};
        std::array<std::byte, encoded.size()> output;
        output_chunks                         chunks{std::span{output}};
        auto                                  sink = make_output_buffer(chunks);
        auto encoder                               = make_resumable_encoder<rejecting_typed_array_tag, codec::typed_array>(sink)(expected);
        REQUIRE(encoder.done());
        REQUIRE_FALSE(encoder.result());
        CHECK(encoder.result().error() == status_code::size_limit_exceeded);
        CHECK(encoder.committed_bytes() == 0);
        CHECK(sink.committed_position().offset() == 0);
    }

    TEST_CASE("truncated payload commits only complete elements and preserves unfinished input") {
        for (std::size_t cut = 0; cut != encoded.size(); ++cut) {
            CAPTURE(cut);
            input_chunks chunks;
            auto         source = make_input_source(chunks);
            array_type   actual{99};
            auto         operation = make_resumable_decoder<codec::typed_array>(source)(actual);
            chunks.emplace_back(std::span{encoded}.first(cut));
            operation.resume();
            REQUIRE_FALSE(operation.done());

            if (cut < 3) {
                CHECK(actual.values() == std::vector<std::uint16_t>{99});
                CHECK(source.committed_position().offset() == 0);
                CHECK(std::ranges::distance(operation.remaining_input()) == static_cast<std::ptrdiff_t>(cut));
            } else {
                const auto complete = (cut - 3) / 2;
                REQUIRE(actual.values().size() == complete);
                if (complete != 0) {
                    CHECK(actual.values().front() == 0x1234);
                }
                CHECK(source.committed_position().offset() == 3 + complete * 2);
                CHECK(std::ranges::distance(operation.remaining_input()) == static_cast<std::ptrdiff_t>((cut - 3) % 2));
            }
        }
    }

    TEST_CASE("header admission reserves storage before payload arrival and empty payload clears the destination") {
        const std::array header{std::byte{0xd8}, std::byte{0x45}, std::byte{0x59}, std::byte{0x08}, std::byte{0x00}};
        input_chunks     chunks;
        auto             source = make_input_source(chunks);
        array_type       actual{99};
        auto             operation = make_resumable_decoder<codec::typed_array>(source)(actual);
        chunks.emplace_back(std::span{header});
        operation.resume();
        CHECK_FALSE(operation.done());
        CHECK(actual.values().empty());
        CHECK(actual.values().capacity() >= 1024);
        CHECK(source.committed_position().offset() == header.size());
        operation.cancel();

        const std::array empty{std::byte{0xd8}, std::byte{0x45}, std::byte{0x40}};
        input_chunks     empty_chunks;
        auto             empty_source = make_input_source(empty_chunks);
        array_type       empty_actual{99};
        auto             empty_operation = make_resumable_decoder<codec::typed_array>(empty_source)(empty_actual);
        empty_chunks.emplace_back(std::span{empty});
        empty_operation.resume();
        REQUIRE(empty_operation.done());
        REQUIRE(empty_operation.result());
        CHECK(*empty_operation.result() == empty.size());
        CHECK(empty_actual.values().empty());
    }

    TEST_CASE("impossible destination reservation reports allocation failure without payload bytes") {
        // This aligned element count exceeds vector::max_size without allocating memory.
        const std::array header{std::byte{0xd8}, std::byte{0x45}, std::byte{0x5b}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff},
                                std::byte{0xff}, std::byte{0xff}, std::byte{0xff}, std::byte{0xff}, std::byte{0xfe}};
        input_chunks     chunks;
        auto             source = make_input_source(chunks);
        array_type       actual;
        auto             operation = make_resumable_decoder<codec::typed_array>(source)(actual);
        chunks.emplace_back(std::span{header});
        operation.resume();
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        if constexpr (sizeof(std::size_t) < sizeof(std::uint64_t)) {
            CHECK(operation.result().error() == status_code::size_limit_exceeded);
        } else {
            CHECK(operation.result().error() == status_code::out_of_memory);
            CHECK(source.committed_position().offset() == header.size());
        }
        CHECK(actual.values().empty());
    }

    TEST_CASE("typed array bounds reject lengths like ordinary decoding") {
        const std::array two{std::byte{0xd8}, std::byte{0x45}, std::byte{0x44}, std::byte{0x34},
                             std::byte{0x12}, std::byte{0xcd}, std::byte{0xab}};
        const std::array odd{std::byte{0xd8}, std::byte{0x45}, std::byte{0x43}, std::byte{0x34}, std::byte{0x12}, std::byte{0xcd}};
        const auto owned  = [](std::size_t min, std::size_t max) { return [=](auto &array) { return as_bounded_size(array, min, max); }; };
        const auto ranged = [](std::size_t min, std::size_t max) {
            return [=](auto &values) { return as_bounded_size(rfc8746::as_typed_array(values), min, max); };
        };
        const array_type                 initial{99};
        const std::vector<std::uint16_t> initial_values{99};

        check_rejected_destination(std::span{two}, initial, owned(0, 1), status_code::size_limit_exceeded);
        check_rejected_destination(std::span{two}, initial, owned(3, 5), status_code::size_limit_exceeded);
        check_rejected_destination(std::span{two}, initial_values, ranged(0, 1), status_code::size_limit_exceeded);
        check_rejected_destination(std::span{two}, initial_values, ranged(3, 5), status_code::size_limit_exceeded);
        check_rejected_destination(
            std::span{two}, initial, [](auto &array) { return as_bounded_size<0, 1>(array); }, status_code::size_limit_exceeded);
        check_rejected_destination(
            std::span{two}, initial_values, [](auto &values) { return as_bounded_size<3, 5>(rfc8746::as_typed_array(values)); },
            status_code::size_limit_exceeded);

        // An odd length past a bound reports the bound, inside it the alignment
        check_rejected_destination(std::span{odd}, initial, owned(0, 1), status_code::size_limit_exceeded);
        check_rejected_destination(std::span{odd}, initial_values, ranged(0, 1), status_code::size_limit_exceeded);
        check_rejected_destination(std::span{odd}, initial, owned(0, 4), status_code::unexpected_group_size);
        check_rejected_destination(std::span{odd}, initial_values, ranged(0, 4), status_code::unexpected_group_size);
    }

    TEST_CASE("typed array bounds reject a long header before reserving storage") {
        // Claims 1 GiB of payload, none of which arrives
        const std::array header{std::byte{0xd8}, std::byte{0x45}, std::byte{0x5a}, std::byte{0x40},
                                std::byte{0x00}, std::byte{0x00}, std::byte{0x00}};
        auto             check = [&](auto &values, auto value) {
            const auto   capacity = values.capacity();
            input_chunks chunks{std::span<const std::byte>{header}};
            auto         source    = make_input_source(chunks);
            auto         operation = make_resumable_decoder<codec::typed_array>(source)(value);
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::size_limit_exceeded);
            CHECK(source.committed_position().offset() == 0);
            CHECK(values == std::vector<std::uint16_t>{99});
            CHECK(values.capacity() == capacity);
        };

        array_type owned{99};
        check(owned.values(), as_bounded_size<0, 16>(owned));
        check(owned.values(), as_bounded_size(owned, 0, 16));
        std::vector<std::uint16_t> values{99};
        check(values, as_bounded_size<0, 16>(rfc8746::as_typed_array(values)));
        check(values, as_bounded_size(rfc8746::as_typed_array(values), 0, 16));
    }

    TEST_CASE("borrowed destinations reject counts they can't hold like ordinary decoding") {
        std::array<std::uint16_t, 3> fixed{97, 98, 99};
        check_rejected_destination(
            std::span{encoded}, fixed, [](auto &array) { return rfc8746::as_typed_array(std::span{array}); },
            status_code::unexpected_group_size);

        const std::list<std::uint16_t> linked{97, 98, 99};
        check_rejected_destination(
            std::span{encoded}, linked, [](auto &list) { return rfc8746::as_typed_array(std::ranges::subrange(list)); },
            status_code::unexpected_group_size);

        const std::vector<std::uint16_t, capped_allocator<std::uint16_t>> capped{99};
        check_rejected_destination(
            std::span{encoded}, capped, [](auto &values) { return rfc8746::as_typed_array(values); }, status_code::size_limit_exceeded);
    }

    TEST_CASE("typed array views reject lengths like ordinary decoding") {
        const std::array odd{std::byte{0xd8}, std::byte{0x45}, std::byte{0x43}, std::byte{0x34}, std::byte{0x12}, std::byte{0xcd}};
        const auto bounded = [](std::size_t min, std::size_t max) { return [=](auto &view) { return as_bounded_size(view, min, max); }; };

        check_rejected_view(std::span{encoded}, [](auto &view) { return as_bounded_size<0, 1>(view); }, status_code::size_limit_exceeded);
        check_rejected_view(std::span{encoded}, bounded(3, 5), status_code::size_limit_exceeded);

        // An odd length past a bound reports the bound, otherwise the alignment
        check_rejected_view(std::span{odd}, bounded(0, 1), status_code::size_limit_exceeded);
        check_rejected_view(std::span{odd}, bounded(0, 4), status_code::unexpected_group_size);
        check_rejected_view(std::span{odd}, [](auto &view) -> auto & { return view; }, status_code::unexpected_group_size);
    }

    TEST_CASE("a typed array view over a span fails once the string head arrives") {
        // Resumable sources are never contiguous
        input_chunks                             chunks;
        auto                                     source = make_input_source(chunks);
        rfc8746::typed_array_view<std::uint16_t> view;
        auto                                     operation = make_resumable_decoder<codec::typed_array>(source)(view);
        chunks.emplace_back(std::span{encoded}.first(2));
        CHECK(operation.resume() == resume_state::need_input);
        chunks.emplace_back(std::span{encoded}.subspan(2, 1));
        CHECK(operation.resume() == resume_state::done);
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == status_code::contiguous_view_on_non_contiguous_data);
        CHECK(source.committed_position().offset() == 0);
    }

    TEST_CASE("typed array bounds reject an encode before writing") {
        const array_type                 expected{0x1234, 0xabcd};
        const std::vector<std::uint16_t> values{0x1234, 0xabcd};
        auto                             check = [](const auto &value) {
            std::vector<std::byte> ordinary_bytes;
            const auto             ordinary = make_encoder<codec::typed_array>(ordinary_bytes)(value);
            REQUIRE_FALSE(ordinary);
            CHECK(ordinary.error() == status_code::size_limit_exceeded);

            std::array<std::byte, encoded.size()> output{};
            output_chunks                         chunks{std::span{output}};
            auto                                  sink      = make_output_buffer(chunks);
            auto                                  operation = make_resumable_encoder<codec::typed_array>(sink)(value);
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::size_limit_exceeded);
            CHECK(operation.committed_bytes() == 0);
            CHECK(sink.position().offset() == 0);
        };

        check(as_bounded_size<0, 1>(expected));
        check(as_bounded_size<3, 5>(expected));
        check(as_bounded_size(expected, 0, 1));
        check(as_bounded_size<0, 1>(rfc8746::as_typed_array(values)));
        check(as_bounded_size(rfc8746::as_typed_array(values), 3, 5));
    }

    TEST_CASE("typed array leaves following items available and reports the consumed size") {
        std::vector<std::byte> bytes(encoded.begin(), encoded.end());
        bytes.push_back(std::byte{0x18});
        bytes.push_back(std::byte{0x2a});
        input_chunks chunks;
        auto         source = make_input_source(chunks);
        array_type   actual;
        {
            auto operation = make_resumable_decoder<codec::typed_array>(source)(actual);
            chunks.emplace_back(std::span<const std::byte>{bytes});
            operation.resume();
            REQUIRE(operation.result());
            CHECK(*operation.result() == encoded.size());
            CHECK(actual.values() == std::vector<std::uint16_t>{0x1234, 0xabcd});
            CHECK(std::ranges::distance(operation.remaining_input()) == 2);
        }

        unsigned value{};
        auto     following = make_resumable_decoder(source)(value);
        REQUIRE(following.done());
        REQUIRE(following.result());
        CHECK(*following.result() == 2);
        CHECK(value == 42);
    }

    TEST_CASE("encoding preserves exact wire bytes and commits only complete elements while waiting") {
        const array_type expected{0x1234, 0xabcd};
        for (std::size_t size = 0; size <= encoded.size(); ++size) {
            CAPTURE(size);
            std::vector<std::byte> bytes(size);
            output_chunks          chunks;
            auto                   sink      = make_output_buffer(chunks);
            auto                   operation = make_resumable_encoder<codec::typed_array>(sink)(expected);
            chunks.emplace_back(std::span{bytes});
            operation.resume();
            if (size == encoded.size()) {
                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(*operation.result() == encoded.size());
                CHECK(std::ranges::equal(bytes, encoded));
            } else {
                REQUIRE_FALSE(operation.done());
                const auto committed = size < 3 ? 0 : 3 + ((size - 3) / 2) * 2;
                CHECK(sink.committed_position().offset() == committed);
                CHECK(static_cast<std::ptrdiff_t>(operation.committed_bytes()) == static_cast<std::ptrdiff_t>(committed));
                CHECK(std::ranges::equal(std::ranges::subrange(sink.begin(), sink.committed_position()),
                                         std::span{encoded}.first(committed)));
            }
        }
    }
}

TEST_SUITE("cbor_wire/resumable_typed_array") {
    TEST_CASE("abandoning a pending typed encode discards its partial element") {
        const rfc8746::typed_array<std::uint32_t> expected{std::vector<std::uint32_t>{0x11223344}};
        std::vector<std::byte>                    reference;
        REQUIRE(make_encoder<codec::typed_array>(reference)(expected));
        const auto                      header_size = reference.size() - sizeof(std::uint32_t);
        std::vector<std::byte>          first(header_size + 1);
        std::vector<std::byte>          second(16);
        std::list<std::span<std::byte>> chunks{std::span{first}};
        auto                            sink = make_output_buffer(chunks);

        std::array<std::byte, 16>       replacement_bytes;
        std::list<std::span<std::byte>> replacement_chunks{std::span{replacement_bytes}};
        auto                            replacement_sink = make_output_buffer(replacement_chunks);

        {
            auto operation = make_resumable_encoder<codec::typed_array>(sink)(expected);
            REQUIRE_FALSE(operation.done());
            REQUIRE(operation.committed_bytes() == header_size);
            REQUIRE(sink.position().offset() == first.size());

            SUBCASE("destruction") {}
            SUBCASE("move assignment") {
                operation = make_resumable_encoder<codec::typed_array>(replacement_sink)(42);
                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(sink.position() == sink.committed_position());
            }
        }
        CHECK(sink.position() == sink.committed_position());

        chunks.emplace_back(second);
        auto next = make_resumable_encoder(sink)(42);
        REQUIRE(next.done());
        REQUIRE(next.result());
        std::vector<std::byte> scalar;
        REQUIRE(make_encoder(scalar)(42));
        reference.resize(header_size);
        reference.insert(reference.end(), scalar.begin(), scalar.end());
        auto committed = std::ranges::subrange(sink.begin(), sink.committed_position());
        CHECK(std::ranges::equal(committed, reference));
        CHECK(next.committed_bytes() == scalar.size());
    }
}
