#include "require_optional.h"
#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec/typed_array.h>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <doctest/doctest.h>
#include <limits>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using namespace cbor::tags;

#if CBOR_TAGS_HAS_MEMORY_RESOURCE

namespace {

// Track each allocation independently of the compiler's choice to elide frames.
class checked_arena final : public std::pmr::memory_resource {
    struct request {
        void       *address{};
        std::size_t bytes{};
        std::size_t alignment{};
    };

    std::array<std::byte, 16384>        storage_;
    std::pmr::monotonic_buffer_resource arena_{storage_.data(), storage_.size(), std::pmr::null_memory_resource()};
    std::array<request, 64>             live_{};
    bool                                valid_{true};

    void *do_allocate(std::size_t bytes, std::size_t alignment) override {
        if (exhausted || grants == 0 || outstanding == live_.size())
            throw std::bad_alloc{};

        if (grants > 0)
            --grants;
        auto *address        = arena_.allocate(bytes, alignment);
        live_[outstanding++] = {.address = address, .bytes = bytes, .alignment = alignment};
        ++requests;
        return address;
    }

    void do_deallocate(void *address, std::size_t bytes, std::size_t alignment) override {
        for (std::size_t i = 0; i < outstanding; ++i) {
            if (live_[i].address != address)
                continue;

            valid_   = valid_ && live_[i].bytes == bytes && live_[i].alignment == alignment;
            live_[i] = live_[--outstanding];
            return;
        }
        valid_ = false;
    }

    bool do_is_equal(const std::pmr::memory_resource &other) const noexcept override { return this == &other; }

  public:
    std::size_t requests{};
    std::size_t outstanding{};
    bool        exhausted{};
    int         grants{-1};

    bool balanced() const { return valid_ && requests != 0 && outstanding == 0; }
};

// This argument resembles a codec mixin but does not inherit from one.
template <typename Decoder> struct context_wrapper {
    Decoder &decoder;
    int     &conversions;

    operator const Decoder &() const {
        ++conversions;
        return decoder;
    }
};

struct wrapped_read {
    int value{};
    int conversions{};

    template <typename Decoder> static resumable<status_code> read(context_wrapper<Decoder>, Decoder &decoder, int &out) {
        co_return co_await decoder(out);
    }

    template <typename Decoder> resumable<status_code> resumable_decode(Decoder &decoder) {
        co_return co_await read(context_wrapper<Decoder>{decoder, conversions}, decoder, value);
    }
};

struct fields {
    int                                   first{};
    int                                   second{};
    std::optional<resumable<status_code>> pending{};

    template <typename Context> resumable<status_code> resumable_transcode(Context &context) {
        const auto status = co_await context(first);
        if (status != status_code::success)
            co_return status;

        // Store the task in the caller's object so the nested frame escapes its creator.
        pending.emplace(context(second));
        co_return co_await std::move(*pending);
    }
};

resumable<status_code> child_task() { co_return status_code::success; }

// Adapter callbacks know nothing of the operation's memory. The tasks they
// keep must not depend on it.
template <typename Base> struct callback_adapter : Base {
    std::array<std::optional<resumable<status_code>>, 6> &tasks;
    bool                                                  fail_refresh{};
    std::size_t                                           releases{};

    callback_adapter(std::vector<std::byte> &bytes, decltype(tasks) retained) : Base(bytes), tasks(retained) {}

    void acquire() {
        tasks[0].emplace(child_task());
        Base::acquire();
    }

    void refresh() {
        tasks[1].emplace(child_task());
        Base::refresh();
        if (fail_refresh)
            throw std::runtime_error("refresh failed");
    }

    void release() noexcept {
        tasks[2].emplace(child_task());
        ++releases;
        Base::release();
    }

    auto committed_position() const noexcept {
        tasks[3].emplace(child_task());
        return Base::committed_position();
    }

    bool at_capacity() const noexcept {
        tasks[4].emplace(child_task());
        return false;
    }

    auto remaining(typename Base::position_type from) const {
        tasks[5].emplace(child_task());
        return Base::remaining(from);
    }

    auto remaining_output() const {
        tasks[5].emplace(child_task());
        return Base::remaining_output();
    }
};

struct alignment_conversion {
    inline static int conversions{};

    operator std::align_val_t() const {
        ++conversions;
        return std::align_val_t{64};
    }
};

struct deleted_alignment_conversion {
    operator std::align_val_t() const = delete;
};

resumable<status_code> task_with_alignment_argument(alignment_conversion) { co_return status_code::success; }

resumable<status_code> task_with_deleted_alignment_argument(deleted_alignment_conversion) { co_return status_code::success; }

// The same arguments in a coroutine whose frame does come from the arena.
template <typename Decoder> resumable<status_code> read_with_alignment_argument(alignment_conversion, Decoder &decoder, int &value) {
    co_return co_await decoder(value);
}

struct alignment_argument_hook {
    int value{};

    template <typename Context> resumable<status_code> resumable_decode(Context &context) {
        co_return co_await read_with_alignment_argument({}, context, value);
    }
};

enum class cleanup_mode { complete, cancel, destroy };

struct cleanup_child {
    std::optional<resumable<status_code>> &pending;
    int                                    value{};

    template <typename Context> resumable<status_code> resumable_decode(Context &context) {
        struct save_task_on_exit {
            std::optional<resumable<status_code>> &pending;

            ~save_task_on_exit() { pending.emplace(child_task()); }
        } guard{pending};

        co_return co_await context(value);
    }
};

struct cleanup_parent {
    checked_arena                        *inner;
    cleanup_mode                          mode;
    std::optional<resumable<status_code>> pending;
    int                                   value{};

    template <typename Context> resumable<status_code> resumable_decode(Context &context) {
        std::vector<std::byte> input;
        auto                   decoder = make_resumable_decoder(input);
        cleanup_child          child{.pending = pending};
        const bool             finished =
            inner ? finish(decoder.start_with_resource(*inner, child), input, child) : finish(decoder(child), input, child);
        if (!finished)
            co_return status_code::error;
        co_return co_await context(value);
    }

  private:
    // Ends the operation in the requested way. Its frames are gone on return.
    template <typename Operation> bool finish(Operation operation, std::vector<std::byte> &input, const cleanup_child &child) {
        if (operation.done())
            return false;
        if (mode == cleanup_mode::complete)
            return make_encoder(input)(73) && operation.resume() == resume_state::done && operation.result() && child.value == 73;
        if (mode == cleanup_mode::cancel)
            operation.cancel();
        return true;
    }
};

struct alignas(64) aligned_item {
    int                          value{};
    inline static std::uintptr_t observed_address{};

    template <typename Context> resumable<status_code> resumable_decode(Context &context) {
        observed_address = reinterpret_cast<std::uintptr_t>(this);
        co_return co_await context(value);
    }
};

struct nested_request {
    checked_arena &outer;
    checked_arena &inner;
    int            value{};

    template <typename Context> resumable<status_code> resumable_decode(Context &context) {
        std::vector<std::byte> bytes;
        const int              sent = 73;
        if (!make_encoder(bytes)(sent))
            co_return status_code::error;

        outer.exhausted    = true;
        auto       decoder = make_resumable_decoder(bytes);
        int        received{};
        const auto nested = decoder.start_with_resource(inner, received);
        if (!nested.result() || received != sent)
            co_return status_code::error;

        outer.exhausted = false;
        co_return co_await context(value);
    }
};

template <typename Factory>
concept StartsWithResource = requires(Factory &&factory, std::pmr::memory_resource &resource, int &value) {
    std::forward<Factory>(factory).start_with_resource(resource, value);
};

using storage         = std::vector<std::byte>;
using decoder_factory = decltype(make_resumable_decoder(std::declval<storage &>()));
using encoder_factory = decltype(make_resumable_encoder(std::declval<storage &>()));
static_assert(StartsWithResource<decoder_factory &> && !StartsWithResource<decoder_factory>);
static_assert(StartsWithResource<encoder_factory &> && !StartsWithResource<encoder_factory>);

// Only coroutines of an operation with a resource get the allocating promise.
using plain_context    = detail::resumable_decode_context<input_source<storage>, default_options, codec::typed_array>;
using resource_context = detail::resource_context<plain_context>::type;
template <typename... Arguments> using promise_for = std::coroutine_traits<resumable<status_code>, Arguments...>::promise_type;
static_assert(std::same_as<promise_for<context_wrapper<resource_context>>, resumable<status_code>::promise_type>);
static_assert(std::same_as<promise_for<plain_context &, int &>, resumable<status_code>::promise_type>);
static_assert(std::same_as<promise_for<codec::typed_array<plain_context> &, int &>, resumable<status_code>::promise_type>);
static_assert(std::same_as<promise_for<int, std::string &>, resumable<status_code>::promise_type>);
static_assert(std::same_as<promise_for<resource_context &, int &>, detail::resource_promise>);
static_assert(std::same_as<promise_for<int &, resource_context &>, detail::resource_promise>);
static_assert(std::same_as<promise_for<codec::typed_array<resource_context> &, int &>, detail::resource_promise>);

// The lookup must not need complete types, closures are not complete there.
struct declared_only;
static_assert(std::same_as<promise_for<declared_only &, int &>, resumable<status_code>::promise_type>);

// A generator without a resource has no room for one.
using plain_generator = decltype(make_resumable_generator<int>(std::declval<input_source<storage> &>()));
using arena_generator =
    decltype(make_resumable_generator<int>(std::declval<input_source<storage> &>(), std::declval<std::pmr::memory_resource &>()));
static_assert(sizeof(plain_generator) < sizeof(arena_generator));

// Borrowed views and options are the ones the factory names.
static_assert(std::same_as<resource_context::tstr_view_t, plain_context::tstr_view_t>);
static_assert(std::same_as<resource_context::options, default_options>);

} // namespace

TEST_SUITE("roundtrip/resumable_memory") {
    TEST_CASE("frame allocation ignores arguments convertible to the decoder context") {
        storage bytes;
        REQUIRE(make_encoder(bytes)(37));
        checked_arena arena;

        for (bool use_resource : {false, true}) {
            CAPTURE(use_resource);
            auto         decoder = make_resumable_decoder(bytes);
            wrapped_read out;
            auto         check = [&](auto operation) {
                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(out.value == 37);
                CHECK(out.conversions == 0);
            };

            if (use_resource)
                check(decoder.start_with_resource(arena, out));
            else
                check(decoder(out));
        }

        CHECK(arena.balanced());
    }

    TEST_CASE("tasks kept by adapter callbacks outlive the operation's resource") {
        for (const bool encode : {false, true}) {
            CAPTURE(encode);
            std::array<std::optional<resumable<status_code>>, 6> tasks;
            storage                                              bytes;
            {
                checked_arena arena;
                int           value = 73;
                if (encode) {
                    callback_adapter<output_buffer<storage>> source{bytes, tasks};
                    auto                                     factory   = make_resumable_encoder(source);
                    auto                                     operation = factory.start_with_resource(arena, value);
                    REQUIRE(operation.result());
                    static_cast<void>(operation.remaining_output());
                } else {
                    callback_adapter<input_source<storage>> source{bytes, tasks};
                    auto                                    factory   = make_resumable_decoder(source);
                    auto                                    operation = factory.start_with_resource(arena, value);
                    REQUIRE_FALSE(operation.done());
                    REQUIRE(make_encoder(bytes)(37));
                    REQUIRE(operation.resume() == resume_state::done);
                    REQUIRE(operation.result());
                    CHECK(value == 37);
                    CHECK(std::ranges::empty(operation.remaining_input()));
                }

                CHECK(arena.balanced());
            }

            // The arena is gone, the tasks are not.
            std::size_t retained{};
            for (auto &task : tasks) {
                if (!task)
                    continue;
                ++retained;
                CHECK_FALSE(task->done());
                task.reset();
            }
            CHECK(retained == (encode ? 5U : 6U));
        }
    }

    TEST_CASE("a failing adapter refresh releases the operation and its resource") {
        for (const bool fail_start : {false, true}) {
            checked_arena                                        arena;
            std::array<std::optional<resumable<status_code>>, 6> tasks;
            storage                                              bytes;
            callback_adapter<input_source<storage>>              source{bytes, tasks};
            auto                                                 decoder = make_resumable_decoder(source);
            int                                                  value{};
            {
                if (fail_start) {
                    source.fail_refresh = true;
                    CHECK_THROWS_AS(static_cast<void>(decoder.start_with_resource(arena, value)), std::runtime_error);
                    CHECK(source.releases == 1);
                } else {
                    auto operation      = decoder.start_with_resource(arena, value);
                    source.fail_refresh = true;
                    CHECK_THROWS_AS(operation.resume(), std::runtime_error);
                    CHECK_FALSE(operation.done());
                    CHECK(source.releases == 0);
                    operation.cancel();
                }
            }
            CHECK(arena.outstanding == 0);

            source.fail_refresh = false;
            REQUIRE(make_encoder(bytes)(7));
            {
                auto operation = decoder.start_with_resource(arena, value);
                REQUIRE(operation.result());
            }
            CHECK(value == 7);
        }
    }

    TEST_CASE("failed acquisition does not release another arena backed operation") {
        checked_arena                                        arena;
        std::array<std::optional<resumable<status_code>>, 6> tasks;
        storage                                              bytes;
        callback_adapter<input_source<storage>>              source{bytes, tasks};
        auto                                                 decoder = make_resumable_decoder(source);
        int                                                  value{};
        {
            auto operation = decoder.start_with_resource(arena, value);
            CHECK_THROWS_AS(static_cast<void>(decoder.start_with_resource(arena, value)), std::logic_error);
            CHECK(source.releases == 0);
            REQUIRE(make_encoder(bytes)(12));
            REQUIRE(operation.resume() == resume_state::done);
            REQUIRE(operation.result());
        }
        CHECK(value == 12);
        CHECK(source.releases == 1);
        CHECK(arena.balanced());
    }

    TEST_CASE("coroutine arguments do not select aligned frame allocation through a conversion") {
        alignment_conversion::conversions = 0;
        auto convertible                  = task_with_alignment_argument({});
        CHECK_FALSE(convertible.done());
        CHECK(alignment_conversion::conversions == 0);

        auto deleted = task_with_deleted_alignment_argument({});
        CHECK_FALSE(deleted.done());

        checked_arena           arena;
        storage                 input;
        alignment_argument_hook hook;
        auto                    decoder = make_resumable_decoder(input);
        {
            auto operation = decoder.start_with_resource(arena, hook);
            REQUIRE(make_encoder(input)(21));
            REQUIRE(operation.resume() == resume_state::done);
            REQUIRE(operation.result());
        }
        CHECK(hook.value == 21);
        CHECK(alignment_conversion::conversions == 0);
        CHECK(arena.balanced());
    }

    TEST_CASE("a task made during cleanup uses neither operation's resource") {
        for (const auto mode : {cleanup_mode::complete, cleanup_mode::cancel, cleanup_mode::destroy}) {
            for (const bool use_inner_arena : {false, true}) {
                CAPTURE(static_cast<int>(mode));
                CAPTURE(use_inner_arena);
                checked_arena  outer, inner;
                cleanup_parent request{.inner = use_inner_arena ? &inner : nullptr, .mode = mode, .pending = {}};
                storage        input;
                REQUIRE(make_encoder(input)(64));

                auto decoder = make_resumable_decoder(input);
                {
                    auto operation = decoder.start_with_resource(outer, request);
                    REQUIRE(operation.result());
                    CHECK(request.value == 64);
                }

                const auto &task = require_optional(request.pending);
                CHECK_FALSE(task.done());

                CHECK(outer.balanced());
                if (use_inner_arena)
                    CHECK(inner.balanced());
                else
                    CHECK(inner.requests == 0);
            }
        }
    }

    TEST_CASE("bounded storage covers ready and suspended codec frames through nested hooks") {
        fields  sent{.first = 17, .second = 1000};
        storage reference;
        auto    encode = make_encoder(reference);
        REQUIRE(encode(sent.first));
        const auto boundary = reference.size();
        REQUIRE(encode(sent.second));

        checked_arena arena;
        storage       wire;
        wire.reserve(reference.size());
        auto       output  = make_output_buffer(wire);
        const auto encoded = [&] {
            test::detail::allocation_failure_guard guard;
            auto                                   operation = make_resumable_encoder(output).start_with_resource(arena, sent);
            return operation.result();
        }();
        REQUIRE(encoded);
        REQUIRE(wire.size() >= boundary);
        CHECK(arena.balanced());

        // Supply the second field after suspension. Even the new child frame must use the arena.
        storage input;
        input.reserve(wire.size());
        auto       decoder = make_resumable_decoder(input);
        fields     received;
        const auto decoded = [&] {
            test::detail::allocation_failure_guard guard;
            auto                                   operation = decoder.start_with_resource(arena, received);
            const auto                             split     = wire.begin() + static_cast<std::ptrdiff_t>(boundary);
            input.insert(input.end(), wire.begin(), split);
            auto moved = std::move(operation);
            if (moved.resume() != resume_state::need_input || received.first != sent.first)
                return false;

            input.insert(input.end(), split, wire.end());
            return moved.resume() == resume_state::done && moved.result().has_value();
        }();
        REQUIRE(decoded);
        CHECK(received.second == sent.second);
        CHECK(arena.balanced());
    }

    TEST_CASE("a value arriving byte by byte uses nothing but the resource") {
        using samples = rfc8746::typed_array<std::uint16_t>;
        const fields  sent{.first = 70000, .second = -5};
        const samples sent_samples{{1, 2, 513}};
        storage       wire;
        REQUIRE(make_encoder<codec::typed_array>(wire)(sent.first, sent.second, 2.5, sent_samples));

        storage input;
        input.reserve(wire.size());
        checked_arena arena;
        fields        received;
        double        number{};
        samples       received_samples;
        received_samples.values().reserve(sent_samples.values().size());
        auto       decoder  = make_resumable_decoder<codec::typed_array>(input);
        const auto finished = [&] {
            test::detail::allocation_failure_guard guard;
            auto                                   operation = decoder.start_with_resource(arena, received, number, received_samples);
            for (const auto byte : wire) {
                input.push_back(byte);
                operation.resume();
            }
            return operation.done() && operation.result().has_value();
        }();
        REQUIRE(finished);
        CHECK(received.first == sent.first);
        CHECK(received.second == sent.second);
        CHECK(number == 2.5);
        CHECK(received_samples.values() == sent_samples.values());
        CHECK(arena.balanced());

        // A validator and an encoder that wait everywhere.
        input.clear();
        auto       source    = make_input_source(input);
        const auto validated = [&] {
            test::detail::allocation_failure_guard guard;
            auto                                   operation = make_resumable_validator(source, arena, 4);
            for (const auto byte : wire) {
                input.push_back(byte);
                operation.resume();
            }
            return operation.done() && operation.result().has_value();
        }();
        CHECK(validated);
        CHECK(arena.balanced());
    }

    TEST_CASE("resource exhaustion before work releases the adapter for a new operation") {
        storage   wire;
        const int sent = 93;
        REQUIRE(make_encoder(wire)(sent));

        auto source  = make_input_source(wire);
        auto decoder = make_resumable_decoder(source);
        int  received{};
        CHECK_THROWS_AS(static_cast<void>(decoder.start_with_resource(*std::pmr::null_memory_resource(), received)), std::bad_alloc);

        checked_arena arena;
        {
            auto operation = decoder.start_with_resource(arena, received);
            REQUIRE(operation.result());
            CHECK(received == sent);
        }
        CHECK(arena.balanced());
    }

    TEST_CASE("initial frame allocation failure releases the state and adapter") {
        // Without input the first frame is needed while the operation starts.
        storage       input;
        auto          source  = make_input_source(input);
        auto          decoder = make_resumable_decoder(source);
        checked_arena arena;
        int           received{};
        arena.grants = 1;
        CHECK_THROWS_AS(static_cast<void>(decoder.start_with_resource(arena, received)), std::bad_alloc);
        CHECK(arena.requests == 1);
        CHECK(arena.balanced());

        arena.grants = -1;
        {
            auto operation = decoder.start_with_resource(arena, received);
            REQUIRE(make_encoder(input)(93));
            REQUIRE(operation.resume() == resume_state::done);
            REQUIRE(operation.result());
            CHECK(received == 93);
        }
        CHECK(arena.balanced());
    }

    TEST_CASE("initial encoder frame allocation failure preserves the output and permits retry") {
        storage prefix;
        REQUIRE(make_encoder(prefix)(1));
        auto          wire    = prefix;
        auto          output  = make_output_buffer(wire);
        auto          encoder = make_resumable_encoder(output);
        checked_arena arena;

        // Only the operation state fits. Starting the coroutine must release it on failure.
        arena.grants = 1;
        CHECK_THROWS_AS(static_cast<void>(encoder.start_with_resource(arena, 93)), std::bad_alloc);
        CHECK(arena.requests == 1);
        CHECK(arena.balanced());
        CHECK(wire == prefix);

        // A successful retry appends one item and reports only the bytes it wrote.
        arena.grants = -1;
        {
            auto       operation = encoder.start_with_resource(arena, 93);
            const auto result    = operation.result();
            REQUIRE(result);
            REQUIRE(wire.size() > prefix.size());
            CHECK(*result == wire.size() - prefix.size());
        }
        CHECK(arena.balanced());

        int first{}, second{};
        REQUIRE(make_decoder(wire)(first, second));
        CHECK(first == 1);
        CHECK(second == 93);
    }

    TEST_CASE("frame allocation honors a requested alignment") {
        checked_arena arena;
        for (const std::size_t size : {1U, 255U, 256U}) {
            for (const std::size_t alignment : {__STDCPP_DEFAULT_NEW_ALIGNMENT__ * std::size_t{1}, std::size_t{64}}) {
                void *frame = detail::resource_frame::allocate(arena, size, std::align_val_t{alignment});
                CHECK(reinterpret_cast<std::uintptr_t>(frame) % alignment == 0U);
                std::memset(frame, 0xff, size);
                detail::resource_frame::deallocate(frame, size);
            }
        }
        CHECK(arena.balanced());

        constexpr auto huge = std::numeric_limits<std::size_t>::max() - 8U;
        CHECK_THROWS_AS(static_cast<void>(detail::resource_frame::allocate(arena, huge)), std::bad_alloc);
    }

#if defined(CBOR_TAGS_TEST_ALIGNED_COROUTINE_ALLOCATION)
    TEST_CASE("resumable decode aligns a suspended local on heap and resource") {
        storage wire;
        REQUIRE(make_encoder(wire)(std::vector<aligned_item>{{7}}));

        auto check = [&](auto start) {
            std::vector<aligned_item> values;
            auto                      decoder = make_resumable_decoder(wire);
            aligned_item::observed_address    = 0;
            const auto operation              = start(decoder, values);
            REQUIRE(operation.result());
            REQUIRE(values.size() == 1);
            CHECK(values.front().value == 7);
            CHECK(aligned_item::observed_address != 0U);
            CHECK(aligned_item::observed_address % 64U == 0U);
        };

        check([](auto &decoder, auto &values) { return decoder(values); });
        for (std::size_t offset : {0U, 16U, 32U, 48U}) {
            alignas(64) std::array<std::byte, 8192> storage{};
            std::pmr::monotonic_buffer_resource arena{storage.data() + offset, storage.size() - offset, std::pmr::null_memory_resource()};
            check([&](auto &decoder, auto &values) { return decoder.start_with_resource(arena, values); });
        }
    }
#endif

    TEST_CASE("exhaustion in a nested hook ends the operation and releases all frames") {
        checked_arena arena;
        storage       input;
        auto          decoder = make_resumable_decoder(input);
        fields        received;
        {
            auto operation = decoder.start_with_resource(arena, received);
            REQUIRE_FALSE(operation.done());

            // Completing the first field starts a second child while the arena is full.
            const int first = 41;
            REQUIRE(make_encoder(input)(first));
            arena.exhausted = true;
            REQUIRE(operation.resume() == resume_state::done);
            const auto result = operation.result();
            REQUIRE_FALSE(result);
            CHECK(result.error() == status_code::out_of_memory);
            CHECK(received.first == first);
            CHECK(received.second == 0);
        }
        CHECK(arena.balanced());
    }

    TEST_CASE("move assignment and cancellation release frames through their original resources") {
        checked_arena left, right;
        storage       first, second;
        auto          a = make_resumable_decoder(first);
        auto          b = make_resumable_decoder(second);
        fields        x, y;
        {
            auto current = a.start_with_resource(left, x);
            auto next    = b.start_with_resource(right, y);
            REQUIRE_FALSE(current.done());
            REQUIRE_FALSE(next.done());

            current = std::move(next);
            CHECK(left.balanced());
            REQUIRE(right.outstanding > 0);
            current.cancel();
            REQUIRE(current.done());
            REQUIRE_FALSE(current.result());
            CHECK(current.result().error() == status_code::cancelled);
            CHECK(right.outstanding == 1);
        }
        CHECK(right.balanced());
    }

    TEST_CASE("nested operation construction selects its own resource before constructing codecs") {
        checked_arena  outer, inner;
        nested_request request{.outer = outer, .inner = inner};
        storage        bytes;
        const int      sent = 64;
        REQUIRE(make_encoder(bytes)(sent));

        auto decoder = make_resumable_decoder(bytes);
        {
            auto operation = decoder.start_with_resource(outer, request);
            REQUIRE(operation.result());
            CHECK(request.value == sent);
        }
        CHECK(outer.balanced());
        CHECK(inner.balanced());
    }

    TEST_CASE("validation and successive generator requests use the supplied resource") {
        storage   wire;
        const int first = 7, second = 12;
        REQUIRE(make_encoder(wire)(first, second));

        checked_arena arena;
        auto          source = make_input_source(wire);
        {
            auto validator = make_resumable_validator(source, arena, 2);
            REQUIRE(validator.result());
        }
        CHECK(arena.balanced());

        const auto before = arena.requests;
        auto       input  = make_input_source(wire);
        {
            auto generator = make_resumable_generator<int>(input, arena);
            REQUIRE(generator.next().result());
            CHECK(generator.value() == first);
            CHECK(arena.requests > before);

            const auto previous = arena.requests;
            REQUIRE(generator.next().result());
            CHECK(generator.value() == second);
            CHECK(arena.requests > previous);
        }
        CHECK(arena.balanced());
    }
}

#endif
