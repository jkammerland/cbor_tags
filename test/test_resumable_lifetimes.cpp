#include "require_optional.h"
#include "test_util.h"

#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <coroutine>
#include <cstddef>
#include <exception>
#include <functional>
#include <iterator>
#include <list>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace cbor::tags;

namespace {

using input_chunks     = std::list<std::span<const std::byte>>;
using output_chunks    = std::list<std::span<std::byte>>;
using operation_result = expected<std::size_t, status_code>;

// Own the consumer frame independently from the operation being awaited.
class raw_consumer {
  public:
    struct promise_type {
        std::exception_ptr failure;

        raw_consumer        get_return_object() { return raw_consumer{std::coroutine_handle<promise_type>::from_promise(*this)}; }
        std::suspend_never  initial_suspend() noexcept { return {}; }
        std::suspend_always final_suspend() noexcept { return {}; }
        void                return_void() noexcept {}
        void                unhandled_exception() noexcept { failure = std::current_exception(); }
    };

    explicit raw_consumer(std::coroutine_handle<promise_type> handle) : handle_(handle) {}
    raw_consumer(const raw_consumer &)            = delete;
    raw_consumer &operator=(const raw_consumer &) = delete;
    raw_consumer(raw_consumer &&other) noexcept : handle_(std::exchange(other.handle_, {})) {}
    ~raw_consumer() {
        if (handle_) {
            handle_.destroy();
        }
    }

    bool done() const { return handle_.done(); }
    void rethrow() const {
        if (handle_.promise().failure) {
            std::rethrow_exception(handle_.promise().failure);
        }
    }

  private:
    std::coroutine_handle<promise_type> handle_;
};

template <typename Operation, typename Callback>
raw_consumer await_result(Operation &operation, std::optional<operation_result> &result, Callback callback) {
    result.emplace(co_await operation);
    callback();
}

template <typename Generator>
raw_consumer collect_values(Generator &generator, std::vector<int> &values, std::size_t &consumed, std::optional<status_code> &failure) {
    for (;;) {
        const auto result = co_await generator.next();
        if (!result) {
            failure = result.error();
            co_return;
        }

        consumed += *result;
        values.push_back(generator.value());
    }
}

struct hook_lifetime {
    std::string value;
    int        *frames_destroyed{};
};

// Copyable source positions need not have nonthrowing assignment. Arm the
// assignment failure only after ordinary decoding has reached its retry point.
class throwing_position_input {
  public:
    struct position_type {
        using value_type        = std::byte;
        using difference_type   = std::ptrdiff_t;
        using iterator_category = std::bidirectional_iterator_tag;
        using iterator_concept  = std::bidirectional_iterator_tag;

        const std::vector<std::byte> *bytes{};
        const bool                   *throw_assignment{};
        std::size_t                   absolute{};

        position_type() = default;
        position_type(const throwing_position_input &input, std::size_t offset)
            : bytes(&input.storage_), throw_assignment(&input.throw_assignment), absolute(offset) {}
        position_type(const position_type &) = default;
        position_type &operator=(const position_type &other) {
            if (other.throw_assignment && *other.throw_assignment)
                throw std::runtime_error("position assignment is armed");
            if (this == &other)
                return *this;

            bytes            = other.bytes;
            throw_assignment = other.throw_assignment;
            absolute         = other.absolute;
            return *this;
        }

        const std::byte &operator*() const { return (*bytes)[absolute]; }
        position_type   &operator++() {
            ++absolute;
            return *this;
        }
        position_type operator++(int) {
            auto previous = *this;
            ++*this;
            return previous;
        }
        position_type &operator--() {
            --absolute;
            return *this;
        }
        position_type operator--(int) {
            auto previous = *this;
            --*this;
            return previous;
        }
        std::size_t offset() const { return absolute; }
        friend bool operator==(const position_type &, const position_type &) = default;
    };

    explicit throwing_position_input(std::vector<std::byte> &storage) : storage_(storage) {}

    position_type begin() const { return {*this, 0}; }
    position_type end() const { return {*this, storage_.size()}; }
    position_type committed_position() const noexcept { return {*this, committed_}; }
    void          commit(position_type position) { committed_ = position.offset(); }
    auto          remaining(position_type position) const { return std::ranges::subrange(position, end()); }
    void          refresh() {}

    void acquire() {
        if (acquired)
            throw std::logic_error("source already has an active operation");
        acquired = true;
    }
    void release() noexcept {
        acquired = false;
        ++releases;
    }

    unsigned releases{};

    bool throw_assignment{};
    bool acquired{};

  private:
    std::vector<std::byte> &storage_;
    std::size_t             committed_{};
};

static_assert(ResumableInputSource<throwing_position_input>);

// Retrieving a committed position is nonthrowing. Reading its offset can fail.
struct throwing_offset_output : output_buffer<output_chunks> {
    using base = output_buffer<output_chunks>;
    using base::base;

    struct position_type {
        base::position_type cursor;
        std::exception_ptr  failure;

        std::size_t offset() const {
            if (failure)
                std::rethrow_exception(failure);
            return cursor.offset();
        }
    };

    // Instrument the committed cursor and count releases through the derived protocol.
    // NOLINTBEGIN(bugprone-derived-method-shadowing-base-method)
    position_type position() const { return {.cursor = base::position(), .failure = {}}; }
    position_type committed_position() const noexcept { return {.cursor = base::committed_position(), .failure = failure}; }
    void          restore(const position_type &position) noexcept { base::restore(position.cursor); }
    void          release() noexcept {
        base::release();
        ++releases;
    }
    // NOLINTEND(bugprone-derived-method-shadowing-base-method)

    std::exception_ptr failure;
    unsigned           releases{};
};

static_assert(ResumableOutputBuffer<throwing_offset_output>);

template <typename Context> resumable<status_code> resumable_decode(Context &context, hook_lifetime &value) {
    struct frame_guard {
        int *destroyed;
        ~frame_guard() { ++*destroyed; }
    } guard{value.frames_destroyed};

    co_return co_await context(value.value);
}

} // namespace

TEST_SUITE("roundtrip/resumable_lifetimes") {
#if CBOR_TAGS_HAS_MEMORY_RESOURCE
    TEST_CASE("an inline waiter can release the arena before creating another task") {
        std::byte                                          buffer[8192];
        std::optional<std::pmr::monotonic_buffer_resource> arena{std::in_place, buffer, sizeof(buffer), std::pmr::null_memory_resource()};
        std::vector<std::byte>                             input;
        auto                                               decoder = make_resumable_decoder(input);
        int                                                value{};
        auto                                               current = std::optional{decoder.start_with_resource(*arena, value)};
        REQUIRE_FALSE(current->done());

        std::optional<operation_result>       result;
        std::optional<resumable<status_code>> task;
        auto                                  waiter = await_result(*current, result, [&] {
            current.reset();

            // Replace the retired arena with one that rejects every allocation.
            arena.emplace(std::pmr::null_memory_resource());
            task.emplace([]() -> resumable<status_code> { co_return status_code::success; }());
        });

        const int sent = 37;
        REQUIRE(make_encoder(input)(sent));
        CHECK(current->resume() == resume_state::done);
        REQUIRE(waiter.done());
        waiter.rethrow();
        const auto &outcome = require_optional(result);
        CHECK(outcome);
        CHECK(value == sent);
        CHECK_FALSE(current);
        CHECK(task.has_value());
    }
#endif

    TEST_CASE("assignment cancels the displaced operation while the waiter can transfer or destroy its replacement") {
        std::vector<std::byte>          first, second;
        throwing_position_input         original{first}, replacement{second};
        int                             old_value{}, new_value{};
        auto                            current = std::optional{make_resumable_decoder(original)(old_value)};
        decltype(current)               retained;
        std::optional<operation_result> result;
        unsigned                        notifications{};
        bool                            transfer{};
        SUBCASE("retain replacement") { transfer = true; }
        SUBCASE("destroy replacement") {}

        auto waiter = await_result(*current, result, [&] {
            ++notifications;
            if (transfer)
                retained.emplace(std::move(*current));
            current.reset();
        });

        // Self-assignment leaves both the work and its waiter pending.
        auto &alias = *current;
        *current    = std::move(alias);
        CHECK_FALSE(waiter.done());
        CHECK(original.releases == 0);

        *current = make_resumable_decoder(replacement)(new_value);
        REQUIRE(waiter.done());
        REQUIRE_NOTHROW(waiter.rethrow());
        const auto &outcome = require_optional(result);
        REQUIRE_FALSE(outcome);
        CHECK(outcome.error() == status_code::cancelled);
        CHECK(notifications == 1);
        CHECK_FALSE(current);
        CHECK(original.releases == 1);

        if (transfer) {
            auto &replacement_operation = require_optional(retained);
            CHECK(replacement.releases == 0);
            REQUIRE(make_encoder(second)(42));
            REQUIRE(replacement_operation.resume() == resume_state::done);
            REQUIRE(replacement_operation.result());
            CHECK(new_value == 42);
            retained.reset();
        }
        CHECK(replacement.releases == 1);
    }

    TEST_CASE("named factory retains an awaiting operation through move and inline destruction") {
        const std::string      expected = "factory-owned cursor";
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(expected));
        input_chunks chunks;
        auto         decoder = make_resumable_decoder(chunks);
        std::string  actual;
        auto         original = std::optional{decoder(actual)};
        chunks.emplace_back(std::span<const std::byte>{bytes}.first(2));
        REQUIRE(original->resume() == resume_state::need_input);

        std::optional<operation_result> result;
        decltype(original)              moved;
        auto                            consumer = await_result(*original, result, [&] { moved.reset(); });
        moved.emplace(std::move(*original));
        original.reset();
        chunks.emplace_back(std::span<const std::byte>{bytes}.subspan(2));
        const auto state = moved->resume();

        CHECK(state == resume_state::done);
        CHECK_FALSE(moved);
        REQUIRE(consumer.done());
        CHECK_NOTHROW(consumer.rethrow());
        const auto &outcome = require_optional(result);
        REQUIRE(outcome);
        CHECK(*outcome == bytes.size());
        CHECK(actual == expected);
    }

    TEST_CASE("named factory cancellation completes its waiter and permits a subsequent operation") {
        input_chunks chunks;
        auto         decoder = make_resumable_decoder(chunks);
        {
            std::string                     pending;
            auto                            operation = decoder(pending);
            std::optional<operation_result> result;
            bool                            resumed{};
            auto                            consumer = await_result(operation, result, [&] { resumed = true; });
            operation.cancel();
            CHECK(resumed);
            REQUIRE(consumer.done());
            CHECK_NOTHROW(consumer.rethrow());
            const auto &outcome = require_optional(result);
            REQUIRE_FALSE(outcome);
            CHECK(outcome.error() == status_code::cancelled);
        }

        const int              expected = 65536;
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(expected));
        int  actual{};
        auto operation = decoder(actual);
        chunks.emplace_back(bytes);
        REQUIRE(operation.resume() == resume_state::done);
        REQUIRE(operation.result());
        CHECK(actual == expected);
    }

    TEST_CASE("destroying a pending operation wakes its waiter with cancelled") {
        // The waiter outlives the operation here. It used to wait forever, and
        // destroying it afterwards touched the freed operation state.
        auto check_cancelled = [](const raw_consumer &consumer, const std::optional<operation_result> &result) {
            REQUIRE(consumer.done());
            CHECK_NOTHROW(consumer.rethrow());
            const auto &outcome = require_optional(result);
            REQUIRE_FALSE(outcome);
            CHECK(outcome.error() == status_code::cancelled);
        };

        SUBCASE("decode") {
            input_chunks chunks;
            auto         decoder = make_resumable_decoder(chunks);
            std::string  pending;
            auto         operation = std::optional{decoder(pending)};

            std::optional<operation_result> result;
            auto                            consumer = await_result(*operation, result, [] {});
            REQUIRE_FALSE(consumer.done());
            operation.reset();
            check_cancelled(consumer, result);

            // The source is free for the next operation
            std::vector<std::byte> bytes;
            REQUIRE(make_encoder(bytes)(65536));
            int  actual{};
            auto next = decoder(actual);
            chunks.emplace_back(bytes);
            REQUIRE(next.resume() == resume_state::done);
            REQUIRE(next.result());
            CHECK(actual == 65536);
        }
        SUBCASE("encode") {
            output_chunks     output;
            auto              encoder   = make_resumable_encoder(output);
            const std::string value     = "no room for this";
            auto              operation = std::optional{encoder(value)};

            std::optional<operation_result> result;
            auto                            consumer = await_result(*operation, result, [] {});
            REQUIRE_FALSE(consumer.done());
            operation.reset();
            check_cancelled(consumer, result);
        }
    }

    TEST_CASE("result before an operation finishes throws instead of reporting incomplete") {
        SUBCASE("decode") {
            std::vector<std::byte> input;
            auto                   decoder   = make_resumable_decoder(input);
            int                    value     = 0;
            auto                   operation = decoder(value);
            REQUIRE_FALSE(operation.done());
            CHECK_THROWS_AS(static_cast<void>(operation.result()), std::logic_error);

            input.push_back(std::byte{0x07});
            REQUIRE(operation.resume() == resume_state::done);
            REQUIRE(operation.result());
            CHECK(value == 7);
        }
        SUBCASE("encode") {
            output_chunks output;
            auto          encoder   = make_resumable_encoder(output);
            auto          operation = encoder(std::string{"pending"});
            REQUIRE_FALSE(operation.done());
            CHECK_THROWS_AS(static_cast<void>(operation.result()), std::logic_error);
        }
    }

    TEST_CASE("moved-from operations throw instead of dereferencing nothing") {
        std::vector<std::byte> input;
        auto                   decoder   = make_resumable_decoder(input);
        int                    value     = 0;
        auto                   operation = decoder(value);
        auto                   moved     = std::move(operation);

        // NOLINTBEGIN(bugprone-use-after-move)
        CHECK_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 0);
        CHECK_THROWS_AS(operation.resume(), std::logic_error);
        CHECK_THROWS_AS(static_cast<void>(operation.result()), std::logic_error);
        CHECK_THROWS_AS(static_cast<void>(operation.remaining_input()), std::logic_error);
        CHECK_NOTHROW(operation.cancel()); // nothing to cancel, like a finished one

        std::optional<operation_result> result;
        auto                            consumer = await_result(operation, result, [] {});
        REQUIRE(consumer.done());
        CHECK_THROWS_AS(consumer.rethrow(), std::logic_error);
        CHECK_FALSE(result);
        // NOLINTEND(bugprone-use-after-move)

        // The moved-to operation still owns the decode
        input.push_back(std::byte{0x07});
        REQUIRE(moved.resume() == resume_state::done);
        REQUIRE(moved.result());
        CHECK(value == 7);
    }

    TEST_CASE("input cancellation keeps committed progress without assigning a retired reader position") {
        const int              first_expected  = 7;
        const int              second_expected = 1000;
        std::vector<std::byte> first_bytes;
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(first_bytes)(first_expected));
        REQUIRE(make_encoder(bytes)(first_expected, second_expected));
        std::vector<std::byte>  storage(bytes.begin(), bytes.end() - 1);
        throwing_position_input source(storage);
        auto                    decoder = make_resumable_decoder(source);

        {
            int  first{};
            int  second{};
            auto operation = decoder(first, second);
            REQUIRE_FALSE(operation.done());
            CHECK(first == first_expected);
            const auto committed = operation.committed_bytes();
            REQUIRE(committed == first_bytes.size());
            REQUIRE(source.committed_position().offset() == committed);

            std::size_t                     notifications{};
            std::optional<operation_result> result;
            auto                            consumer = await_result(operation, result, [&] { ++notifications; });
            source.throw_assignment                  = true;

            // Cancellation destroys the reader instead of resetting its position.
            CHECK_NOTHROW(operation.cancel());
            REQUIRE(operation.done());
            REQUIRE(consumer.done());
            CHECK_NOTHROW(consumer.rethrow());
            const auto &outcome = require_optional(result);
            REQUIRE_FALSE(outcome);
            CHECK(outcome.error() == status_code::cancelled);
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::cancelled);
            CHECK(operation.committed_bytes() == committed);
            CHECK(source.committed_position().offset() == committed);
            CHECK(notifications == 1);

            // Completion is terminal, but acquisition lasts until destruction.
            CHECK_NOTHROW(operation.cancel());
            CHECK(operation.resume() == resume_state::done);
            CHECK(notifications == 1);
            CHECK(source.acquired);
            int rejected{};
            CHECK_THROWS_AS((void)decoder(rejected), std::logic_error);
        }

        CHECK_FALSE(source.acquired);
        source.throw_assignment = false;
        storage.push_back(bytes.back());

        // The same factory starts at the retained second integer, not the first.
        int  second{};
        auto next = decoder(second);
        REQUIRE(next.done());
        REQUIRE(next.result());
        CHECK(*next.result() == bytes.size() - first_bytes.size());
        CHECK(second == second_expected);
        CHECK(source.committed_position().offset() == bytes.size());
    }

    TEST_CASE("a throwing output offset completes the operation and wakes its waiter once") {
        std::vector<std::byte> bytes(1);
        output_chunks          chunks;
        throwing_offset_output output(chunks);
        unsigned               notifications{};

        {
            auto operation = make_resumable_encoder(output)(7);
            REQUIRE_FALSE(operation.done());
            std::optional<operation_result> result;
            auto                            waiter = await_result(operation, result, [&] { ++notifications; });

            // Arm only the final byte count, after the operation acquired its starting offset.
            auto expected_status = status_code::error;
            SUBCASE("adapter error") { output.failure = std::make_exception_ptr(std::runtime_error("offset failed")); }
            SUBCASE("allocation failure") {
                output.failure  = std::make_exception_ptr(std::bad_alloc{});
                expected_status = status_code::out_of_memory;
            }
            chunks.emplace_back(bytes);
            REQUIRE(operation.resume() == resume_state::done);
            output.failure = {};

            REQUIRE(waiter.done());
            REQUIRE_NOTHROW(waiter.rethrow());
            const auto &outcome = require_optional(result);
            REQUIRE_FALSE(outcome);
            CHECK(outcome.error() == expected_status);
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == expected_status);
            CHECK(operation.committed_bytes() == bytes.size());

            CHECK_NOTHROW(operation.cancel());
            CHECK(operation.resume() == resume_state::done);
            CHECK(notifications == 1);
            CHECK(output.releases == 0);
        }
        CHECK(output.releases == 1);
    }

    TEST_CASE("ready resumable results do not allocate a coroutine frame") {
        bool        ready{};
        status_code status = status_code::error;
        {
            cbor::tags::test::detail::allocation_failure_guard guard;
            resumable<status_code>                             result{status_code::success};
            auto                                               awaiter = std::move(result).operator co_await();
            ready                                                      = awaiter.await_ready();
            status                                                     = awaiter.await_resume();
        }

        CHECK(ready);
        CHECK(status == status_code::success);
    }

    TEST_CASE("decoder completion resumes a raw coroutine inline") {
        const std::string      expected = "raw consumer";
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(expected));
        input_chunks                    storage;
        auto                            source = make_input_source(storage);
        std::string                     actual;
        auto                            operation = make_resumable_decoder(source)(actual);
        bool                            resumed{};
        std::optional<operation_result> result;
        auto                            consumer = await_result(operation, result, [&] { resumed = true; });

        REQUIRE_FALSE(consumer.done());
        storage.emplace_back(std::span<const std::byte>{bytes}.first(1));
        operation.resume();
        CHECK_FALSE(resumed);
        storage.emplace_back(std::span<const std::byte>{bytes}.subspan(1));
        operation.resume();

        CHECK(resumed);
        REQUIRE(consumer.done());
        CHECK_NOTHROW(consumer.rethrow());
        const auto &outcome = require_optional(result);
        REQUIRE(outcome);
        CHECK(*outcome == bytes.size());
        CHECK(actual == expected);
    }

    TEST_CASE("decoder result consumer can destroy or move the completed operation inline") {
        const std::string      expected = "consumer owns the operation";
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(expected));
        input_chunks          storage;
        auto                  source = make_input_source(storage);
        std::string           actual;
        auto                  operation = std::optional{make_resumable_decoder(source)(actual)};
        decltype(operation)   moved;
        std::function<void()> on_complete;

        SUBCASE("destroy") {
            on_complete = [&] { operation.reset(); };
        }
        SUBCASE("move") {
            on_complete = [&] {
                moved.emplace(std::move(*operation));
                operation.reset();
            };
        }

        std::optional<operation_result> result;
        auto                            consumer = await_result(*operation, result, std::move(on_complete));
        REQUIRE_FALSE(consumer.done());
        storage.emplace_back(bytes);
        operation->resume();

        REQUIRE(consumer.done());
        CHECK_NOTHROW(consumer.rethrow());
        const auto &outcome = require_optional(result);
        REQUIRE(outcome);
        CHECK(*outcome == bytes.size());
        CHECK(actual == expected);
        CHECK_FALSE(operation);
        if (moved) {
            REQUIRE(moved->done());
            REQUIRE(moved->result());
            CHECK(*moved->result() == bytes.size());
        }
    }

    TEST_CASE("encoder result consumer can destroy the completed operation inline") {
        const std::string      expected = "output completes inline";
        std::vector<std::byte> reference;
        REQUIRE(make_encoder(reference)(expected));
        std::vector<std::byte>          bytes(reference.size());
        output_chunks                   storage;
        auto                            sink      = make_output_buffer(storage);
        auto                            operation = std::optional{make_resumable_encoder(sink)(expected)};
        std::optional<operation_result> result;
        auto                            consumer = await_result(*operation, result, [&] { operation.reset(); });

        REQUIRE_FALSE(consumer.done());
        storage.emplace_back(bytes);
        operation->resume();

        REQUIRE(consumer.done());
        CHECK_NOTHROW(consumer.rethrow());
        const auto &outcome = require_optional(result);
        REQUIRE(outcome);
        CHECK(*outcome == bytes.size());
        CHECK_FALSE(operation);
        std::string actual;
        REQUIRE(make_decoder(bytes)(actual));
        CHECK(actual == expected);
    }

    TEST_CASE("destroying a suspended consumer detaches its borrowed continuation") {
        const int              expected = 123456;
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(expected));
        input_chunks                    storage;
        auto                            source = make_input_source(storage);
        int                             actual{};
        auto                            operation = make_resumable_decoder(source)(actual);
        std::optional<operation_result> abandoned_result;

        {
            auto abandoned = await_result(operation, abandoned_result, [] {});
            REQUIRE_FALSE(abandoned.done());
        }

        std::optional<operation_result> result;
        auto                            replacement = await_result(operation, result, [] {});
        REQUIRE_FALSE(replacement.done());
        storage.emplace_back(bytes);
        operation.resume();

        REQUIRE(replacement.done());
        CHECK_NOTHROW(replacement.rethrow());
        CHECK_FALSE(abandoned_result);
        const auto &outcome = require_optional(result);
        REQUIRE(outcome);
        CHECK(actual == expected);
    }

    TEST_CASE("moving a pending operation retains its suspended consumer and decode state") {
        const std::string      expected = "move preserves progress";
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(expected));
        input_chunks storage;
        auto         source = make_input_source(storage);
        std::string  actual;
        auto         original = std::optional{make_resumable_decoder(source)(actual)};
        storage.emplace_back(std::span<const std::byte>{bytes}.first(3));
        original->resume();
        std::optional<operation_result> result;
        auto                            consumer = await_result(*original, result, [] {});
        REQUIRE_FALSE(consumer.done());

        auto moved = std::move(*original);
        original.reset();
        storage.emplace_back(std::span<const std::byte>{bytes}.subspan(3));
        moved.resume();

        REQUIRE(consumer.done());
        CHECK_NOTHROW(consumer.rethrow());
        const auto &outcome = require_optional(result);
        REQUIRE(outcome);
        CHECK(*outcome == bytes.size());
        CHECK(actual == expected);
    }

    TEST_CASE("cancellation destroys suspended hook frames and completes the result waiter") {
        const std::string      expected = "suspended hook payload";
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(expected));
        input_chunks  storage;
        auto          source = make_input_source(storage);
        int           frames_destroyed{};
        hook_lifetime actual{.value = {}, .frames_destroyed = &frames_destroyed};
        auto          operation = make_resumable_decoder(source)(actual);
        storage.emplace_back(std::span<const std::byte>{bytes}.first(2));
        operation.resume();
        REQUIRE_FALSE(operation.done());
        CHECK(frames_destroyed == 0);

        std::optional<operation_result> result;
        auto                            consumer = await_result(operation, result, [] {});
        operation.cancel();

        REQUIRE(consumer.done());
        CHECK_NOTHROW(consumer.rethrow());
        const auto &outcome = require_optional(result);
        REQUIRE_FALSE(outcome);
        CHECK(outcome.error() == status_code::cancelled);
        CHECK(frames_destroyed == 1);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == status_code::cancelled);
    }

    TEST_CASE("destroying a suspended root operation releases nested hook frames") {
        input_chunks  storage;
        auto          source = make_input_source(storage);
        int           frames_destroyed{};
        hook_lifetime actual{.value = {}, .frames_destroyed = &frames_destroyed};

        {
            auto operation = make_resumable_decoder(source)(actual);
            REQUIRE_FALSE(operation.done());
            CHECK(frames_destroyed == 0);
        }

        CHECK(frames_destroyed == 1);
    }

    TEST_CASE("generator consumer awaits each item and drains a whole batch inline") {
        const std::vector<int> expected{1, 24, -400, 65536};
        std::vector<std::byte> bytes;
        auto                   encoder = make_encoder(bytes);
        for (const auto value : expected) {
            REQUIRE(encoder(value));
        }

        input_chunks               storage;
        auto                       source    = make_input_source(storage);
        auto                       generator = make_resumable_generator<int>(source);
        std::vector<int>           actual;
        std::size_t                consumed{};
        std::optional<status_code> failure;
        auto                       consumer = collect_values(generator, actual, consumed, failure);
        REQUIRE_FALSE(consumer.done());

        SUBCASE("whole batch") {
            storage.emplace_back(bytes);
            generator.resume();
        }
        SUBCASE("one byte at a time") {
            for (std::size_t index = 0; index < bytes.size(); ++index) {
                storage.emplace_back(std::span<const std::byte>{bytes}.subspan(index, 1));
                generator.resume();
            }
        }

        // Every item arrived and the consumer waits on the next one
        REQUIRE_FALSE(consumer.done());
        CHECK_FALSE(failure);
        CHECK(actual == expected);
        CHECK(consumed == bytes.size());

        // No more will come, so stop waiting
        generator.cancel();
        REQUIRE(consumer.done());
        CHECK_NOTHROW(consumer.rethrow());
        CHECK(failure == status_code::cancelled);
    }
}
