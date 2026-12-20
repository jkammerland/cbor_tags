#pragma once

#include "cbor_tags/cbor_resumable_source.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>

namespace cbor::tags {

namespace detail {

template <std::size_t Capacity, bool Output> class resumable_ring {
    static_assert(Capacity > 0, "a resumable ring must hold at least one byte");

  public:
    using value_type = std::byte;
    using size_type  = std::size_t;

    // Absolute positions survive a wrap, including the old end when input grows.
    class iterator {
      public:
        using value_type        = std::byte;
        using difference_type   = std::ptrdiff_t;
        using iterator_category = std::bidirectional_iterator_tag;
        using iterator_concept  = std::bidirectional_iterator_tag;

        iterator() = default;

        const std::byte &operator*() const noexcept {
            // remaining_output() also ranges over unused, constructed bytes.
            assert(source_ && offset_ >= source_->retained_);
            assert(offset_ < (Output ? source_->retained_ + Capacity : source_->tail_));
            return source_->bytes_[offset_ % Capacity];
        }

        iterator &operator++() noexcept {
            ++offset_;
            return *this;
        }

        iterator operator++(int) noexcept {
            auto previous = *this;
            ++*this;
            return previous;
        }

        iterator &operator--() noexcept {
            --offset_;
            return *this;
        }

        iterator operator--(int) noexcept {
            auto previous = *this;
            --*this;
            return previous;
        }

        std::size_t offset() const noexcept { return offset_; }
        friend bool operator==(iterator, iterator) = default;

      private:
        friend class resumable_ring;
        iterator(const resumable_ring *source, std::size_t offset) noexcept : source_(source), offset_(offset) {}

        const resumable_ring *source_{};
        std::size_t           offset_{};
    };
    using position_type = iterator;

    explicit resumable_ring(std::size_t initial_offset = 0) : retained_(initial_offset), committed_(initial_offset), tail_(initial_offset) {
        check_capacity_end(initial_offset);
    }

    resumable_ring(const resumable_ring &)            = delete;
    resumable_ring &operator=(const resumable_ring &) = delete;
    resumable_ring(resumable_ring &&)                 = delete;
    resumable_ring &operator=(resumable_ring &&)      = delete;

    static constexpr std::size_t capacity() noexcept { return Capacity; }
    std::size_t                  size() const noexcept { return tail_ - retained_; }
    std::size_t                  writable_size() const noexcept { return Capacity - size(); }

    iterator begin() const noexcept { return {this, retained_}; }
    iterator end() const noexcept { return {this, tail_}; }
    iterator committed_position() const noexcept { return {this, committed_}; }

    /** Release the prefix before through only after its views and I/O have finished. */
    void reclaim(iterator through) {
        check_committed(through);
        check_capacity_end(through.offset());
        retained_ = through.offset();
    }

    /** Release count bytes from begin() after the corresponding I/O has finished. */
    void reclaim_prefix(std::size_t count) {
        if (count > committed_ - retained_)
            throw std::out_of_range("reclamation exceeds the committed CBOR ring prefix");

        reclaim({this, retained_ + count});
    }

    /** Copy as much as fits, including across a wrap. */
    [[nodiscard]] std::size_t append(std::span<const std::byte> bytes) noexcept
        requires(!Output)
    {
        return copy_in(bytes);
    }

    /** Lend one contiguous run for direct input. Finish the write before mutating the ring. */
    [[nodiscard]] std::span<std::byte> writable_span() noexcept
        requires(!Output)
    {
        return writable_window();
    }

    /** Admit the initialized prefix of writable_span(), leaving any unused space free. */
    void commit_written(std::size_t count)
        requires(!Output)
    {
        if (count > writable_span().size())
            throw std::out_of_range("CBOR input exceeds the writable ring span");

        tail_ += count;
    }

    /** Borrow one committed run starting at the caller's publication cursor. */
    [[nodiscard]] std::span<const std::byte> committed_span(iterator from) const
        requires(Output)
    {
        check_committed(from);
        return read_window(from.offset(), committed_);
    }

    [[nodiscard]] std::span<const std::byte> committed_span() const noexcept
        requires(Output)
    {
        return read_window(retained_, committed_);
    }

    // The codec checks this only on suspension. Retained committed bytes can
    // still be reclaimed, so a physically full ring alone need not mean a stall.
    bool at_capacity() const noexcept {
        if constexpr (Output)
            return retained_ == committed_;
        else
            return tail_ - committed_ == Capacity;
    }

    // Availability is read directly from the ring on each drive.
    void refresh() noexcept {}

    void acquire() {
        if (active_)
            throw std::logic_error("CBOR ring already has an active operation");

        active_ = true;
    }

    void release() noexcept { active_ = false; }

    // Input positions advance independently until the codec commits them.
    std::size_t remaining_size(iterator from) const noexcept
        requires(!Output)
    {
        assert(from.source_ == this && from.offset() >= retained_ && from.offset() <= tail_);
        return tail_ - from.offset();
    }

    auto remaining(iterator from) const noexcept
        requires(!Output)
    {
        return std::ranges::subrange(from, end());
    }

    void commit(iterator position) noexcept
        requires(!Output)
    {
        assert(position.source_ == this && position.offset() >= committed_ && position.offset() <= tail_);
        committed_ = position.offset();
    }

    std::optional<std::span<const std::byte>> borrow_window(iterator &from) const noexcept
        requires(!Output)
    {
        assert(from.source_ == this && from.offset() >= retained_ && from.offset() <= tail_);
        return read_window(from.offset(), tail_);
    }

    void consume_window(iterator &from, std::size_t count) const noexcept
        requires(!Output)
    {
        assert(count <= remaining_size(from));
        from.offset_ += count;
    }

    // Output writes advance the tail tentatively. Only commit() makes them publishable.
    iterator position() const noexcept
        requires(Output)
    {
        return end();
    }

    auto remaining_output() const noexcept
        requires(Output)
    {
        return std::ranges::subrange(position(), iterator{this, retained_ + Capacity});
    }

    std::size_t write(std::span<const std::byte> bytes) noexcept
        requires(Output)
    {
        return copy_in(bytes);
    }

    std::optional<std::span<std::byte>> borrow_window() noexcept
        requires(Output)
    {
        return writable_window();
    }

    void consume_window(std::size_t count) noexcept
        requires(Output)
    {
        assert(count <= writable_size());
        tail_ += count;
    }

    void commit() noexcept
        requires(Output)
    {
        committed_ = tail_;
    }

    void restore(iterator position) noexcept
        requires(Output)
    {
        assert(position.source_ == this && position.offset() >= committed_ && position.offset() <= tail_);
        tail_ = position.offset();
    }

  private:
    // Keep the entire logical capacity representable, including the end iterator.
    static void check_capacity_end(std::size_t retained) {
        if (retained > std::numeric_limits<std::size_t>::max() - Capacity)
            throw std::length_error("CBOR ring absolute offset overflow");
    }

    void check_committed(iterator position) const {
        if (position.source_ != this || position.offset() < retained_ || position.offset() > committed_)
            throw std::out_of_range("position outside the retained committed CBOR ring prefix");
    }

    std::span<const std::byte> read_window(std::size_t from, std::size_t through) const noexcept {
        const auto physical = from % Capacity;
        return {bytes_.data() + physical, std::min(through - from, Capacity - physical)};
    }

    std::span<std::byte> writable_window() noexcept {
        const auto physical = tail_ % Capacity;
        return {bytes_.data() + physical, std::min(writable_size(), Capacity - physical)};
    }

    std::size_t copy_in(std::span<const std::byte> bytes) noexcept {
        const auto count = std::min(bytes.size(), writable_size());
        bytes            = bytes.first(count);

        // At most two contiguous runs, even when admitting a whole ring.
        while (!bytes.empty()) {
            const auto window = writable_window();
            const auto amount = std::min(bytes.size(), window.size());
            std::copy_n(bytes.begin(), amount, window.begin());
            tail_ += amount;
            bytes = bytes.subspan(amount);
        }

        return count;
    }

    // Let the decoder check destination overlap across both physical runs.
    friend struct resumable_source_access;
    std::optional<std::span<const std::byte>> storage_extent() const noexcept { return bytes_; }

    std::array<std::byte, Capacity> bytes_{};
    std::size_t                     retained_;
    std::size_t                     committed_;
    std::size_t                     tail_;
    bool                            active_{};
};

} // namespace detail

/** Fixed-address input for make_resumable_decoder. Reclaim only after all borrowed views have expired. */
template <std::size_t Capacity> using input_ring = detail::resumable_ring<Capacity, false>;

/** Fixed-address output for make_resumable_encoder. Publish committed spans and reclaim after I/O completes. */
template <std::size_t Capacity> using output_ring = detail::resumable_ring<Capacity, true>;

} // namespace cbor::tags
