#include <algorithm>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/cbor_resumable_ring.h>
#include <cbor_tags/codec/typed_array.h>
#include <cstddef>
#include <cstdint>
#include <doctest/doctest.h>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

using namespace cbor::tags;

namespace {
static_assert(ResumableInputSource<input_ring<11>> && !ResumableOutputBuffer<input_ring<11>>);
static_assert(ResumableOutputBuffer<output_ring<11>> && !ResumableInputSource<output_ring<11>>);
static_assert(!std::is_copy_constructible_v<input_ring<11>> && !std::is_move_constructible_v<input_ring<11>>);
static_assert(!std::is_copy_assignable_v<output_ring<11>> && !std::is_move_assignable_v<output_ring<11>>);

struct whole_text {
    std::string text;

    template <typename Encoder> auto encode(Encoder &encoder) const { return encoder(text); }
};
} // namespace

namespace cbor::tags {
template <> struct resumable_retry_traits<whole_text> {
    static constexpr bool encode = true;
    static constexpr bool decode = false;
};
} // namespace cbor::tags

TEST_SUITE("roundtrip/resumable_ring") {
    TEST_CASE("short direct reads and empty chunks preserve the old input end across a wrap") {
        const std::uint32_t    expected = 65'536;
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(expected));

        input_ring<7> input{5};
        auto          decoder = make_resumable_decoder(input);
        std::uint32_t value{};
        auto          operation = decoder(value);

        CHECK(input.append({}) == 0);
        input.commit_written(0);
        CHECK(operation.resume() == resume_state::need_input);
        CHECK(input.writable_size() == input.capacity());
        REQUIRE(input.writable_span().size() == 2);
        CHECK_THROWS_AS(input.commit_written(3), std::out_of_range);
        CHECK(input.size() == 0);

        // Only one byte arrived. The second slot remains available to append().
        input.writable_span().front() = bytes.front();
        input.commit_written(1);
        CHECK(operation.resume() == resume_state::need_input);
        CHECK(operation.committed_bytes() == 0);
        CHECK_THROWS_AS(input.reclaim(input.end()), std::out_of_range);

        const auto old_end = input.end();
        const auto rest    = std::span{bytes}.subspan(1);
        REQUIRE(input.append(rest) == rest.size());
        REQUIRE(input.end().offset() > input.capacity());
        CHECK(std::ranges::equal(input.remaining(old_end), rest));
        CHECK(input.remaining_size(old_end) == rest.size());

        REQUIRE(operation.resume() == resume_state::done);
        REQUIRE(operation.result());
        CHECK(value == expected);
        CHECK_THROWS_AS((void)decoder(value), std::logic_error);

        input.reclaim(input.committed_position());
        CHECK(input.size() == 0);
        CHECK_THROWS_AS(input.reclaim(old_end), std::out_of_range);
        CHECK_THROWS_AS(input.reclaim(input_ring<7>{input.begin().offset()}.begin()), std::out_of_range);
    }

    TEST_CASE("a retained view keeps input full until the consumer releases it") {
        const std::string      text   = "abc";
        const auto             number = std::numeric_limits<std::uint64_t>::max();
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(text, number));

        input_ring<9>                                 input{7};
        auto                                          decoder = make_resumable_decoder(input);
        std::optional<decltype(decoder)::tstr_view_t> view;
        const auto                                    admitted = input.append(bytes);
        REQUIRE(admitted == input.capacity());
        REQUIRE(admitted < bytes.size());

        {
            auto reading = decoder(view.emplace());
            REQUIRE(reading.done());
            REQUIRE(reading.result());
        }

        // A whole scalar fits once the view's prefix is free. Repeated waits
        // while the view is in use must preserve its contents.
        std::uint64_t value{};
        auto          pending = decoder(value);
        const auto    rest    = std::span{bytes}.subspan(admitted);
        CHECK(input.writable_span().empty());
        CHECK(input.append(rest) == 0);
        CHECK(pending.resume() == resume_state::need_input);
        CHECK(std::string(*view) == text);

        view.reset();
        input.reclaim(input.committed_position());
        REQUIRE(input.append(rest) == rest.size());
        CHECK(input.writable_size() == 0);
        REQUIRE(pending.resume() == resume_state::done);
        REQUIRE(pending.result());
        CHECK(value == number);
    }

    TEST_CASE("output publication can advance while earlier writes are still in flight") {
        const std::string expected = "wrapped text";
        output_ring<16>   output{14};
        auto              encoder = make_resumable_encoder(output);
        {
            auto operation = encoder(expected);
            REQUIRE(operation.done());
            REQUIRE(operation.result());
        }

        auto published = output.begin();
        auto first     = output.committed_span(published);
        REQUIRE(first.size() == 2);
        published = std::next(published, 2);

        // Queue the second run without resending the first or freeing its storage.
        auto second = output.committed_span(published);
        REQUIRE_FALSE(second.empty());
        const auto queued = output.committed_position();
        CHECK(output.committed_span(queued).empty());
        CHECK(output.size() == first.size() + second.size());
        CHECK_THROWS_AS((void)output.committed_span(output_ring<16>{14}.begin()), std::out_of_range);

        // The next operation can commit more while both runs are outstanding.
        const int tail = 100;
        auto      next = encoder(tail);
        REQUIRE(next.done());
        REQUIRE(next.result());
        auto third = output.committed_span(queued);
        REQUIRE(third.size() == next.committed_bytes());

        // Complete each write in order and verify both items were delivered once.
        std::vector<std::byte> delivered(first.begin(), first.end());
        first                = {};
        const auto old_begin = output.begin();
        output.reclaim(published);
        CHECK_THROWS_AS((void)output.committed_span(old_begin), std::out_of_range);
        delivered.insert(delivered.end(), second.begin(), second.end());
        second = {};
        output.reclaim(queued);
        delivered.insert(delivered.end(), third.begin(), third.end());
        third = {};
        output.reclaim(output.committed_position());
        CHECK(output.writable_size() == output.capacity());

        std::string value;
        int         received{};
        auto        decoder = make_decoder(delivered);
        REQUIRE(decoder(value, received));
        CHECK(value == expected);
        CHECK(received == tail);
        CHECK(decoder.tell() == delivered.end());
    }

    TEST_CASE("partial writes carry a long payload through bounded rings") {
        std::vector<std::byte> expected(32'768);
        for (std::size_t index = 0; index < expected.size(); ++index)
            expected[index] = static_cast<std::byte>(index * 17);

        output_ring<11>        output{101};
        input_ring<7>          input{93};
        std::vector<std::byte> received;
        auto                   sending = make_resumable_encoder(output)(expected);
        auto                   reading = make_resumable_decoder(input)(received);

        REQUIRE_FALSE(sending.done());
        CHECK(sending.resume() == resume_state::need_output);
        CHECK_THROWS_AS((void)make_resumable_encoder(output)(expected), std::logic_error);

        // Release just the accepted prefix of each short write.
        std::size_t delivered{};
        while (!reading.done()) {
            const auto sent = [&] {
                const auto run = output.committed_span();
                return input.append(run.first(std::min(std::size_t{3}, run.size())));
            }();
            REQUIRE(sent != 0);
            delivered += sent;
            REQUIRE(delivered < expected.size() * 2);
            output.reclaim_prefix(sent);

            reading.resume();
            input.reclaim(input.committed_position());
            if (!sending.done())
                sending.resume();
        }

        REQUIRE(sending.done());
        REQUIRE(sending.result());
        REQUIRE(reading.result());
        CHECK(received == expected);
        CHECK(*sending.result() == delivered);
        CHECK(*reading.result() == delivered);
        CHECK(output.begin().offset() == 101 + delivered);
        CHECK(input.begin().offset() == 93 + delivered);
        CHECK(output.size() == 0);
        CHECK(input.size() == 0);
    }

    TEST_CASE("an ordinary retry too large for retained capacity fails without waiting forever") {
        const whole_text item{std::string(40, 'r')};

        SUBCASE("output") {
            output_ring<11> output;
            auto            operation = make_resumable_encoder(output)(item);
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::capacity_exceeded);
            CHECK(operation.committed_bytes() == 0);
            CHECK(output.size() == 0);
        }

        SUBCASE("input") {
            std::vector<std::byte> bytes;
            REQUIRE(make_encoder(bytes)(item));
            input_ring<11>                 input;
            auto                           decoder = make_resumable_decoder(input);
            decltype(decoder)::tstr_view_t view;
            auto                           operation = decoder(view);

            REQUIRE(input.append(bytes) == input.capacity());
            REQUIRE(operation.resume() == resume_state::done);
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::capacity_exceeded);
            CHECK(operation.committed_bytes() == 0);
            CHECK(input.size() == input.capacity());
        }
    }

    TEST_CASE("cancellation discards tentative output and retains committed bytes inside an item") {
        const rfc8746::typed_array<std::uint32_t> expected{1, 24, 65'536};
        output_ring<9>                            output;
        auto                                      operation = make_resumable_encoder<codec::typed_array>(output)(expected);
        REQUIRE_FALSE(operation.done());

        const auto committed = output.committed_position();
        REQUIRE(committed.offset() > 0);
        REQUIRE(output.position().offset() > committed.offset());
        CHECK(output.committed_span().size() == committed.offset());
        CHECK_THROWS_AS(output.reclaim(output.position()), std::out_of_range);
        CHECK_THROWS_AS(output.reclaim_prefix(output.size()), std::out_of_range);
        CHECK_THROWS_AS((void)output.committed_span(output.position()), std::out_of_range);

        operation.cancel();
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == status_code::cancelled);
        CHECK(output.position() == committed);
        CHECK(output.committed_position() == committed);
        CHECK(output.committed_span().size() == committed.offset());
        output.reclaim(committed);
        CHECK(output.size() == 0);
    }

    TEST_CASE("input cancellation preserves the partial item beyond the committed position") {
        const int              first  = 5;
        const auto             second = std::numeric_limits<std::uint64_t>::max();
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(first, second));

        input_ring<9> input{14};
        REQUIRE(input.append(bytes) == input.capacity());
        int           received{};
        std::uint64_t tail{};
        auto          operation = make_resumable_decoder(input)(received, tail);
        REQUIRE_FALSE(operation.done());
        REQUIRE(received == first);

        const auto committed = input.committed_position();
        const auto pending   = input.remaining_size(committed);
        REQUIRE(pending > 0);
        operation.cancel();
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == status_code::cancelled);
        CHECK(input.committed_position() == committed);
        input.reclaim(committed);
        CHECK(input.size() == pending);
    }

    TEST_CASE("the decoder rejects a destination in the unused part of the input ring") {
        const std::vector<std::byte> payload(3);
        std::vector<std::byte>       bytes;
        REQUIRE(make_encoder(bytes)(payload));

        input_ring<16> input;
        REQUIRE(input.append(bytes) == bytes.size());
        auto destination = input.writable_span().first(payload.size());
        auto operation   = make_resumable_decoder(input)(destination);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == status_code::input_output_aliasing);
    }

    TEST_CASE("absolute ring positions never wrap at the size limit") {
        constexpr auto last = std::numeric_limits<std::size_t>::max();
        CHECK_THROWS_AS((void)input_ring<1>{last}, std::length_error);

        output_ring<1> output{last - 1};
        const int      value     = 7;
        auto           operation = make_resumable_encoder(output)(value);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(output.committed_position().offset() == last);
        CHECK_THROWS_AS(output.reclaim(output.committed_position()), std::length_error);
        CHECK(output.begin().offset() == last - 1);
        CHECK(output.size() == 1);
    }
}
