#pragma once

#include <array>
#include <cstddef>
#include <ranges>

namespace resumable_test {

// Keep the source's iterator and windows while counting extent checks at each byte and the end.
template <typename Source, std::size_t Extent> struct counted_input {
    using iterator      = typename Source::iterator;
    using position_type = iterator;

    Source                                     &source;
    mutable std::array<std::size_t, Extent + 1> queries{};

    std::size_t remaining_size(const iterator &from) const {
        ++queries.at(from.offset());
        return source.remaining_size(from);
    }

    auto begin() const { return source.begin(); }
    auto end() const { return source.end(); }
    auto size() const
        requires std::ranges::sized_range<const Source>
    {
        return source.size();
    }
    auto committed_position() const noexcept { return source.committed_position(); }
    auto remaining(const iterator &from) const { return source.remaining(from); }
    void commit(const iterator &position) { source.commit(position); }
    void refresh() { source.refresh(); }
    void acquire() { source.acquire(); }
    void release() noexcept { source.release(); }

    auto borrow_window(iterator &from) const { return source.borrow_window(from); }
    void consume_window(iterator &from, std::size_t count) const { source.consume_window(from, count); }

    bool at_capacity() const noexcept
        requires requires { source.at_capacity(); }
    {
        return source.at_capacity();
    }
};

} // namespace resumable_test
