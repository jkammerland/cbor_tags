#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <cstdint>
#include <doctest/doctest.h>
#include <memory_resource>
#include <new>
#include <optional>
#include <span>
#include <utility>
#include <vector>

using namespace cbor::tags;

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
        live_[outstanding++] = {address, bytes, alignment};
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

// Adapter callbacks retain tasks beyond the operation that invokes them.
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
        cleanup_child          child{pending};
        {
            auto operation = inner ? decoder.start_with_resource(*inner, child) : decoder(child);
            if (operation.done())
                co_return status_code::error;

            if (mode == cleanup_mode::complete) {
                if (!make_encoder(input)(73) || operation.resume() != resume_state::done || !operation.result() || child.value != 73)
                    co_return status_code::error;
            } else if (mode == cleanup_mode::cancel) {
                operation.cancel();
            }
        }

        co_return co_await context(value);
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

// Construct a task before the factory invokes the context's call operator.
template <typename Self> struct eager_codec : codec::decoder_base<Self> {
    resumable<status_code> pending = child_task();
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
        auto       decoder = make_resumable_decoder<eager_codec>(bytes);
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

} // namespace

TEST_SUITE("roundtrip/resumable_memory") {
    TEST_CASE("adapter callbacks retain tasks from their operation resource") {
        for (const bool use_resource : {false, true}) {
            for (const bool encode : {false, true}) {
                CAPTURE(use_resource);
                CAPTURE(encode);
                checked_arena                                        outer, inner;
                std::array<std::optional<resumable<status_code>>, 6> tasks;
                storage                                              bytes;

                {
                    // Model a nested operation while the caller has selected an arena.
                    const detail::resumable_frame_scope caller{&outer};
                    int                                 value = 73;
                    if (encode) {
                        callback_adapter<output_buffer<storage>> source{bytes, tasks};
                        auto                                     factory = make_resumable_encoder(source);
                        auto operation = use_resource ? factory.start_with_resource(inner, value) : factory(value);
                        REQUIRE(operation.result());
                        CHECK(operation.committed_bytes() == bytes.size());
                        static_cast<void>(operation.remaining_output());
                    } else {
                        callback_adapter<input_source<storage>> source{bytes, tasks};
                        auto                                    factory = make_resumable_decoder(source);
                        auto operation = use_resource ? factory.start_with_resource(inner, value) : factory(value);
                        REQUIRE_FALSE(operation.done());
                        REQUIRE(make_encoder(bytes)(37));
                        REQUIRE(operation.resume() == resume_state::done);
                        REQUIRE(operation.result());
                        CHECK(value == 37);
                        CHECK(operation.committed_bytes() == bytes.size());
                        CHECK(std::ranges::empty(operation.remaining_input()));
                    }
                }

                std::size_t retained{};
                for (auto &task : tasks)
                    retained += task.has_value();
                CHECK(retained == (encode ? 5U : 6U));
                CHECK(outer.requests == 0);
                CHECK(inner.outstanding == (use_resource ? retained : 0U));
                for (auto &task : tasks)
                    task.reset();
                if (use_resource)
                    CHECK(inner.balanced());
            }
        }
    }

    TEST_CASE("adapter refresh failure releases through its selected resource") {
        for (const bool fail_start : {false, true}) {
            checked_arena                                        outer, inner;
            std::array<std::optional<resumable<status_code>>, 6> tasks;
            storage                                              bytes;
            callback_adapter<input_source<storage>>              source{bytes, tasks};
            auto                                                 decoder = make_resumable_decoder(source);
            int                                                  value{};
            {
                const detail::resumable_frame_scope caller{&outer};
                if (fail_start) {
                    source.fail_refresh = true;
                    CHECK_THROWS_AS(static_cast<void>(decoder.start_with_resource(inner, value)), std::runtime_error);
                    CHECK(source.releases == 1);
                } else {
                    auto operation      = decoder.start_with_resource(inner, value);
                    source.fail_refresh = true;
                    CHECK_THROWS_AS(operation.resume(), std::runtime_error);
                    CHECK_FALSE(operation.done());
                    CHECK(source.releases == 0);
                    operation.cancel();
                }
            }
            CHECK(outer.requests == 0);
            for (auto &task : tasks)
                task.reset();
            CHECK(inner.balanced());

            source.fail_refresh = false;
            REQUIRE(make_encoder(bytes)(7));
            {
                auto operation = decoder.start_with_resource(inner, value);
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
        for (auto &task : tasks)
            task.reset();
        CHECK(arena.balanced());
    }

    TEST_CASE("coroutine arguments do not select aligned frame allocation through a conversion") {
        alignment_conversion::conversions = 0;
        auto convertible                  = task_with_alignment_argument({});
        CHECK_FALSE(convertible.done());
        CHECK(alignment_conversion::conversions == 0);

        auto deleted = task_with_deleted_alignment_argument({});
        CHECK_FALSE(deleted.done());
    }

    TEST_CASE("nested cleanup tasks retain their resource after completion and cancellation") {
        for (const auto mode : {cleanup_mode::complete, cleanup_mode::cancel, cleanup_mode::destroy}) {
            for (const bool use_inner_arena : {false, true}) {
                CAPTURE(static_cast<int>(mode));
                CAPTURE(use_inner_arena);
                checked_arena  outer, inner;
                cleanup_parent request{use_inner_arena ? &inner : nullptr, mode, {}, {}};
                storage        input;
                REQUIRE(make_encoder(input)(64));

                auto decoder = make_resumable_decoder(input);
                {
                    auto operation = decoder.start_with_resource(outer, request);
                    REQUIRE(operation.result());
                    CHECK(request.value == 64);
                }

                REQUIRE(request.pending.has_value());
                CHECK_FALSE(request.pending->done());
                CHECK(outer.balanced());
                CHECK(inner.outstanding == (use_inner_arena ? 1U : 0U));

                request.pending.reset();
                if (use_inner_arena)
                    CHECK(inner.balanced());
                else
                    CHECK(inner.requests == 0);
            }
        }
    }

    TEST_CASE("bounded storage covers ready and suspended codec frames through nested hooks") {
        fields  sent{17, 1000};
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
        storage   wire;
        const int sent = 93;
        REQUIRE(make_encoder(wire)(sent));

        auto          source  = make_input_source(wire);
        auto          decoder = make_resumable_decoder<eager_codec>(source);
        checked_arena arena;
        int           received{};
        arena.grants = 1;
        CHECK_THROWS_AS(static_cast<void>(decoder.start_with_resource(arena, received)), std::bad_alloc);
        CHECK(arena.requests == 1);
        CHECK(arena.balanced());

        arena.grants = -1;
        {
            auto operation = decoder.start_with_resource(arena, received);
            REQUIRE(operation.result());
            CHECK(received == sent);
        }
        CHECK(arena.balanced());
    }

    TEST_CASE("frame allocation honors a requested alignment on heap and resource") {
        using promise = resumable<status_code>::promise_type;
        auto check    = [](std::pmr::memory_resource *resource) {
            const detail::resumable_frame_scope scope{resource};
            void                               *frame = promise::operator new(256U, std::align_val_t{64U});
            CHECK(reinterpret_cast<std::uintptr_t>(frame) % 64U == 0U);
            promise::operator delete(frame);
        };

        check(nullptr);
        checked_arena arena;
        check(&arena);
        CHECK(arena.balanced());
    }

#if defined(CBOR_TAGS_TEST_ALIGNED_COROUTINE_ALLOCATION)
    TEST_CASE("resumable decode aligns a suspended local on heap and resource") {
        storage wire;
        REQUIRE(make_encoder(wire)(std::vector<aligned_item>{{7}}));

        auto check = [&](std::pmr::memory_resource *resource) {
            std::vector<aligned_item> values;
            auto                      decoder = make_resumable_decoder(wire);
            aligned_item::observed_address    = 0;
            auto operation                    = resource ? decoder.start_with_resource(*resource, values) : decoder(values);
            REQUIRE(operation.result());
            REQUIRE(values.size() == 1);
            CHECK(values.front().value == 7);
            CHECK(aligned_item::observed_address != 0U);
            CHECK(aligned_item::observed_address % 64U == 0U);
        };

        check(nullptr);
        for (std::size_t offset : {0U, 16U, 32U, 48U}) {
            alignas(64) std::array<std::byte, 8192> storage{};
            std::pmr::monotonic_buffer_resource arena{storage.data() + offset, storage.size() - offset, std::pmr::null_memory_resource()};
            check(&arena);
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
        nested_request request{outer, inner};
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
