#include "require_optional.h"

#include <array>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/cbor_resumable_source.h>
#include <cstdint>
#include <deque>
#include <doctest/doctest.h>
#include <iterator>
#include <list>
#include <ranges>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace ct = cbor::tags;

namespace {

using input_storage  = std::list<std::span<const std::byte>>;
using output_storage = std::list<std::span<std::byte>>;
using input_type     = decltype(ct::make_input_source(std::declval<input_storage &>()));
using output_type    = decltype(ct::make_output_buffer(std::declval<output_storage &>()));

static_assert(ct::CborInputBuffer<input_type>);
static_assert(std::ranges::bidirectional_range<const input_type>);
static_assert(std::ranges::sized_range<const input_type>);
static_assert(!std::ranges::contiguous_range<input_type>);
static_assert(ct::CborOutputBuffer<output_type>);
static_assert(std::ranges::sized_range<const output_type>);

static_assert(ct::ResumableInputSource<input_type>);
static_assert(ct::ResumableOutputBuffer<output_type>);

template <typename Range> auto bytes_of(Range &&range) {
    return std::vector<std::byte>(std::ranges::begin(range), std::ranges::end(range));
}

// Count traversal independently of source offsets to detect hidden prewalks.
struct counted_iterator {
    using value_type        = std::byte;
    using difference_type   = std::ptrdiff_t;
    using iterator_category = std::bidirectional_iterator_tag;
    using iterator_concept  = std::bidirectional_iterator_tag;

    std::list<std::byte>::iterator position;
    std::size_t                   *increments{};

    std::byte        &operator*() const { return *position; }
    counted_iterator &operator++() {
        ++*increments;
        ++position;
        return *this;
    }
    counted_iterator operator++(int) {
        auto previous = *this;
        ++*this;
        return previous;
    }
    counted_iterator &operator--() {
        --position;
        return *this;
    }
    counted_iterator operator--(int) {
        auto previous = *this;
        --*this;
        return previous;
    }
    friend bool operator==(const counted_iterator &left, const counted_iterator &right) { return left.position == right.position; }
};

// Owning node chunks expose a constant-time size while counting every byte
// increment, including predecessor recovery after actual tail growth.
struct counted_sized_chunk {
    std::list<std::byte> bytes;
    std::size_t         *increments{};

    counted_sized_chunk(std::list<std::byte> value, std::size_t *counter) : bytes(std::move(value)), increments(counter) {}

    // Relocation must move nodes even when the library's list move can throw.
    counted_sized_chunk(const counted_sized_chunk &)            = delete;
    counted_sized_chunk &operator=(const counted_sized_chunk &) = delete;
    counted_sized_chunk(counted_sized_chunk &&)                 = default;
    counted_sized_chunk &operator=(counted_sized_chunk &&)      = default;

    counted_iterator begin() { return {.position = bytes.begin(), .increments = increments}; }
    counted_iterator end() { return {.position = bytes.end(), .increments = increments}; }
    std::size_t      size() const { return bytes.size(); }
};

using unsized_chunk   = std::ranges::subrange<counted_iterator>;
using unsized_storage = std::list<unsized_chunk>;
using unsized_source  = decltype(ct::make_input_source(std::declval<unsized_storage &>()));

static_assert(std::bidirectional_iterator<counted_iterator>);
static_assert(std::ranges::sized_range<counted_sized_chunk>);
static_assert(!std::ranges::sized_range<unsized_chunk>);
static_assert(ct::CborInputBuffer<unsized_source>);
static_assert(!std::ranges::sized_range<unsized_source>);

template <typename Storage> void check_input_windows(Storage &storage, std::span<const std::byte> expected) {
    auto source = ct::make_input_source(storage);
    auto cursor = source.begin();
    REQUIRE_FALSE(expected.empty());

    std::size_t offset{};
    while (offset != expected.size()) {
        const auto window = require_optional(source.borrow_window(cursor));
        REQUIRE_FALSE(window.empty());
        CHECK(window.front() == expected[offset]);
        const auto available = require_optional(source.available_span(cursor));
        CHECK(available.data() == window.data());
        CHECK(available.size() == window.size());

        // A repeated borrow or zero-length consume preserves the current tail.
        source.consume_window(cursor, 0);
        const auto repeated = require_optional(source.borrow_window(cursor));
        CHECK(repeated.data() == window.data());
        CHECK(repeated.size() == window.size());
        const auto count = std::min(std::size_t{2}, window.size());
        source.consume_window(cursor, count);
        offset += count;
        CHECK(cursor.offset() == offset);
        CHECK(bytes_of(source.remaining(cursor)) == bytes_of(expected.subspan(offset)));
    }

    const auto exhausted = require_optional(source.borrow_window(cursor));
    CHECK(exhausted.empty());
    CHECK(cursor == source.end());
    CHECK(cursor.offset() == expected.size());
}

template <typename Storage> void check_output_windows(Storage &storage, std::span<const std::byte> expected) {
    auto source = ct::make_output_buffer(storage);
    REQUIRE_FALSE(expected.empty());

    std::size_t offset{};
    while (offset != expected.size()) {
        const auto window = require_optional(source.borrow_window());
        REQUIRE_FALSE(window.empty());
        const auto available = require_optional(source.available_output_span());
        CHECK(available.data() == window.data());

        // Publication advances only through the span that received these bytes.
        source.consume_window(0);
        const auto count = std::min(std::size_t{2}, window.size());
        std::copy_n(expected.begin() + static_cast<std::ptrdiff_t>(offset), count, window.begin());
        source.consume_window(count);
        offset += count;
        CHECK(source.position().offset() == offset);
        CHECK(bytes_of(source) == bytes_of(expected.first(offset)));
    }

    const auto exhausted = require_optional(source.borrow_window());
    CHECK(exhausted.empty());
    CHECK(std::ranges::empty(source.remaining_output()));
    source.commit();
    CHECK(source.committed_position().offset() == expected.size());
}

} // namespace

TEST_SUITE("resumable/source") {

    TEST_CASE("const owning chunks preserve input references across growth") {
        const std::uint32_t    expected = 1000;
        std::vector<std::byte> encoded;
        REQUIRE(ct::make_encoder(encoded)(expected));
        REQUIRE(encoded.size() > 1);

        // Cover indexed and node-based outer and inner storage independently.
        auto check = [&]<typename Storage>() {
            using chunk = typename Storage::value_type;
            for (std::size_t split = 0; split <= encoded.size(); ++split) {
                CAPTURE(split);
                Storage     storage{chunk(encoded.begin(), encoded.begin() + static_cast<std::ptrdiff_t>(split))};
                const auto &input  = storage;
                auto        source = ct::make_input_source(input);
                static_assert(ct::ResumableInputSource<decltype(source)>);
                static_assert(std::same_as<std::ranges::range_reference_t<decltype(source)>, const std::byte &>);
                static_assert(!ct::detail::ResumableOutputStorage<const Storage>);
                auto          decoder = ct::make_resumable_decoder(source);
                std::uint32_t decoded{};
                auto          operation = decoder(decoded);
                if (split != encoded.size()) {
                    REQUIRE_FALSE(operation.done());
                    storage.back().insert(storage.back().end(), encoded.begin() + static_cast<std::ptrdiff_t>(split), encoded.end());
                    operation.resume();
                }
                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(decoded == expected);
                auto end = source.end();
                CHECK(*--end == encoded.back());
            }
        };
        check.template operator()<std::vector<std::vector<std::byte>>>();
        check.template operator()<std::vector<std::list<std::byte>>>();
        check.template operator()<std::list<std::vector<std::byte>>>();
        check.template operator()<std::list<std::list<std::byte>>>();
    }

    TEST_CASE("zero consumption preserves uninitialized empty input and output cursors") {
        std::vector<std::span<std::byte>> storage;
        auto                              input      = ct::make_input_source(storage);
        auto                              output     = ct::make_output_buffer(storage);
        auto                              cursor     = input.begin();
        const auto                        checkpoint = output.position();
        input.consume_window(cursor, 0);
        output.consume_window(0);
        CHECK(cursor == input.end());
        CHECK(cursor.offset() == 0);
        CHECK(output.position() == checkpoint);

        std::array<std::byte, 2> bytes{};
        storage.emplace_back(bytes);
        input.refresh();
        output.refresh();
        input.consume_window(cursor, 0);
        output.consume_window(0);
        REQUIRE(output.write(std::array{std::byte{7}}) == 1);
        CHECK(*cursor == std::byte{7});
        CHECK(cursor.offset() == 0);
        CHECK(output.position().offset() == 1);
    }

    TEST_CASE_TEMPLATE("indexed deque bytes retain checkpoints across growth in mixed outer ranges", Storage,
                       std::vector<std::deque<std::byte>>, std::deque<std::deque<std::byte>>, std::list<std::deque<std::byte>>) {
        Storage storage;
        storage.emplace_back();
        storage.emplace_back(std::initializer_list<std::byte>{std::byte{1}, std::byte{2}});
        auto source = ct::make_input_source(storage);
        auto cursor = source.begin();
        REQUIRE(*cursor == std::byte{1});
        ++cursor;
        auto checkpoint = cursor;
        ++cursor;
        REQUIRE(cursor == source.end());
        auto saved_end   = cursor;
        auto dynamic_end = source.end();

        // Growing a deque's map invalidates its byte iterators. The old tail
        // must be read before the descriptors appended in this same refresh.
        storage.back().resize(2048, std::byte{3});
        storage.emplace_back();
        storage.emplace_back(std::initializer_list<std::byte>{std::byte{4}, std::byte{5}});
        source.refresh();
        CHECK(checkpoint.offset() == 1);
        CHECK(*checkpoint == std::byte{2});
        CHECK(cursor.offset() == 2);
        CHECK(*cursor == std::byte{3});
        CHECK_FALSE(source.borrow_window(cursor).has_value());
        REQUIRE(source.advance(cursor, 2046) == 2046);
        CHECK(*cursor == std::byte{4});
        CHECK(cursor.offset() == 2048);

        // A saved exhausted position stays at its original absolute offset;
        // the end marker instead tracks the complete refreshed extent.
        --saved_end;
        CHECK(*saved_end == std::byte{2});
        CHECK(saved_end.offset() == 1);
        --dynamic_end;
        CHECK(*dynamic_end == std::byte{5});
        CHECK(dynamic_end.offset() == 2049);
        --cursor;
        CHECK(*cursor == std::byte{3});
        CHECK(cursor.offset() == 2047);
    }

    TEST_CASE("owning node relocation preserves active empty and exhausted cursor states") {
        for (const std::size_t initial_size : {std::size_t{0}, std::size_t{2}}) {
            for (const bool exhausted : {false, true}) {
                CAPTURE(initial_size);
                CAPTURE(exhausted);
                std::size_t                      increments{};
                std::vector<counted_sized_chunk> storage;
                storage.reserve(1);
                storage.emplace_back(std::list<std::byte>(initial_size, std::byte{2}), &increments);
                auto       source   = ct::make_input_source(storage);
                auto       cursor   = source.begin();
                const auto consumed = exhausted ? initial_size : initial_size / 2;
                REQUIRE(source.advance(cursor, consumed) == consumed);
                CHECK((cursor == source.end()) == (consumed == initial_size));
                auto       checkpoint = cursor;
                const auto traversed  = increments;

                // reserve moves each owning list, invalidating the former end
                // while preserving its element iterators and byte count.
                const auto *previous_data = storage.data();
                storage.reserve(storage.capacity() + 2);
                REQUIRE(storage.data() != previous_data);
                for (int probe = 0; probe != 5; ++probe) {
                    source.refresh();
                    CHECK((cursor == source.end()) == (consumed == initial_size));
                    CHECK((checkpoint == source.end()) == (consumed == initial_size));
                    CHECK(increments == traversed);
                }

                storage.front().bytes.push_back(std::byte{3});
                storage.emplace_back(std::list<std::byte>{std::byte{4}}, &increments);
                source.refresh();
                if (consumed != initial_size) {
                    CHECK(*cursor == std::byte{2});
                    ++cursor;
                }
                REQUIRE(*cursor == std::byte{3});
                ++cursor;
                REQUIRE(*cursor == std::byte{4});
                ++cursor;
                REQUIRE(cursor == source.end());
                const auto recovery = initial_size != 0 && exhausted ? 1u : 0u;
                CHECK(increments == initial_size + 2 + recovery);
                CHECK(cursor.offset() == initial_size + 2);

                const auto completed = increments;
                for (int probe = 0; probe != 5; ++probe) {
                    source.refresh();
                    CHECK(cursor == source.end());
                    CHECK(increments == completed);
                }
                CHECK(checkpoint.offset() == consumed);
                CHECK(*checkpoint == (consumed == initial_size ? std::byte{3} : std::byte{2}));
            }
        }
    }

    TEST_CASE("unsized node growth changes the boundary without prewalking or unchanged retries") {
        std::list<std::byte> bytes{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
        std::list<std::byte> appended{std::byte{5}};
        std::size_t          increments{};
        const auto           middle = std::next(bytes.begin(), 2);
        unsized_storage      storage{{counted_iterator{.position = bytes.begin(), .increments = &increments},
                                      counted_iterator{.position = middle, .increments = &increments}}};
        auto                 source = ct::make_input_source(storage);
        auto                 cursor = source.begin();
        REQUIRE(source.advance(cursor, 2) == 2);
        REQUIRE(cursor == source.end());
        auto saved_end   = cursor;
        auto dynamic_end = source.end();
        CHECK(increments == 2);
        for (int probe = 0; probe != 5; ++probe) {
            source.refresh();
            CHECK(cursor == source.end());
            CHECK(increments == 2);
        }

        storage.back() = unsized_chunk{counted_iterator{.position = bytes.begin(), .increments = &increments},
                                       counted_iterator{.position = bytes.end(), .increments = &increments}};
        storage.emplace_back(counted_iterator{.position = appended.begin(), .increments = &increments},
                             counted_iterator{.position = appended.end(), .increments = &increments});
        source.refresh();
        CHECK(increments == 2);
        REQUIRE(*cursor == std::byte{3});
        CHECK(increments == 3);
        REQUIRE(source.advance(cursor, 3) == 3);
        CHECK(cursor == source.end());
        CHECK(cursor.offset() == 5);
        CHECK(increments == 6);
        for (int probe = 0; probe != 5; ++probe) {
            source.refresh();
            CHECK(cursor == source.end());
            CHECK(increments == 6);
        }

        --saved_end;
        CHECK(*saved_end == std::byte{2});
        CHECK(saved_end.offset() == 1);
        --dynamic_end;
        CHECK(*dynamic_end == std::byte{5});
        CHECK_THROWS_AS(dynamic_end.offset(), std::logic_error);
    }

    TEST_CASE("input windows rebind after reserve without changing the extent") {
        const std::vector<std::byte> expected{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
        auto                         bytes = expected;
        const auto                   check = [&](auto &source) {
            auto       cursor  = source.begin();
            const auto initial = require_optional(source.borrow_window(cursor));
            REQUIRE(initial.data() == bytes.data());
            source.consume_window(cursor, 1);
            auto checkpoint = cursor;

            const auto *previous_data = bytes.data();
            bytes.reserve(bytes.capacity() + bytes.size());
            REQUIRE(bytes.data() != previous_data);
            source.refresh();

            CHECK(source.size() == expected.size());
            const auto tail = require_optional(source.borrow_window(cursor));
            REQUIRE(tail.data() == bytes.data() + 1);
            CHECK(tail.size() == expected.size() - 1);
            const auto saved = require_optional(source.borrow_window(checkpoint));
            REQUIRE(saved.data() == bytes.data() + 1);
            CHECK(bytes_of(source.remaining(cursor)) == bytes_of(std::span(expected).subspan(1)));
        };

        SUBCASE("flat vector") {
            auto source = ct::make_input_source(bytes);
            check(source);
        }
        SUBCASE("borrowed view of a vector") {
            std::vector<std::ranges::ref_view<std::vector<std::byte>>> storage{std::views::all(bytes)};
            auto                                                       source = ct::make_input_source(storage);
            check(source);
        }
    }

    TEST_CASE("output windows rebind a borrowed vector after reserve only") {
        std::vector<std::byte>                                     bytes(4);
        std::vector<std::ranges::ref_view<std::vector<std::byte>>> storage{std::views::all(bytes)};
        auto                                                       source = ct::make_output_buffer(storage);
        auto                                                       window = require_optional(source.borrow_window());
        REQUIRE(window.data() == bytes.data());
        REQUIRE_FALSE(window.empty());
        window.front() = std::byte{1};
        source.consume_window(1);
        source.commit();
        const auto checkpoint = source.position();

        const auto *previous_data = bytes.data();
        bytes.reserve(bytes.capacity() + bytes.size());
        REQUIRE(bytes.data() != previous_data);
        source.refresh();
        source.restore(checkpoint);

        const auto restored = require_optional(source.borrow_window());
        REQUIRE(restored.data() == bytes.data() + 1);
        const std::array tail{std::byte{2}, std::byte{3}, std::byte{4}};
        REQUIRE(source.write(tail) == tail.size());
        CHECK(bytes == std::vector<std::byte>{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}});
        CHECK(source.position().offset() == bytes.size());
    }

    TEST_CASE("span input tails grow and reseat before outer descriptors relocate") {
        const std::array original{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
        const auto       replacement = original;
        const std::array appended{std::byte{5}, std::byte{6}};
        REQUIRE(replacement.data() != original.data());

        for (const std::size_t initial_size : {std::size_t{0}, std::size_t{2}}) {
            CAPTURE(initial_size);
            std::vector<std::span<const std::byte>> storage{std::span(original).first(initial_size)};
            auto                                    source  = ct::make_input_source(storage);
            auto                                    cursor  = source.begin();
            const auto                              initial = require_optional(source.borrow_window(cursor));
            REQUIRE(initial.size() == initial_size);
            const auto consumed = initial_size / 2;
            REQUIRE(source.advance(cursor, consumed) == consumed);
            auto checkpoint = cursor;

            source.refresh();

            // Growth must expose the old tail's new bytes even at exhaustion.
            storage.back() = original;
            source.refresh();
            const auto grown = require_optional(source.borrow_window(cursor));
            REQUIRE(grown.data() == original.data() + consumed);
            CHECK(grown.size() == original.size() - consumed);

            // A same-size descriptor can move its backing bytes independently.
            storage.back() = replacement;
            source.refresh();
            const auto reseated = require_optional(source.borrow_window(cursor));
            REQUIRE(reseated.data() == replacement.data() + consumed);
            const auto saved = require_optional(source.borrow_window(checkpoint));
            REQUIRE(saved.data() == replacement.data() + consumed);
            REQUIRE(source.advance(cursor, original.size() - consumed) == original.size() - consumed);
            REQUIRE(cursor == source.end());

            // Moving descriptors and adding empty spans must retain the old offset.
            storage.reserve(storage.capacity() + 3);
            storage.emplace_back();
            storage.emplace_back(appended);
            source.refresh();
            CHECK(cursor.offset() == original.size());
            const auto next = require_optional(source.borrow_window(cursor));
            REQUIRE(next.data() == appended.data());
            CHECK(bytes_of(source.remaining(cursor)) == bytes_of(appended));
            std::vector<std::byte> expected_remaining(std::next(replacement.begin(), static_cast<std::ptrdiff_t>(consumed)),
                                                      replacement.end());
            expected_remaining.insert(expected_remaining.end(), appended.begin(), appended.end());
            CHECK(bytes_of(source.remaining(checkpoint)) == expected_remaining);
        }
    }

    TEST_CASE("span tail growth precedes descriptors appended in the same refresh") {
        const std::array                        bytes{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}, std::byte{6}};
        const auto                              all = std::span(bytes);
        std::vector<std::span<const std::byte>> storage{all.first(2)};
        auto                                    source = ct::make_input_source(storage);
        auto                                    cursor = source.begin();
        REQUIRE(source.advance(cursor, 2) == 2);
        REQUIRE(cursor == source.end());

        storage.back() = all.first(4);
        storage.reserve(storage.capacity() + 3);
        storage.emplace_back();
        storage.emplace_back(all.subspan(4));
        source.refresh();

        CHECK(cursor.offset() == 2);
        CHECK(source.size() == bytes.size());
        CHECK(bytes_of(source.remaining(cursor)) == bytes_of(all.subspan(2)));
    }

    TEST_CASE("span output tails grow and reseat without changing the write offset") {
        std::array<std::byte, 4>          original{};
        std::array<std::byte, 4>          replacement{};
        std::vector<std::span<std::byte>> storage{std::span(original).first(2)};
        auto                              source = ct::make_output_buffer(storage);
        auto                              window = require_optional(source.borrow_window());
        REQUIRE_FALSE(window.empty());
        window.front() = std::byte{1};
        source.consume_window(1);
        source.commit();

        storage.back() = original;
        source.refresh();
        const auto grown = require_optional(source.borrow_window());
        REQUIRE(grown.data() == original.data() + 1);
        REQUIRE(grown.size() == original.size() - 1);

        replacement    = original;
        storage.back() = replacement;
        source.refresh();
        const auto reseated = require_optional(source.borrow_window());
        REQUIRE(reseated.data() == replacement.data() + 1);
        const std::array tail{std::byte{2}, std::byte{3}, std::byte{4}};
        REQUIRE(source.write(tail) == tail.size());
        CHECK(bytes_of(replacement) == std::vector<std::byte>{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}});
        CHECK(original[1] == std::byte{});
        CHECK(source.position().offset() == replacement.size());
    }

    TEST_CASE_TEMPLATE("input windows preserve tails across partial and exact consumption", Storage,
                       std::vector<std::span<const std::byte>>, std::deque<std::span<const std::byte>>,
                       std::list<std::span<const std::byte>>) {
        const std::array bytes{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}};
        const auto       all = std::span(bytes);
        Storage          storage{{}, all.first(3), {}, all.subspan(3), {}};
        check_input_windows(storage, all);
    }

    TEST_CASE_TEMPLATE("input windows survive descriptor growth and discover append at exhaustion", Storage,
                       std::vector<std::span<const std::byte>>, std::deque<std::span<const std::byte>>,
                       std::list<std::span<const std::byte>>) {
        const std::array first{std::byte{1}, std::byte{2}, std::byte{3}};
        const std::array second{std::byte{4}, std::byte{5}};
        Storage          storage{{}, std::span(first), {}};
        auto             source = ct::make_input_source(storage);
        auto             cursor = source.begin();

        const auto initial = require_optional(source.borrow_window(cursor));
        REQUIRE(initial.size() == first.size());
        source.consume_window(cursor, 1);
        const auto checkpoint = cursor;
        const auto window     = require_optional(source.borrow_window(cursor));
        for (int i = 0; i != 256; ++i) {
            storage.emplace_back(second);
            source.refresh();
        }

        // Growing vector/deque descriptors must not invalidate the borrowed bytes.
        CHECK(window.data() == first.data() + 1);
        source.consume_window(cursor, window.size());
        CHECK(cursor.offset() == first.size());
        CHECK(*checkpoint == first[1]);
        CHECK(checkpoint.offset() == 1);
        const auto next = require_optional(source.borrow_window(cursor));
        REQUIRE(next.size() == second.size());
        CHECK(next.data() == second.data());

        REQUIRE(source.advance(cursor, 256 * second.size()) == 256 * second.size());
        const auto exhausted = require_optional(source.borrow_window(cursor));
        REQUIRE(exhausted.empty());
        const auto exhausted_offset = cursor.offset();
        storage.emplace_back(std::span<const std::byte>{});
        source.refresh();
        const auto after_empty = require_optional(source.borrow_window(cursor));
        CHECK(after_empty.empty());
        storage.emplace_back(first);
        source.refresh();
        const auto appended = require_optional(source.borrow_window(cursor));
        REQUIRE(appended.size() == first.size());
        CHECK(appended.data() == first.data());
        source.consume_window(cursor, first.size());
        CHECK(cursor.offset() == exhausted_offset + first.size());
        const auto final_window = require_optional(source.borrow_window(cursor));
        CHECK(final_window.empty());
    }

    TEST_CASE_TEMPLATE("output windows preserve written prefixes across empty descriptors", Storage, std::vector<std::span<std::byte>>,
                       std::deque<std::span<std::byte>>, std::list<std::span<std::byte>>) {
        std::array<std::byte, 3> first{};
        std::array<std::byte, 2> second{};
        Storage                  storage{{}, std::span(first), {}, std::span(second), {}};
        const std::array         expected{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}};
        check_output_windows(storage, expected);
    }

    TEST_CASE_TEMPLATE("output windows survive descriptor growth and discover append at exhaustion", Storage,
                       std::vector<std::span<std::byte>>, std::deque<std::span<std::byte>>, std::list<std::span<std::byte>>) {
        std::array<std::byte, 3> first{};
        std::array<std::byte, 2> second{};
        std::array<std::byte, 1> last{};
        Storage                  storage{{}, std::span(first), {}};
        auto                     source = ct::make_output_buffer(storage);
        auto                     window = require_optional(source.borrow_window());
        REQUIRE(window.size() == first.size());
        window[0] = std::byte{1};
        source.consume_window(1);
        window = require_optional(source.borrow_window());
        for (int i = 0; i != 256; ++i) {
            storage.emplace_back(second);
            source.refresh();
        }

        CHECK(window.data() == first.data() + 1);
        REQUIRE(window.size() == first.size() - 1);
        window[0] = std::byte{2};
        window[1] = std::byte{3};
        source.consume_window(window.size());
        CHECK(source.position().offset() == first.size());
        CHECK(bytes_of(source) == bytes_of(first));

        source.write(std::vector<std::byte>(256 * second.size(), std::byte{7}));
        const auto exhausted = require_optional(source.borrow_window());
        REQUIRE(exhausted.empty());
        const auto exhausted_offset = source.position().offset();
        storage.emplace_back(std::span<std::byte>{});
        source.refresh();
        const auto after_empty = require_optional(source.borrow_window());
        CHECK(after_empty.empty());
        storage.emplace_back(last);
        source.refresh();
        window = require_optional(source.borrow_window());
        REQUIRE(window.size() == last.size());
        CHECK(window.data() == last.data());
        window[0] = std::byte{9};
        source.consume_window(last.size());
        CHECK(source.position().offset() == exhausted_offset + last.size());
        const auto final_window = require_optional(source.borrow_window());
        CHECK(final_window.empty());
    }

    TEST_CASE("fixed descriptor spans support repeated input and output windows") {
        const std::array expected{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}};
        const auto       all = std::span(expected);
        std::array       input_descriptors{std::span<const std::byte>{}, all.first(3), std::span<const std::byte>{}, all.subspan(3),
                                           std::span<const std::byte>{}};
        auto             input = std::span(input_descriptors);
        check_input_windows(input, all);

        std::array<std::byte, 3> first{};
        std::array<std::byte, 2> second{};
        std::array               output_descriptors{std::span<std::byte>{}, std::span<std::byte>(first), std::span<std::byte>{},
                                                    std::span<std::byte>(second), std::span<std::byte>{}};
        auto                     output = std::span(output_descriptors);
        check_output_windows(output, expected);
    }

    TEST_CASE_TEMPLATE("unsized sequences reserve from complete headers without prewalking payload", T, std::string, std::vector<std::byte>,
                       std::vector<double>) {
        T expected;
        if constexpr (ct::IsTextString<T>)
            expected.assign(64, 'a');
        else if constexpr (ct::IsBinaryString<T>)
            expected.assign(64, std::byte{0xab});
        else
            expected.assign(64, 1.5);

        std::vector<std::byte> wire;
        REQUIRE(ct::make_encoder(wire)(expected));
        using header_type = std::conditional_t<ct::IsTextString<T>, ct::as_text_any,
                                               std::conditional_t<ct::IsBinaryString<T>, ct::as_bstr_any, ct::as_array_any>>;
        header_type decoded_header;
        auto        header_decoder = ct::make_decoder(wire);
        REQUIRE(header_decoder(decoded_header));
        REQUIRE(decoded_header.size == expected.size());
        std::list<std::byte> header(wire.cbegin(), header_decoder.tell());
        std::list<std::byte> payload(header_decoder.tell(), wire.cend());
        std::size_t          increments{};
        unsized_storage      storage;
        auto                 source = ct::make_input_source(storage);
        T                    actual;
        auto                 operation = ct::make_resumable_decoder(source)(actual);
        storage.emplace_back(counted_iterator{.position = header.begin(), .increments = &increments},
                             counted_iterator{.position = header.end(), .increments = &increments});
        operation.resume();

        REQUIRE_FALSE(operation.done());
        CHECK(actual.empty());
        CHECK(actual.capacity() >= expected.size());
        CHECK(increments == header.size());
        const auto capacity = actual.capacity();

        // Admit the complete payload so only a prewalk, not retries, can add traversal.
        storage.emplace_back(counted_iterator{.position = payload.begin(), .increments = &increments},
                             counted_iterator{.position = payload.end(), .increments = &increments});

        operation.resume();
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        CHECK(actual == expected);
        CHECK(actual.capacity() == capacity);
        CHECK(increments == wire.size());
    }

    TEST_CASE("unsized integer input reserves from the header and traverses payload once") {
        const std::vector<std::int64_t> expected{1, 256, -65537};
        std::vector<std::byte>          header_wire;
        std::vector<std::byte>          payload_wire;
        REQUIRE(ct::make_encoder(header_wire)(ct::as_array{expected.size()}));
        auto encoder = ct::make_encoder(payload_wire);
        for (const auto value : expected)
            REQUIRE(encoder(value));

        std::list<std::byte>      header(header_wire.begin(), header_wire.end());
        std::list<std::byte>      payload(payload_wire.begin(), payload_wire.end());
        std::size_t               increments{};
        unsized_storage           storage;
        auto                      source = ct::make_input_source(storage);
        std::vector<std::int64_t> actual;
        auto                      operation = ct::make_resumable_decoder(source)(actual);
        storage.emplace_back(counted_iterator{.position = header.begin(), .increments = &increments},
                             counted_iterator{.position = header.end(), .increments = &increments});
        operation.resume();

        REQUIRE_FALSE(operation.done());
        CHECK(actual.empty());
        CHECK(actual.capacity() >= expected.size());
        CHECK(increments == header_wire.size());
        const auto capacity = actual.capacity();

        storage.emplace_back(counted_iterator{.position = payload.begin(), .increments = &increments},
                             counted_iterator{.position = payload.end(), .increments = &increments});

        operation.resume();
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == header_wire.size() + payload_wire.size());
        CHECK(actual == expected);
        CHECK(actual.capacity() == capacity);
        CHECK(increments == header_wire.size() + payload_wire.size());
    }

    TEST_CASE("integer arrays traverse admitted unsized chunks once") {
        const std::vector<std::int64_t> expected{0, 24, -25, 256, -65537, 4294967296LL};
        std::vector<std::byte>          wire;
        REQUIRE(ct::make_encoder(wire)(expected));
        std::list<std::byte> bytes(wire.begin(), wire.end());
        const auto           middle = std::next(bytes.begin(), std::ssize(bytes) / 2);
        std::size_t          increments{};
        unsized_storage      storage;
        auto                 source = ct::make_input_source(storage);

        // Admit the complete item before decoding, so retries cannot add legitimate traversal.
        storage.emplace_back(counted_iterator{.position = bytes.begin(), .increments = &increments},
                             counted_iterator{.position = middle, .increments = &increments});
        storage.emplace_back(counted_iterator{.position = middle, .increments = &increments},
                             counted_iterator{.position = bytes.end(), .increments = &increments});
        source.refresh();
        CHECK(increments == 0U);
        std::vector<std::int64_t> actual;
        auto                      operation = ct::make_resumable_decoder(source)(actual);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        CHECK(actual == expected);
        CHECK(increments == wire.size());
    }

    TEST_CASE_TEMPLATE("committing a sized input end leaves appended bytes unread", Storage, std::vector<std::byte>, std::list<std::byte>) {
        bool use_marker{};
        SUBCASE("end marker") { use_marker = true; }
        SUBCASE("advanced cursor") { use_marker = false; }

        for (const bool initially_empty : {false, true}) {
            CAPTURE(initially_empty);
            Storage bytes;
            if (!initially_empty)
                REQUIRE(ct::make_encoder(bytes)(1));

            auto       source = ct::make_input_source(bytes);
            const auto prefix = bytes.size();
            auto       cursor = source.begin();
            REQUIRE(source.advance(cursor, prefix) == prefix);
            REQUIRE(cursor == source.end());

            source.commit(use_marker ? source.end() : cursor);
            REQUIRE(source.committed_position().offset() == prefix);

            int  value{};
            auto operation = ct::make_resumable_decoder(source)(value);
            REQUIRE_FALSE(operation.done());

            REQUIRE(ct::make_encoder(bytes)(2));
            REQUIRE(operation.resume() == ct::resume_state::done);
            REQUIRE(operation.result());
            CHECK(value == 2);
            CHECK(operation.committed_bytes() == 1);
            CHECK(source.committed_position().offset() == prefix + 1);
        }
    }

    TEST_CASE("input cursors survive empty chunks and later admission") {
        std::array    first{std::byte{1}, std::byte{2}};
        std::array    second{std::byte{3}, std::byte{4}};
        input_storage storage;
        auto          source = ct::make_input_source(storage);
        auto          cursor = source.begin();
        CHECK(cursor == source.end());

        storage.emplace_back();
        source.refresh();
        CHECK(storage.size() == 1);

        storage.emplace_back();
        storage.emplace_back(first);
        source.refresh();
        CHECK(source.size() == 2);
        CHECK(*cursor == std::byte{1});
        CHECK(source.advance(cursor, 2) == 2);
        CHECK(cursor == source.end());
        CHECK(cursor.offset() == 2);
        source.commit(cursor);

        std::array batch{std::span<const std::byte>{}, std::span<const std::byte>(second), std::span<const std::byte>{}};
        storage.insert(storage.end(), batch.begin(), batch.end());
        source.refresh();
        CHECK(*cursor == std::byte{3});
        CHECK(source.committed_position().offset() == 2);
        CHECK(bytes_of(source.remaining(cursor)) == std::vector<std::byte>(second.begin(), second.end()));

        auto tail = source.end();
        --tail;
        CHECK(*tail == std::byte{4});
        CHECK(tail.offset() == 3);
        --tail;
        --tail;
        CHECK(*tail == std::byte{2});

        source.acquire();
        CHECK_THROWS_AS(source.acquire(), std::logic_error);
        source.release();
        CHECK_NOTHROW(source.acquire());
        source.release();
    }

    TEST_CASE_TEMPLATE("input descriptors can relocate without invalidating checkpoints", Storage, std::vector<std::span<const std::byte>>,
                       std::deque<std::span<const std::byte>>) {
        std::array bytes{std::byte{5}, std::byte{6}, std::byte{7}};
        Storage    storage;
        auto       source = ct::make_input_source(storage);
        storage.emplace_back(bytes);
        source.refresh();

        auto cursor = source.begin();
        ++cursor;
        auto checkpoint = cursor;
        source.advance(cursor, 2);
        REQUIRE(cursor == source.end());

        for (int i = 0; i != 256; ++i) {
            storage.emplace_back(bytes);
            source.refresh();
        }
        CHECK(*checkpoint == std::byte{6});
        CHECK(*cursor == std::byte{5});
        CHECK(checkpoint.offset() == 1);
        CHECK(cursor.offset() == 3);
        CHECK(source.size() == 257 * bytes.size());
    }

    TEST_CASE("noncontiguous input preserves inner iterator traversal") {
        std::list<std::byte> first(64, std::byte{9});
        std::list<std::byte> second(32, std::byte{7});
        std::size_t          increments{};
        unsized_storage      storage;
        auto                 source = ct::make_input_source(storage);
        storage.emplace_back(counted_iterator{.position = first.begin(), .increments = &increments},
                             counted_iterator{.position = first.end(), .increments = &increments});
        source.refresh();
        storage.emplace_back(counted_iterator{.position = second.begin(), .increments = &increments},
                             counted_iterator{.position = second.end(), .increments = &increments});
        source.refresh();
        CHECK(increments == 0);

        auto cursor = source.begin();
        CHECK_FALSE(source.available_span(cursor).has_value());
        CHECK_FALSE(source.borrow_window(cursor).has_value());
        CHECK(increments == 0);
        CHECK(source.advance(cursor, 64) == 64);
        CHECK(increments == 64);
        CHECK(*cursor == std::byte{7});
        CHECK(source.advance(cursor, 40) == 32);
        CHECK(increments == 96);
        CHECK(cursor.offset() == 96);
        CHECK(cursor == source.end());

        --cursor;
        CHECK(*cursor == std::byte{7});
        CHECK(cursor.offset() == 95);
        auto last = source.end();
        --last;
        CHECK(last == cursor);
    }

    TEST_CASE("fixed descriptor spans provide input without owning storage") {
        std::array first{std::byte{1}, std::byte{2}};
        std::array second{std::byte{3}};
        std::array descriptors{std::span<const std::byte>{}, std::span<const std::byte>(first), std::span<const std::byte>{},
                               std::span<const std::byte>(second), std::span<const std::byte>{}};
        auto       storage = std::span(descriptors);
        auto       source  = ct::make_input_source(storage);
        CHECK(source.size() == 3);
        auto       cursor  = source.begin();
        const auto initial = require_optional(source.available_span(cursor));
        CHECK(initial.size() == 2);
        source.advance(cursor, 2);
        const auto remaining = require_optional(source.available_span(cursor));
        CHECK(remaining.size() == 1);
        CHECK(*cursor == std::byte{3});
        auto last = source.end();
        --last;
        CHECK(*last == std::byte{3});
    }

    TEST_CASE("output retries overwrite tentative bytes and expose only the written prefix") {
        std::array<std::byte, 2> first{};
        std::array<std::byte, 3> second{};
        output_storage           storage;
        auto                     source = ct::make_output_buffer(storage);
        storage.emplace_back(first);
        source.refresh();
        auto checkpoint = source.position();

        const std::array values{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
        CHECK(source.write(values) == first.size());
        CHECK(source.size() == 2);
        CHECK(source.committed_position().offset() == 0);

        source.restore(checkpoint);
        CHECK(source.size() == 0);
        CHECK(source.begin() == source.end());
        storage.emplace_back(second);
        source.refresh();
        source.write(values);
        source.commit();
        CHECK(source.size() == values.size());
        CHECK(source.committed_position().offset() == values.size());
        CHECK(bytes_of(std::ranges::subrange(checkpoint, source.position())) == std::vector<std::byte>(values.begin(), values.end()));
        CHECK(bytes_of(source) == std::vector<std::byte>(values.begin(), values.end()));
        CHECK(std::ranges::distance(source.remaining_output()) == 1);
    }

    TEST_CASE("normal codecs operate on typed input and output buffers") {
        std::deque<unsigned char>                                   first(2);
        std::deque<unsigned char>                                   second(32);
        std::list<std::ranges::ref_view<std::deque<unsigned char>>> storage;
        auto                                                        output = ct::make_output_buffer(storage);
        storage.emplace_back(first);
        storage.emplace_back(second);
        output.refresh();
        CHECK_FALSE(output.borrow_window().has_value());

        const std::vector<std::uint32_t> values{1, 24, 1024};
        auto                             encoder = ct::make_encoder(output);
        REQUIRE(encoder(values));
        output.commit();

        std::list<decltype(std::ranges::subrange(output.begin(), output.position()))> input_descriptors;
        input_descriptors.emplace_back(output.begin(), output.position());
        auto                       input   = ct::make_input_source(input_descriptors);
        auto                       decoder = ct::make_decoder(input);
        std::vector<std::uint32_t> decoded;
        REQUIRE(decoder(decoded));
        CHECK(decoded == values);
    }

    TEST_CASE("noncontiguous output windows fall back to one traversal") {
        std::list<std::byte> first(3);
        std::list<std::byte> second(2);
        std::size_t          increments{};
        unsized_storage      storage;
        auto                 source = ct::make_output_buffer(storage);
        storage.emplace_back(counted_iterator{.position = first.begin(), .increments = &increments},
                             counted_iterator{.position = first.end(), .increments = &increments});
        storage.emplace_back(counted_iterator{.position = second.begin(), .increments = &increments},
                             counted_iterator{.position = second.end(), .increments = &increments});
        source.refresh();
        CHECK_FALSE(source.borrow_window().has_value());
        CHECK(increments == 0);

        const std::array expected{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}, std::byte{5}};
        source.write(expected);
        CHECK(increments == expected.size());
        CHECK(source.position().offset() == expected.size());
        CHECK(bytes_of(first) == bytes_of(std::span(expected).first(3)));
        CHECK(bytes_of(second) == bytes_of(std::span(expected).subspan(3)));

        const std::array extra{std::byte{6}};
        CHECK(source.write(extra) == 0);
        CHECK(increments == expected.size());
        CHECK(source.position().offset() == expected.size());
    }

    TEST_CASE("ordinary encoder capacity failure can retry from its saved position") {
        std::array<std::byte, 2>          first{};
        std::array<std::byte, 16>         second{};
        std::vector<std::span<std::byte>> storage;
        auto                              output = ct::make_output_buffer(storage);
        storage.emplace_back(first);
        output.refresh();
        const auto checkpoint = output.position();

        auto       encoder      = ct::make_encoder(output);
        const auto value        = std::numeric_limits<std::uint64_t>::max();
        const auto short_result = encoder(value);
        REQUIRE_FALSE(short_result.has_value());
        CHECK(short_result.error() == ct::status_code::incomplete);
        CHECK(output.size() == first.size());

        output.restore(checkpoint);
        storage.emplace_back(second);
        output.refresh();
        REQUIRE(encoder(value));
        output.commit();

        auto          decoder = ct::make_decoder(output);
        std::uint64_t decoded{};
        REQUIRE(decoder(decoded));
        CHECK(decoded == value);
    }

    TEST_CASE("a resumable operation keeps what an ordinary encoder wrote before it") {
        std::array<std::byte, 6>          first{};
        std::array<std::byte, 16>         second{};
        std::vector<std::span<std::byte>> storage;
        auto                              output = ct::make_output_buffer(storage);
        storage.emplace_back(first);
        output.refresh();

        // "abc" takes 4 of the 6 bytes. Nobody commits them
        auto ordinary = ct::make_encoder(output);
        auto written  = ordinary(std::string_view{"abc"});
        REQUIRE(written);

        // The number needs 9 bytes and 2 are left, so the operation waits and
        // starts the number over when there is room
        auto encoder   = ct::make_resumable_encoder(output);
        auto operation = encoder(std::uint64_t{0x0102030405060708});
        REQUIRE_FALSE(operation.done());

        storage.emplace_back(second);
        operation.resume();
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == 9);

        const std::vector<std::byte> expected{std::byte{0x63}, std::byte{'a'}, std::byte{'b'}, std::byte{'c'}, std::byte{0x1b},
                                              std::byte{1},    std::byte{2},   std::byte{3},   std::byte{4},   std::byte{5},
                                              std::byte{6},    std::byte{7},   std::byte{8}};
        CHECK(bytes_of(output) == expected);
    }

} // TEST_SUITE
