#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <deque>
#include <iterator>
#include <limits>
#include <list>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace cbor::tags;

namespace {

using validation_chunks = std::list<std::span<const std::byte>>;

template <typename Storage>
void check_validation_error(Storage &storage, status_code expected_status, std::size_t expected_offset, std::string_view expected_tail,
                            validation_options options = {}) {
    auto source    = make_input_source(storage);
    auto operation = make_resumable_validator(source, 1, options);

    REQUIRE(operation.done());
    REQUIRE_FALSE(operation.result());
    CHECK(operation.result().error() == expected_status);
    CHECK(source.committed_position().offset() == expected_offset);
    CHECK(to_hex(operation.remaining_input()) == expected_tail);
}

template <typename Bytes, typename Storage> void check_noncontiguous_validation() {
    const auto wire = to_bytes("878200019f0203ffa10102bf0304ffd864c0055f4200014102ff7f62c3a963e282acffff1c");
    Bytes      bytes(wire.begin(), wire.end());
    using chunk = std::ranges::subrange<typename Bytes::const_iterator>;
    static_assert(std::ranges::borrowed_range<chunk>);
    static_assert(!std::ranges::contiguous_range<chunk>);

    const auto first = std::next(bytes.cbegin(), 7);
    const auto last  = std::next(bytes.cbegin(), 33);
    Storage    storage;
    auto       source    = make_input_source(storage);
    auto       operation = make_resumable_validator(source);

    // Admit multiple borrowed chunks together, including empty descriptors and
    // a UTF-8 chunk boundary. The reader must cross them in the same resume.
    const std::array initial{chunk{bytes.cbegin(), first}, chunk{first, first}, chunk{first, last}};
    storage.insert(storage.end(), initial.begin(), initial.end());
    operation.resume();
    REQUIRE_FALSE(operation.done());
    CHECK(source.committed_position().offset() == 33U);
    CHECK(to_hex(operation.remaining_input()).empty());

    const std::array final{chunk{last, last}, chunk{last, bytes.cend()}};
    storage.insert(storage.end(), final.begin(), final.end());
    operation.resume();
    REQUIRE(operation.done());
    REQUIRE(operation.result());
    CHECK(*operation.result() == 35U);
    CHECK(source.committed_position().offset() == 35U);
    CHECK(to_hex(operation.remaining_input()) == "ff1c");
}

// The source concept doesn't ask for a noexcept commit(), so this one may throw
class throwing_commit_source {
    using source_type = input_source<validation_chunks>;
    source_type source_;

  public:
    using iterator      = source_type::iterator;
    using position_type = iterator;

    explicit throwing_commit_source(validation_chunks &chunks) : source_(chunks) {}
    auto begin() const { return source_.begin(); }
    auto end() const { return source_.end(); }
    auto size() const { return source_.size(); }
    auto remaining_size(const iterator &from) const { return source_.remaining_size(from); }
    auto committed_position() const noexcept { return source_.committed_position(); }
    auto remaining(const iterator &from) const { return source_.remaining(from); }
    void refresh() { source_.refresh(); }
    void acquire() { source_.acquire(); }
    void release() noexcept { source_.release(); }
    auto borrow_window(iterator &from) const { return source_.borrow_window(from); }
    void consume_window(iterator &from, std::size_t count) const { source_.consume_window(from, count); }

    void commit(const iterator &position) {
        if (commits++ == failing_commit)
            throw std::runtime_error("commit failed");
        source_.commit(position);
    }

    std::size_t commits{};
    std::size_t failing_commit{std::numeric_limits<std::size_t>::max()};
};

static_assert(ResumableInputSource<throwing_commit_source>);

struct validation_run {
    std::size_t cut;
    std::size_t count;
    std::size_t failing_commit;
};

// Validates bytes that arrive in two parts and returns how many commits that
// took. failing_commit picks the commit() call that throws.
std::size_t check_validation_with_failing_commit(std::span<const std::byte> bytes, validation_run run) {
    const auto [cut, count, failing_commit] = run;
    validation_chunks      chunks;
    throwing_commit_source source(chunks);
    source.failing_commit = failing_commit;

    chunks.emplace_back(bytes.first(cut));
    auto operation = make_resumable_validator(source, count);
    if (!operation.done()) {
        chunks.emplace_back(bytes.subspan(cut));
        operation.resume();
    }

    REQUIRE(operation.done());
    if (failing_commit < source.commits) {
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == status_code::error);
        // Nothing gets published after the commit that threw
        CHECK(source.commits == failing_commit + 1);
    } else {
        CHECK(operation.result());
    }

    // A finished operation stays finished
    CHECK(operation.resume() == resume_state::done);
    return source.commits;
}

} // namespace

TEST_SUITE("cbor_wire/resumable") {

    TEST_CASE("validation commits complete tokens and partial utf8 payloads at every split") {
        const auto bytes = to_bytes("8c0018181901001a000100001b0102030405060708f93c00fa3f800000fb3ff0000000000000f820d9010080"
                                    "6a61c3a9e282acf09f988043000102ff1c");
        const std::span<const std::byte> input{bytes};

        // Scalar/header tokens commit atomically; definite payload bytes commit
        // as they arrive, even within a multibyte UTF-8 code point.
        constexpr std::array boundaries{0U,  1U,  2U,  4U,  7U,  12U, 21U, 24U, 29U, 38U, 40U, 43U, 44U, 45U,
                                        46U, 47U, 48U, 49U, 50U, 51U, 52U, 53U, 54U, 55U, 56U, 57U, 58U, 59U};

        for (std::size_t cut = 0; cut < boundaries.back(); ++cut) {
            CAPTURE(cut);
            std::size_t committed{};
            for (const auto boundary : boundaries) {
                if (boundary <= cut)
                    committed = boundary;
            }

            validation_chunks storage;
            auto              source    = make_input_source(storage);
            auto              operation = make_resumable_validator(source);
            storage.emplace_back(input.first(cut));
            operation.resume();
            REQUIRE_FALSE(operation.done());
            CHECK(source.committed_position().offset() == committed);
            CHECK(to_hex(operation.remaining_input()) == to_hex(input.subspan(committed, cut - committed)));

            storage.emplace_back(input.subspan(cut));

            operation.resume();
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == 59U);
            CHECK(source.committed_position().offset() == 59U);
            CHECK(to_hex(operation.remaining_input()) == "ff1c");

            // Cancelling doesn't consume a partial token or discard bytes
            // already committed from a payload.
            validation_chunks truncated_storage;
            auto              truncated_source = make_input_source(truncated_storage);
            auto              truncated        = make_resumable_validator(truncated_source);
            truncated_storage.emplace_back(input.first(cut));
            truncated.resume();
            REQUIRE_FALSE(truncated.done());
            truncated.cancel();
            REQUIRE(truncated.done());
            REQUIRE_FALSE(truncated.result());
            CHECK(truncated.result().error() == status_code::cancelled);
            CHECK(truncated_source.committed_position().offset() == committed);
            CHECK(to_hex(truncated.remaining_input()) == to_hex(input.subspan(committed, cut - committed)));
        }
    }

    TEST_CASE("validation distinguishes malformed tokens from consumed structural errors") {
        struct failure {
            std::string_view suffix;
            status_code      status;
            std::size_t      committed;
        };

        // Each second array element follows a complete nine-byte integer.
        // Long tails keep the offending token inside a contiguous input window.
        constexpr std::array cases{
            failure{.suffix = "1c", .status = status_code::invalid_additional_info, .committed = 10},
            failure{.suffix = "fc", .status = status_code::invalid_additional_info, .committed = 10},
            failure{.suffix = "f800", .status = status_code::malformed_structure, .committed = 10},
            failure{.suffix = "f81f", .status = status_code::malformed_structure, .committed = 10},
            failure{.suffix = "ff", .status = status_code::malformed_structure, .committed = 11},
            failure{.suffix = "81ff", .status = status_code::malformed_structure, .committed = 12},
            failure{.suffix = "a1ff", .status = status_code::malformed_structure, .committed = 12},
            failure{.suffix = "a101ff", .status = status_code::malformed_structure, .committed = 13},
            failure{.suffix = "bf01ff", .status = status_code::malformed_structure, .committed = 13},
            failure{.suffix = "c0ff", .status = status_code::malformed_structure, .committed = 12},
            failure{.suffix = "5f6161ff", .status = status_code::malformed_structure, .committed = 12},
            failure{.suffix = "7f7fff", .status = status_code::malformed_structure, .committed = 12},
            failure{.suffix = "7ff800ff", .status = status_code::malformed_structure, .committed = 11},
            failure{.suffix = "7f61c361a9ff", .status = status_code::invalid_utf8_sequence, .committed = 13},
        };

        for (const auto &test : cases) {
            CAPTURE(test.suffix);
            const auto bytes = to_bytes(std::string{"821b0102030405060708"} + std::string{test.suffix} + "000102030405060708090a");
            const std::span<const std::byte> input{bytes};
            const auto                       tail = to_hex(input.subspan(test.committed));

            // All chunks are admitted before construction. Partitioning at
            // every byte exercises both complete-window and crossing tokens.
            for (std::size_t cut = 0; cut <= input.size(); ++cut) {
                CAPTURE(cut);
                validation_chunks storage{input.first(cut), input.subspan(cut)};
                check_validation_error(storage, test.status, test.committed, tail);
            }
        }
    }

    TEST_CASE("validation preserves scalar siblings before errors and tracks mixed map phases") {
        struct failure {
            std::string_view wire;
            status_code      status;
            std::size_t      committed;
        };
        constexpr std::array failures{
            failure{.wire = "850001021c", .status = status_code::invalid_additional_info, .committed = 4},
            failure{.wire = "85000102f800", .status = status_code::malformed_structure, .committed = 4},
            failure{.wire = "85000102ff", .status = status_code::malformed_structure, .committed = 5},
            failure{.wire = "bf000101820203020304ff", .status = status_code::malformed_structure, .committed = 11},
            failure{.wire = "a4000101820203020304ff", .status = status_code::malformed_structure, .committed = 11},
            failure{.wire = "bf0001018202030203041c", .status = status_code::invalid_additional_info, .committed = 10},
            failure{.wire = "a40001018202030203041c", .status = status_code::invalid_additional_info, .committed = 10},
            failure{.wire = "bf000101820203020304c0ff", .status = status_code::malformed_structure, .committed = 12},
        };

        // Earlier scalar siblings remain committed even when the same batch
        // rejects a token. A break after a scalar key cannot close a map.
        for (const auto &test : failures) {
            CAPTURE(test.wire);
            const auto                       bytes = to_bytes(std::string{test.wire} + "000102030405060708090a");
            const std::span<const std::byte> input{bytes};
            for (std::size_t cut = 0; cut <= input.size(); ++cut) {
                CAPTURE(cut);
                validation_chunks storage{input.first(cut), input.subspan(cut)};
                check_validation_error(storage, test.status, test.committed, to_hex(input.subspan(test.committed)));
            }
        }

        // Structured keys and values interrupt scalar runs on both map phases.
        // The following break belongs to the caller after a complete map.
        for (const auto wire : {"a4000182020302c003048005", "bf000182020302c003048005ff"}) {
            CAPTURE(wire);
            const auto                       bytes = to_bytes(std::string{wire} + "ff1c00010203040506070809");
            const auto                       end   = std::string_view{wire}.size() / 2;
            const std::span<const std::byte> input{bytes};
            for (std::size_t cut = 0; cut <= end; ++cut) {
                CAPTURE(cut);
                validation_chunks storage{input.first(cut), input.subspan(cut)};
                auto              source    = make_input_source(storage);
                auto              operation = make_resumable_validator(source);

                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(*operation.result() == end);
                CHECK(source.committed_position().offset() == end);
                CHECK(to_hex(operation.remaining_input()) == "ff1c00010203040506070809");
            }
        }
    }

    TEST_CASE("validation consumes invalid utf8 through the declared payload before failing") {
        const auto                       bytes = to_bytes("821b01020304050607086bc080616263646566676869ff1c00010203040506070809");
        const std::span<const std::byte> input{bytes};

        for (std::size_t cut = 11; cut < 22; ++cut) {
            CAPTURE(cut);
            validation_chunks storage;
            auto              source    = make_input_source(storage);
            auto              operation = make_resumable_validator(source);
            storage.emplace_back(input.first(cut));
            operation.resume();

            REQUIRE_FALSE(operation.done());
            CHECK(source.committed_position().offset() == cut);
            CHECK(to_hex(operation.remaining_input()).empty());

            storage.emplace_back(input.subspan(cut));

            operation.resume();
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::invalid_utf8_sequence);
            CHECK(source.committed_position().offset() == 22U);
            CHECK(to_hex(operation.remaining_input()) == "ff1c00010203040506070809");
        }

        // A missing continuation byte isn't an error while the declared payload
        // is short, the validator waits. The same bytes are invalid UTF-8 at a complete payload end.
        const auto        incomplete = to_bytes("821b010203040506070863e282");
        validation_chunks incomplete_storage{std::span<const std::byte>{incomplete}};
        auto              incomplete_source = make_input_source(incomplete_storage);
        auto              waiting           = make_resumable_validator(incomplete_source);
        REQUIRE_FALSE(waiting.done());
        CHECK(incomplete_source.committed_position().offset() == 13U);
        CHECK(to_hex(waiting.remaining_input()).empty());

        const auto        invalid = to_bytes("821b010203040506070862e282ff1c00010203040506070809");
        validation_chunks invalid_storage{std::span<const std::byte>{invalid}};
        check_validation_error(invalid_storage, status_code::invalid_utf8_sequence, 13, "ff1c00010203040506070809");
    }

    TEST_CASE("validation depth errors commit the rejected container or tag header") {
        for (const auto suffix : {"d864c000", "d8648100", "d864a000", "d8646000"}) {
            CAPTURE(suffix);
            const auto                       bytes = to_bytes(std::string{"821b0102030405060708"} + suffix + "010203040506070809");
            const std::span<const std::byte> input{bytes};
            validation_chunks                storage{input};
            check_validation_error(storage, status_code::size_limit_exceeded, 13, to_hex(input.subspan(13)), {.max_depth = 2});
        }

        // Scalars at the limit need no further nesting level.
        const auto        bytes = to_bytes("821b0102030405060708d86400ff1c00010203040506070809");
        validation_chunks storage{std::span<const std::byte>{bytes}};
        auto              source    = make_input_source(storage);
        auto              operation = make_resumable_validator(source, 1, {.max_depth = 2});
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == 13U);
        CHECK(source.committed_position().offset() == 13U);
        CHECK(to_hex(operation.remaining_input()) == "ff1c00010203040506070809");
    }

    TEST_CASE("validation publishes completed tokens and payloads when nested frame allocation fails") {
        struct fixture {
            std::string_view wire;
            std::size_t      initial;
            std::size_t      failed_offset;
            std::size_t      complete_offset;
            std::string_view error_tail;
            std::string_view resumed_tail;
        };
        constexpr std::array cases{
            fixture{.wire            = "840001810002ff1c00010203040506070809",
                    .initial         = 1,
                    .failed_offset   = 4,
                    .complete_offset = 6,
                    .error_tail      = "0002ff1c00010203040506070809",
                    .resumed_tail    = "02ff1c00010203040506070809"},
            fixture{.wire            = "82636162638100ff1c00010203040506070809",
                    .initial         = 2,
                    .failed_offset   = 6,
                    .complete_offset = 7,
                    .error_tail      = "00ff1c00010203040506070809",
                    .resumed_tail    = "ff1c00010203040506070809"},
            fixture{.wire            = "a20001810002ff1c00010203040506070809",
                    .initial         = 1,
                    .failed_offset   = 4,
                    .complete_offset = 6,
                    .error_tail      = "0002ff1c00010203040506070809",
                    .resumed_tail    = "02ff1c00010203040506070809"},
            fixture{.wire            = "a300010203048100ff1c00010203040506070809",
                    .initial         = 1,
                    .failed_offset   = 7,
                    .complete_offset = 8,
                    .error_tail      = "00ff1c00010203040506070809",
                    .resumed_tail    = "ff1c00010203040506070809"},
        };

        for (const auto &test : cases) {
            CAPTURE(test.wire);
            const auto                       bytes = to_bytes(test.wire);
            const std::span<const std::byte> input{bytes};
            validation_chunks                storage;
            auto                             source = make_input_source(storage);

            {
                auto operation = make_resumable_validator(source);
                storage.emplace_back(input.first(test.initial));
                operation.resume();
                REQUIRE_FALSE(operation.done());
                CHECK(source.committed_position().offset() == test.initial);

                // Admit descriptors before injection. Suspend inside the token
                // or payload reader so its frame already exists. A scalar or
                // payload and the following array header must survive failure
                // to allocate that array's nested sequence frame.
                storage.emplace_back(input.subspan(test.initial));
                source.refresh();
                {
                    cbor::tags::test::detail::allocation_failure_guard guard;
                    operation.resume();
                }

                REQUIRE(operation.done());
                if constexpr (cbor::tags::test::detail::allocation_failure_guard_enabled) {
                    REQUIRE_FALSE(operation.result());
                    CHECK(operation.result().error() == status_code::out_of_memory);
                    CHECK(source.committed_position().offset() == test.failed_offset);
                    CHECK(to_hex(operation.remaining_input()) == test.error_tail);
                } else {
                    MESSAGE("Allocation failure injection is unavailable; checking normal completion only.");
                    REQUIRE(operation.result());
                    CHECK(*operation.result() == test.complete_offset);
                    CHECK(source.committed_position().offset() == test.complete_offset);
                    CHECK(to_hex(operation.remaining_input()) == "ff1c00010203040506070809");
                }
            }

            // After the failed operation releases the source, a new request
            // starts at its published tail without replaying consumed bytes.
            if constexpr (cbor::tags::test::detail::allocation_failure_guard_enabled) {
                auto tail = make_resumable_validator(source);
                REQUIRE(tail.done());
                REQUIRE(tail.result());
                CHECK(*tail.result() == 1U);
                CHECK(source.committed_position().offset() == test.failed_offset + 1);
                CHECK(to_hex(tail.remaining_input()) == test.resumed_tail);
            }
        }
    }

    TEST_CASE("validation completes available string payloads without allocating suspended state") {
        struct fixture {
            std::string_view wire;
            status_code      status;
            std::size_t      committed;
        };
        constexpr std::array cases{
            fixture{.wire = "850062c3a96042000140", .status = status_code::success, .committed = 10},
            fixture{.wire = "830062c3a962e282", .status = status_code::invalid_utf8_sequence, .committed = 8},
            fixture{.wire = "830062c3a964c0806162", .status = status_code::invalid_utf8_sequence, .committed = 10},
        };

        for (const auto &test : cases) {
            CAPTURE(test.wire);
            const auto                       bytes = to_bytes(std::string{test.wire} + "ff1c00010203040506070809");
            const std::span<const std::byte> input{bytes};
            validation_chunks                storage;
            auto                             source    = make_input_source(storage);
            auto                             operation = make_resumable_validator(source);
            storage.emplace_back(input.first(1));
            operation.resume();
            REQUIRE_FALSE(operation.done());
            CHECK(source.committed_position().offset() == 1U);

            // Suspend on the first scalar before denying allocations. All
            // following payloads fit inside the admitted contiguous window.
            storage.emplace_back(input.subspan(1));
            source.refresh();
            {
                cbor::tags::test::detail::allocation_failure_guard guard;
                operation.resume();
            }

            REQUIRE(operation.done());
            if (test.status == status_code::success) {
                REQUIRE(operation.result());
                CHECK(*operation.result() == test.committed);
            } else {
                REQUIRE_FALSE(operation.result());
                CHECK(operation.result().error() == test.status);
            }
            CHECK(source.committed_position().offset() == test.committed);
            CHECK(to_hex(operation.remaining_input()) == "ff1c00010203040506070809");
        }
    }

    TEST_CASE("validation item counts stop at committed roots and permit a zero count") {
        const auto                       bytes = to_bytes("1b01020304050607081818ff1c00010203040506070809");
        const std::span<const std::byte> input{bytes};
        validation_chunks                storage{input};
        auto                             source = make_input_source(storage);

        {
            auto operation = make_resumable_validator(source, 0);
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == 0U);
            CHECK(source.committed_position().offset() == 0U);
            CHECK(to_hex(operation.remaining_input()) == to_hex(input));
        }
        {
            auto operation = make_resumable_validator(source, 2);
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == 11U);
            CHECK(source.committed_position().offset() == 11U);
            CHECK(to_hex(operation.remaining_input()) == "ff1c00010203040506070809");
        }
        {
            // A later operation starts at the committed root boundary and
            // consumes the structural break before returning its error.
            auto operation = make_resumable_validator(source);
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::malformed_structure);
            CHECK(source.committed_position().offset() == 12U);
            CHECK(to_hex(operation.remaining_input()) == "1c00010203040506070809");
        }
    }

    TEST_CASE("validation scalar root batches stop at the requested count") {
        const auto                       bytes = to_bytes("000102030405060708090a0bff1c00010203040506070809");
        const std::span<const std::byte> input{bytes};

        for (std::size_t count = 1; count <= 12; ++count) {
            CAPTURE(count);
            validation_chunks storage{input};
            auto              source    = make_input_source(storage);
            auto              operation = make_resumable_validator(source, count);

            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == count);
            CHECK(source.committed_position().offset() == count);
            CHECK(to_hex(operation.remaining_input()) == to_hex(input.subspan(count)));
        }

        // A nine-byte scalar can end exactly at the batch window boundary.
        // The batch commits it and waits for the next item.
        const auto        scalar = to_bytes("1b0102030405060708");
        validation_chunks storage;
        auto              source    = make_input_source(storage);
        auto              operation = make_resumable_validator(source, 2);
        storage.emplace_back(scalar);
        operation.resume();
        REQUIRE_FALSE(operation.done());
        CHECK(source.committed_position().offset() == scalar.size());
        CHECK(to_hex(operation.remaining_input()).empty());

        const auto next = to_bytes("00");
        storage.emplace_back(next);
        operation.resume();
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == scalar.size() + 1);
        CHECK(source.committed_position().offset() == scalar.size() + 1);
        CHECK(to_hex(operation.remaining_input()).empty());
    }

    TEST_CASE("validation publishes completed roots while waiting for the next token") {
        const auto                       bytes = to_bytes("1b01020304050607081818f8209f0001ff");
        const std::span<const std::byte> input{bytes};
        validation_chunks                storage;
        auto                             source    = make_input_source(storage);
        auto                             operation = make_resumable_validator(source, 5);

        storage.emplace_back(input.first(10));

        operation.resume();
        REQUIRE_FALSE(operation.done());
        CHECK(source.committed_position().offset() == 9U);
        CHECK(to_hex(operation.remaining_input()) == "18");

        const std::array chunks{input.subspan(10, 2), input.subspan(12, 0), input.subspan(12)};
        storage.insert(storage.end(), chunks.begin(), chunks.end());
        operation.resume();
        REQUIRE_FALSE(operation.done());
        CHECK(source.committed_position().offset() == 17U);
        CHECK(to_hex(operation.remaining_input()).empty());

        SUBCASE("truncated next token stays unread") {
            const auto truncated = to_bytes("1a0001");
            storage.emplace_back(truncated);
            operation.resume();
            REQUIRE_FALSE(operation.done());
            CHECK(source.committed_position().offset() == 17U);
            CHECK(to_hex(operation.remaining_input()) == "1a0001");

            operation.cancel();
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::cancelled);
            CHECK(source.committed_position().offset() == 17U);
            CHECK(to_hex(operation.remaining_input()) == "1a0001");
        }
        SUBCASE("the fifth root completes the request") {
            const auto last = to_bytes("f6");
            storage.emplace_back(last);
            operation.resume();
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == 18U);
            CHECK(source.committed_position().offset() == 18U);
        }
    }

    TEST_CASE("validation crosses preadmitted contiguous chunks and dynamic descriptor storage") {
        const auto                       bytes = to_bytes("878200019f0203ffa10102bf0304ffd864c0055f4200014102ff7f62c3a963e282acffff1c");
        const std::span<const std::byte> input{bytes};

        for (std::size_t cut = 0; cut <= 35; ++cut) {
            CAPTURE(cut);
            std::deque<std::span<const std::byte>> storage{input.first(cut), input.subspan(cut, 0), input.subspan(cut)};
            auto                                   source    = make_input_source(storage);
            auto                                   operation = make_resumable_validator(source);

            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == 35U);
            CHECK(source.committed_position().offset() == 35U);
            CHECK(to_hex(operation.remaining_input()) == "ff1c");
        }
    }

    TEST_CASE("validation ends with an error when a source commit throws") {
        constexpr auto never   = std::numeric_limits<std::size_t>::max();
        const auto     scalars = to_bytes("000102030405060708090a0b");
        const auto     nested  = to_bytes("878200019f0203ffa10102bf0304ffd864c0055f4200014102ff7f62c3a963e282acff");

        struct validation_case {
            std::span<const std::byte> bytes;
            std::size_t                count;
        };
        const validation_case cases[]{{.bytes = scalars, .count = 1}, {.bytes = scalars, .count = 12}, {.bytes = nested, .count = 1}};

        for (const auto &[bytes, count] : cases) {
            for (std::size_t cut = 0; cut <= bytes.size(); ++cut) {
                CAPTURE(bytes.size());
                CAPTURE(count);
                CAPTURE(cut);
                const auto commits = check_validation_with_failing_commit(bytes, {.cut = cut, .count = count, .failing_commit = never});
                REQUIRE(commits > 0);

                // Every commit of the clean run gets its turn to throw
                for (std::size_t failing_commit = 0; failing_commit != commits; ++failing_commit) {
                    CAPTURE(failing_commit);
                    check_validation_with_failing_commit(bytes, {.cut = cut, .count = count, .failing_commit = failing_commit});
                }
            }
        }
    }

    TEST_CASE("validation falls through to borrowed noncontiguous chunks") {
        using list_chunk  = std::ranges::subrange<std::list<std::byte>::const_iterator>;
        using deque_chunk = std::ranges::subrange<std::deque<std::byte>::const_iterator>;
        check_noncontiguous_validation<std::list<std::byte>, std::list<list_chunk>>();
        check_noncontiguous_validation<std::deque<std::byte>, std::deque<deque_chunk>>();
    }
}
