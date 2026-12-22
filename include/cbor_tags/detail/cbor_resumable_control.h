#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/detail/cbor_resumable_memory.h"

#include <cassert>
#include <coroutine>
#include <exception>
#include <memory>
#include <memory_resource>
#include <optional>
#include <stdexcept>
#include <utility>

namespace cbor::tags {

namespace detail {
struct resumable_access;
}

/**
 * Move-only result returned by resumable codec hooks. A ready value is stored inline.
 * Await a coroutine result once to transfer control to the child and consume its value.
 */
template <typename T> class [[nodiscard]] resumable {
  public:
    struct promise_type;
    using handle_type = std::coroutine_handle<promise_type>;

    struct promise_type : detail::resumable_frame_storage<T> {
        std::optional<T>        value;
        std::exception_ptr      error;
        std::coroutine_handle<> continuation{std::noop_coroutine()};

        resumable get_return_object() noexcept { return resumable{handle_type::from_promise(*this)}; }

        std::suspend_always initial_suspend() const noexcept { return {}; }

        struct final_awaiter {
            bool await_ready() const noexcept { return false; }

            std::coroutine_handle<> await_suspend(handle_type handle) const noexcept { return handle.promise().continuation; }

            void await_resume() const noexcept {}
        };

        final_awaiter final_suspend() const noexcept { return {}; }

        void return_value(T result) { value.emplace(std::move(result)); }

        void unhandled_exception() noexcept { error = std::current_exception(); }
    };

    resumable(T value) : ready_(std::move(value)) {}

    resumable(resumable &&other) noexcept : ready_(std::move(other.ready_)), handle_(std::exchange(other.handle_, {})) {}

    resumable &operator=(resumable &&other) noexcept {
        if (this != &other) {
            if (handle_)
                handle_.destroy();
            ready_  = std::move(other.ready_);
            handle_ = std::exchange(other.handle_, {});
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

        auto &promise = handle_.promise();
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
            value.handle_.promise().continuation = parent;
        }

        T await_resume() { return value.result(); }
    };

    awaiter operator co_await() && noexcept { return {std::move(*this)}; }

  private:
    // Only the driver resumes the frame. Hooks co_await it
    friend struct detail::resumable_access;

    explicit resumable(handle_type handle) noexcept : handle_(handle) {}

    std::optional<T> ready_;
    handle_type      handle_{};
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

inline status_code resumable_exception_status() noexcept {
    try {
        throw;
    } catch (const std::bad_alloc &) { return status_code::out_of_memory; } catch (const std::length_error &) {
        return status_code::out_of_memory;
    } catch (...) { return status_code::error; }
}

/**
 * A move-only operation that drives a codec and borrows its adapter exclusively until destruction.
 * Serialize access to the operation, adapter and storage. Destruction cancels pending work.
 * Completion and cancellation can resume one registered waiter inline.
 */
template <typename Context> class [[nodiscard]] resume_operation {
    struct operation_state {
        std::pmr::memory_resource         *resource;
        resume_control                     control;
        Context                            context;
        resumable<status_code>             work{status_code::success};
        expected<std::size_t, status_code> result{unexpected<status_code>{status_code::incomplete}};
        std::size_t                        start{};
        bool                               finished{};

        template <typename... Args>
        operation_state(std::pmr::memory_resource *memory, typename Context::source_type &source, Args &&...args)
            : resource(memory), context(source, control), start(resumable_context_access::offset(context)) {
            work         = context(std::forward<Args>(args)...);
            control.leaf = resumable_access::handle(work);
        }
    };

    struct destroy_state {
        void operator()(operation_state *state) const noexcept {
            // Destructors of codec frames may create another status task.
            const resumable_frame_scope scope{state->resource};
            if (auto *resource = state->resource) {
                std::destroy_at(state);
                resource->deallocate(state, sizeof(operation_state), alignof(operation_state));
            } else {
                delete state;
            }
        }
    };

    std::unique_ptr<operation_state, destroy_state> state_;

    template <typename... Args>
    static operation_state *make_state(std::pmr::memory_resource *resource, typename Context::source_type &source, Args &&...args) {
        // Context construction may itself create a codec task. Nested factories
        // select their own resource, including the default heap.
        const resumable_frame_scope scope{resource};
        if (!resource)
            return new operation_state(nullptr, source, std::forward<Args>(args)...);

        auto *storage = resource->allocate(sizeof(operation_state), alignof(operation_state));
        try {
            return std::construct_at(static_cast<operation_state *>(storage), resource, source, std::forward<Args>(args)...);
        } catch (...) {
            resource->deallocate(storage, sizeof(operation_state), alignof(operation_state));
            throw;
        }
    }

    static resume_state drive(operation_state &s) {
        if (s.finished || s.control.driving)
            return s.finished ? resume_state::done : Context::waiting_state;

        s.control.driving = true;

        // Adapter bookkeeping can create tasks too. Restore the caller's
        // resource before a waiter can run inline and retire this state.
        {
            const resumable_frame_scope scope{s.resource};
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
        }

        auto       waiter   = s.finished ? std::exchange(s.control.waiter, {}) : std::coroutine_handle<>{};
        const auto progress = s.finished ? resume_state::done : Context::waiting_state;

        // The waiter may destroy the operation. Only use locals after resuming it.
        if (waiter)
            waiter.resume();

        return progress;
    }

  public:
    template <typename... Args>
    resume_operation(typename Context::source_type &source, Args &&...args)
        : resume_operation(nullptr, source, std::forward<Args>(args)...) {}

    template <typename... Args>
    resume_operation(std::pmr::memory_resource *resource, typename Context::source_type &source, Args &&...args) {
        // Acquire before constructing a context: an ordinary codec can finish
        // eagerly while the operation state is being constructed.
        bool acquired{};
        try {
            {
                const resumable_frame_scope scope{resource};
                source.acquire();
                acquired = true;
                source.refresh();
                state_.reset(make_state(resource, source, std::forward<Args>(args)...));
            }
            drive(*state_);
        } catch (...) {
            const resumable_frame_scope scope{resource};
            state_.reset();
            if (acquired)
                source.release();
            throw;
        }
    }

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

        {
            const resumable_frame_scope scope{s.resource};
            resumable_context_access::source(s.context).refresh();
        }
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
    std::size_t committed_bytes() const {
        if (!state_)
            return 0;
        const resumable_frame_scope scope{state_->resource};
        return resumable_context_access::offset(state_->context) - state_->start;
    }

    /** Borrows the input following the committed boundary. The adapter must remain alive. */
    auto remaining_input() const
        requires(Context::waiting_state == resume_state::need_input)
    {
        const auto                 &s = checked_state();
        const resumable_frame_scope scope{s.resource};
        return resumable_context_access::remaining_input(s.context);
    }

    /** Borrows the unused output storage. The adapter must remain alive. */
    auto remaining_output() const
        requires(Context::waiting_state == resume_state::need_output)
    {
        const auto                 &s = checked_state();
        const resumable_frame_scope scope{s.resource};
        return resumable_context_access::remaining_output(s.context);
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
        const resumable_frame_scope scope{s.resource};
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
            {
                const resumable_frame_scope scope{state_->resource};
                state_->work = resumable<status_code>{status_code::cancelled};
                if constexpr (Context::waiting_state == resume_state::need_output)
                    resumable_context_access::rollback(state_->context);
                state_.reset();
                source.release();
            }
        }
    }
};
} // namespace detail
} // namespace cbor::tags
