#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/detail/cbor_resumable_memory.h"

#include <cassert>
#include <coroutine>
#include <exception>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

namespace cbor::tags {

namespace detail {
struct resumable_access;
struct resource_promise;
} // namespace detail

/**
 * Move-only result returned by resumable codec hooks. A ready value is stored inline.
 * Await a coroutine result once to transfer control to the child and consume its value.
 */
template <typename T> class [[nodiscard]] resumable {
  public:
    struct promise_type;
    using handle_type = std::coroutine_handle<promise_type>;

  private:
    friend struct detail::resource_promise;

    // Each concrete promise creates its own handle. Only the result and
    // continuation machinery are shared between the two frame allocators.
    struct promise_state {
        std::optional<T>        value;
        std::exception_ptr      error;
        std::coroutine_handle<> continuation{std::noop_coroutine()};

        std::suspend_always initial_suspend() const noexcept { return {}; }

        struct final_awaiter {
            bool await_ready() const noexcept { return false; }

            template <typename Promise> std::coroutine_handle<> await_suspend(std::coroutine_handle<Promise> handle) const noexcept {
                return handle.promise().continuation;
            }

            void await_resume() const noexcept {}
        };

        final_awaiter final_suspend() const noexcept { return {}; }

        void return_value(T result) { value.emplace(std::move(result)); }

        void unhandled_exception() noexcept { error = std::current_exception(); }
    };

  public:
    struct promise_type : promise_state {
        resumable get_return_object() noexcept { return resumable{handle_type::from_promise(*this), *this}; }
    };

    resumable(T value) : ready_(std::move(value)) {}

    resumable(resumable &&other) noexcept
        : ready_(std::move(other.ready_)), handle_(std::exchange(other.handle_, {})), promise_(std::exchange(other.promise_, nullptr)) {}

    resumable &operator=(resumable &&other) noexcept {
        if (this != &other) {
            if (handle_)
                handle_.destroy();
            ready_   = std::move(other.ready_);
            handle_  = std::exchange(other.handle_, {});
            promise_ = std::exchange(other.promise_, nullptr);
        }

        return *this;
    }

    resumable(const resumable &) = delete;

    ~resumable() {
        if (handle_)
            handle_.destroy();
    }

    /** Returns true when result() can be called without waiting. */
    bool done() const noexcept { return ready_.has_value() || (handle_ && handle_.done()); }

    /**
     * Moves out the result or rethrows the stored exception.
     * Throws std::logic_error if the result is unavailable.
     */
    T result() {
        if (!done())
            throw std::logic_error("resumable result is not ready");

        if (ready_)
            return std::move(*ready_);

        auto &promise = *promise_;
        if (promise.error)
            std::rethrow_exception(promise.error);

        assert(promise.value.has_value());
        return std::move(*promise.value);
    }

    struct awaiter {
        resumable value;

        bool await_ready() const noexcept {
            if (value.done())
                return true;

            // Finish ready children before suspending the parent. This bounds
            // stack use on compilers that lower coroutine transfers to calls.
            value.handle_.resume();
            return value.handle_.done();
        }

        void await_suspend(std::coroutine_handle<> parent) const noexcept {
            // A suspended child transfers control back to its parent on completion.
            value.promise_->continuation = parent;
        }

        T await_resume() { return value.result(); }
    };

    awaiter operator co_await() && noexcept { return {std::move(*this)}; }

  private:
    // Only the driver resumes the frame. Hooks co_await it
    friend struct detail::resumable_access;

    // Resume and destroy through the erased handle. Access shared state through
    // the base pointer without reconstructing a handle of the wrong type.
    resumable(std::coroutine_handle<> handle, promise_state &promise) noexcept : handle_(handle), promise_(std::addressof(promise)) {}

    std::optional<T>        ready_;
    std::coroutine_handle<> handle_{};
    promise_state          *promise_{};
};

/** Indicates whether the operation needs more input, more output space, or has finished. */
enum class resume_state { need_input, need_output, done };

namespace detail {
struct resumable_access {
    template <typename T> static auto handle(const resumable<T> &value) noexcept { return value.handle_; }
};

// Hooks only call the context and retry(value). Library code gets the rest here
struct resumable_context_access {
    template <typename Context, typename T> static consteval bool consumes_zero_bytes() {
        return Context::template consumes_zero_bytes<T>();
    }

    template <typename Context> static auto &source(Context &context) noexcept { return context.source(); }

    template <typename Context> static auto &decoder(Context &context) noexcept { return context.decoder(); }

    template <typename Context> static std::size_t offset(const Context &context) { return context.offset(); }

    template <typename Context> static auto remaining_input(const Context &context) { return context.remaining_input(); }

    template <typename Context> static auto remaining_output(const Context &context) { return context.remaining_output(); }

    template <typename Context> static auto wait(Context &context) noexcept { return context.wait(); }

    template <typename Context> static auto *frame_resource(const Context &context) noexcept { return context.frame_resource(); }

    template <typename Context> static bool empty(const Context &context) { return context.empty(); }

    template <typename Context> static void commit(Context &context) { context.commit(); }

    template <typename Context> static void rollback(Context &context) { context.rollback(); }

    template <typename Context, typename... Args> static auto tagged_bytes_header(Context &context, Args &&...args) {
        return context.tagged_bytes_header(std::forward<Args>(args)...);
    }

    template <typename Context, typename... Args> static auto payload(Context &context, Args &&...args) {
        return context.payload(std::forward<Args>(args)...);
    }
};

// Any at_capacity() opts in, so a misdeclared one fails to compile instead of
// being ignored
template <typename Source>
concept NamesCapacityReport = requires(Source &source) { source.at_capacity(); };

template <typename Source>
concept HasCapacityReport = requires(const Source &source) {
    { source.at_capacity() } noexcept -> std::same_as<bool>;
};

struct resume_control {
    std::coroutine_handle<> leaf{};
    std::coroutine_handle<> waiter{};
    bool                    driving{};

    struct wait_awaiter {
        resume_control &control;

        bool await_ready() const noexcept { return false; }

        void await_suspend(std::coroutine_handle<> handle) const noexcept { control.leaf = handle; }

        void await_resume() const noexcept {}
    };

    wait_awaiter wait() noexcept { return {*this}; }
};

// The context and its frames find their memory through the control block.
struct resource_control : resume_control {
    frame_resource *resource{};
};

#if CBOR_TAGS_HAS_MEMORY_RESOURCE
template <typename Mixin, typename Context>
concept MixinOf = requires(const Mixin *mixin) { static_cast<const Context *>(mixin); };

// The context a coroutine argument leads to. Codec mixins are bases of theirs.
template <typename T> struct argument_context {
    using type = T;
};

template <template <typename> typename Mixin, typename Context>
    requires is_resource_context<Context> && MixinOf<Mixin<Context>, Context>
struct argument_context<Mixin<Context>> {
    using type = Context;
};

template <typename Argument>
concept LeadsToResource = is_resource_context<typename argument_context<std::remove_cvref_t<Argument>>::type>;

// The promise of every coroutine that takes such a context, or runs as one of
// its members. It shares the result and continuation with the ordinary promise.
struct resource_promise : resumable<status_code>::promise_state {
    resumable<status_code> get_return_object() noexcept {
        return resumable<status_code>{std::coroutine_handle<resource_promise>::from_promise(*this), *this};
    }

    template <typename... Arguments> static void *operator new(std::size_t size, const Arguments &...arguments) {
        return resource_frame::allocate(*find(arguments...), size);
    }

    // Compilers that support it pass an alignment prvalue for an over-aligned
    // frame. A coroutine's own arguments are lvalues and never land here.
    template <typename Alignment, typename... Arguments>
        requires std::same_as<Alignment, std::align_val_t>
    static void *operator new(std::size_t size, Alignment &&alignment, const Arguments &...arguments) {
        return resource_frame::allocate(*find(arguments...), size, alignment);
    }

    // The allocating overloads are templates, which the check does not match up.
    static void operator delete(void *frame, std::size_t size) noexcept { // NOLINT(cert-dcl54-cpp)
        resource_frame::deallocate(frame, size);
    }

  private:
    template <typename First, typename... Rest> static frame_resource *find(const First &first, const Rest &...rest) noexcept {
        if constexpr (LeadsToResource<First>)
            return resumable_context_access::frame_resource(static_cast<const typename argument_context<First>::type &>(first));
        else
            return find(rest...);
    }
};
#endif

inline status_code resumable_exception_status() noexcept {
    try {
        throw;
    } catch (const std::bad_alloc &) { return status_code::out_of_memory; } catch (const std::length_error &) {
        return status_code::out_of_memory;
    } catch (...) { return status_code::error; }
}

} // namespace detail
} // namespace cbor::tags

#if CBOR_TAGS_HAS_MEMORY_RESOURCE
template <typename... Arguments>
    requires(cbor::tags::detail::LeadsToResource<Arguments> || ...)
struct std::coroutine_traits<cbor::tags::resumable<cbor::tags::status_code>, Arguments...> {
    using promise_type = cbor::tags::detail::resource_promise;
};
#endif

namespace cbor::tags::detail {

/**
 * A move-only operation that drives a codec and borrows its adapter exclusively until destruction.
 * Serialize access to the operation, adapter and storage. Destruction cancels pending work.
 * Completion and cancellation can resume one registered waiter inline.
 */
template <typename Context> class [[nodiscard]] resume_operation {
    static constexpr bool has_resource = Context::has_resource;
    using control_type                 = std::conditional_t<has_resource, resource_control, resume_control>;

    struct operation_state {
        control_type                       control;
        Context                            context;
        std::size_t                        start;
        resumable<status_code>             work;
        expected<std::size_t, status_code> result{unexpected<status_code>{status_code::incomplete}};
        bool                               finished{};

        template <typename... Args>
        operation_state(control_type memory, typename Context::source_type &source, Args &&...args)
            : control(memory), context(source, control), start(resumable_context_access::offset(context)),
              work(context(std::forward<Args>(args)...)) {
            control.leaf = resumable_access::handle(work);
        }
    };

    struct destroy_state {
        void operator()(operation_state *state) const noexcept {
            if constexpr (has_resource) {
                auto &resource = *state->control.resource;
                std::destroy_at(state);
                resource.deallocate(state, sizeof(operation_state), alignof(operation_state));
            } else
                delete state;
        }
    };

    std::unique_ptr<operation_state, destroy_state> state_;

    template <typename... Args>
    static operation_state *make_state(control_type control, typename Context::source_type &source, Args &&...args) {
        if constexpr (has_resource) {
            auto &resource = *control.resource;
            // Keep the raw allocation guarded until all members, including the first frame, exist.
            auto deallocate = [&resource](void *p) noexcept { resource.deallocate(p, sizeof(operation_state), alignof(operation_state)); };
            std::unique_ptr<void, decltype(deallocate)> storage{resource.allocate(sizeof(operation_state), alignof(operation_state)),
                                                                deallocate};
            auto *state = std::construct_at(static_cast<operation_state *>(storage.get()), control, source, std::forward<Args>(args)...);
            storage.release();
            return state;
        } else
            return new operation_state(control, source, std::forward<Args>(args)...);
    }

    static resume_state drive(operation_state &s) {
        if (s.finished || s.control.driving)
            return s.finished ? resume_state::done : Context::waiting_state;

        s.control.driving = true;
        if (auto handle = std::exchange(s.control.leaf, {}))
            handle.resume();

        if (s.work.done()) {
            // Reading an output position's offset can throw after the codec
            // has finished. Complete the waiter through the same error path.
            try {
                const auto status = s.work.result();
                if (status == status_code::success)
                    s.result = expected<std::size_t, status_code>{resumable_context_access::offset(s.context) - s.start};
                else
                    s.result = unexpected<status_code>{status};
            } catch (...) { s.result = unexpected<status_code>{resumable_exception_status()}; }

            s.finished = true;
        } else if (stalled(s)) {
            end(s, status_code::capacity_exceeded);
        }

        s.control.driving = false;

        auto       waiter   = s.finished ? std::exchange(s.control.waiter, {}) : std::coroutine_handle<>{};
        const auto progress = s.finished ? resume_state::done : Context::waiting_state;

        // The waiter may destroy the operation. Only use locals after resuming it.
        if (waiter)
            waiter.resume();

        return progress;
    }

  public:
    template <typename... Args>
        requires(!has_resource)
    resume_operation(typename Context::source_type &source, Args &&...args)
        : resume_operation(control_type{}, source, std::forward<Args>(args)...) {}

    template <typename... Args>
        requires has_resource
    resume_operation(frame_resource &resource, typename Context::source_type &source, Args &&...args)
        : resume_operation(control_type{{}, &resource}, source, std::forward<Args>(args)...) {}

  private:
    template <typename... Args> resume_operation(control_type control, typename Context::source_type &source, Args &&...args) {
        // Acquire before constructing a context: an ordinary codec can finish
        // eagerly while the operation state is being constructed.
        source.acquire();

        // MSVC 19.52 can crash when the first frame allocation throws (#371).
        // Keep coroutine startup outside try blocks. On failure, destroy the state before releasing the adapter.
        auto release_source = [](typename Context::source_type *adapter) noexcept { adapter->release(); };
        std::unique_ptr<typename Context::source_type, decltype(release_source)> acquired{std::addressof(source), release_source};
        source.refresh();
        decltype(state_) pending{make_state(control, source, std::forward<Args>(args)...)};
        drive(*pending);

        state_ = std::move(pending);
        acquired.release();
    }

  public:
    resume_operation(resume_operation &&) noexcept = default;
    resume_operation &operator=(resume_operation &&other) noexcept {
        if (this == &other)
            return *this;

        // The displaced waiter can move or destroy the replacement inline.
        // Wake it from the local destructor after the return reference is bound.
        resume_operation outgoing{std::move(*this)};
        state_ = std::move(other.state_);
        return *this;
    }

    resume_operation(const resume_operation &) = delete;

    ~resume_operation() { release(); }

    /**
     * Refreshes the adapter and drives the codec until completion or the next wait.
     * Throws std::logic_error for a moved-from or running operation. If refresh() throws,
     * the exception propagates and the pending operation retains its waiter.
     */
    resume_state resume() {
        auto &s = checked_state();
        if (s.finished)
            return resume_state::done;
        if (s.control.driving)
            throw std::logic_error("cannot resume a running codec");

        resumable_context_access::source(s.context).refresh();
        return drive(s);
    }

    /**
     * Cancels pending work and resumes the waiter inline. Committed progress is retained.
     * Throws std::logic_error if called while the codec is running.
     */
    void cancel() {
        if (!state_)
            return;

        auto &s = *state_;
        if (s.finished)
            return;
        if (s.control.driving)
            throw std::logic_error("cannot cancel a running codec");

        // The waiter may destroy this operation during inline resumption.
        if (auto waiter = stop(s))
            waiter.resume();
    }

    /** Returns true after success, failure or cancellation. A moved-from operation returns false. */
    bool done() const noexcept { return state_ && state_->finished; }

    /**
     * Returns the final byte count or codec error.
     * Throws std::logic_error if the operation is pending or moved from.
     */
    expected<std::size_t, status_code> result() const {
        const auto &s = checked_state();

        if (!s.finished)
            throw std::logic_error("resumable operation has not finished");

        return s.result;
    }

    /** Returns the byte count committed by this operation, or zero after a move. */
    std::size_t committed_bytes() const { return state_ ? resumable_context_access::offset(state_->context) - state_->start : 0; }

    /** Borrows the input following the committed boundary. The adapter must remain alive. */
    auto remaining_input() const
        requires(Context::waiting_state == resume_state::need_input)
    {
        return resumable_context_access::remaining_input(checked_state().context);
    }

    /** Borrows the unused output storage. The adapter must remain alive. */
    auto remaining_output() const
        requires(Context::waiting_state == resume_state::need_output)
    {
        return resumable_context_access::remaining_output(checked_state().context);
    }

    struct awaiter {
        operation_state        *owner;
        std::coroutine_handle<> registered{};

        bool await_ready() const noexcept { return owner && owner->finished; }

        void await_suspend(std::coroutine_handle<> handle) {
            if (!owner)
                throw std::logic_error("resumable operation was moved from");
            if (owner->control.waiter)
                throw std::logic_error("operation already has a waiter");
            registered            = handle;
            owner->control.waiter = handle;
        }

        expected<std::size_t, status_code> await_resume() {
            registered = {};
            return owner->result;
        }

        ~awaiter() {
            if (registered && owner->control.waiter == registered)
                owner->control.waiter = {};
        }
    };

    /** Waits for completion without driving the codec. A second pending waiter throws std::logic_error. */
    awaiter operator co_await() & noexcept { return {state_.get()}; }

  private:
    operation_state &checked_state() const {
        if (!state_)
            throw std::logic_error("resumable operation was moved from");
        return *state_;
    }

    // Ends a pending operation with status. Waking the waiter is up to the caller.
    static void end(operation_state &s, status_code status) noexcept {
        // Retire every suspended handle before destroying its owning frames.
        // Input retains its committed source position; the dead reader needs no reset.
        s.control.leaf = {};
        s.work         = resumable<status_code>{status};
        if constexpr (Context::waiting_state == resume_state::need_output)
            resumable_context_access::rollback(s.context);

        s.result   = unexpected<status_code>{status};
        s.finished = true;
    }

    // Ends a pending operation as cancelled. Returns the waiter to wake.
    static std::coroutine_handle<> stop(operation_state &s) noexcept {
        end(s, status_code::cancelled);
        return std::exchange(s.control.waiter, {});
    }

    // A full adapter that cannot reclaim storage cannot satisfy another wait.
    static bool stalled(operation_state &s) noexcept {
        using source_type = typename Context::source_type;
        if constexpr (NamesCapacityReport<source_type>) {
            static_assert(HasCapacityReport<source_type>, "at_capacity() must be a const noexcept member returning bool");
            return std::as_const(resumable_context_access::source(s.context)).at_capacity();
        } else
            return false;
    }

    void release() noexcept {
        if (state_) {
            // Going away while pending is a cancel. Wake the waiter while the
            // state it reads still exists, instead of leaving it hanging on freed memory.
            if (!state_->finished && !state_->control.driving) {
                if (auto waiter = stop(*state_))
                    waiter.resume();
            }

            auto &source = resumable_context_access::source(state_->context);

            // Abandoned partial output must not become part of the next item.
            // Destroy suspended frames before restoring their retry boundary.
            state_->work = resumable<status_code>{status_code::cancelled};
            if constexpr (Context::waiting_state == resume_state::need_output)
                resumable_context_access::rollback(state_->context);
            state_.reset();
            source.release();
        }
    }
};
} // namespace cbor::tags::detail
