#pragma once

#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/detail/cbor_item.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

namespace cbor::tags {

namespace detail {

template <std::uint64_t... Tags> struct static_tag_filter {
    constexpr bool operator()(std::uint64_t tag) const { return ((tag == Tags) || ...); }
};

template <typename Buffer>
concept LazyTagViewableBuffer =
    requires(Buffer &buffer) { std::views::all(buffer); } && CborInputBuffer<decltype(std::views::all(std::declval<Buffer &>()))>;

template <typename Subrange, template <typename> typename... Extensions> struct lazy_payload_decoder_type {
    // A subrange can bring the caller's iterator namespace into argument-dependent lookup.
    static auto make(Subrange &range) {
        if constexpr (sizeof...(Extensions) == 0) {
            return tags::make_decoder(range);
        } else {
            return tags::make_decoder<Extensions...>(range);
        }
    }

    using type = decltype(make(std::declval<Subrange &>()));
};

} // namespace detail

template <CborInputBuffer Buffer, template <typename> typename... Extensions> class tag_payload_decoder {
  public:
    using buffer_type       = std::remove_cvref_t<Buffer>;
    using iterator          = std::ranges::iterator_t<const buffer_type>;
    using subrange          = std::ranges::subrange<iterator>;
    using decoder_type      = typename detail::lazy_payload_decoder_type<subrange, Extensions...>::type;
    using input_buffer_type = typename decoder_type::input_buffer_type;
    using bstr_view_t       = typename decoder_type::bstr_view_t;

    constexpr explicit tag_payload_decoder(subrange range) : range_(std::move(range)) {}

    template <typename... T> [[nodiscard]] auto operator()(T &&...values) {
        auto dec = make_payload_decoder();
        return dec(std::forward<T>(values)...);
    }

    template <typename T> [[nodiscard]] auto decode(T &value) { return (*this)(value); }

  private:
    [[nodiscard]] auto make_payload_decoder() { return detail::lazy_payload_decoder_type<subrange, Extensions...>::make(range_); }

    subrange range_;
};

template <CborInputBuffer Buffer> class tag_match {
  public:
    using buffer_type      = std::remove_cvref_t<Buffer>;
    using iterator         = std::ranges::iterator_t<const buffer_type>;
    using subrange         = std::ranges::subrange<iterator>;
    using payload_iterator = cast_view_iterator<iterator, std::byte>;
    using payload_subrange = std::ranges::subrange<payload_iterator>;
    using payload_view     = bstr_view<payload_subrange>;

    constexpr tag_match() = default;
    constexpr tag_match(std::uint64_t tag, const iterator &payload_begin, const iterator &payload_end)
        : tag_(tag), payload_begin_(payload_begin), payload_end_(payload_end) {}

    [[nodiscard]] constexpr std::uint64_t tag() const noexcept { return tag_; }
    [[nodiscard]] constexpr payload_view  payload_range() const {
        return payload_view{payload_subrange{payload_iterator{payload_begin_}, payload_iterator{payload_end_}}};
    }

    [[nodiscard]] auto payload_span() const
        requires std::ranges::contiguous_range<const buffer_type>
    {
        const auto size = static_cast<std::size_t>(std::ranges::distance(payload_begin_, payload_end_));
        return std::span<const std::byte>{reinterpret_cast<const std::byte *>(std::to_address(payload_begin_)), size};
    }

    template <template <typename> typename... Extensions> [[nodiscard]] auto make_decoder() const {
        return tag_payload_decoder<buffer_type, Extensions...>{subrange{payload_begin_, payload_end_}};
    }

    template <template <typename> typename... Extensions, typename T> [[nodiscard]] auto decode(T &value) const {
        auto dec = make_decoder<Extensions...>();
        return dec(value);
    }

  private:
    std::uint64_t tag_{};
    iterator      payload_begin_{};
    iterator      payload_end_{};
};

template <CborInputBuffer Buffer, typename Predicate> class tag_view : public std::ranges::view_interface<tag_view<Buffer, Predicate>> {
  public:
    using buffer_type = std::remove_cvref_t<Buffer>;
    using iterator_t  = std::ranges::iterator_t<const buffer_type>;
    using match_type  = tag_match<buffer_type>;

    class iterator {
      public:
        using value_type        = match_type;
        using difference_type   = std::ptrdiff_t;
        using iterator_category = std::input_iterator_tag;
        using iterator_concept  = std::input_iterator_tag;

        iterator() = default;
        explicit iterator(tag_view *view)
            : view_(view), walker_(std::ranges::begin(std::as_const(view->buffer_)), std::ranges::end(std::as_const(view->buffer_))) {
            find_next();
        }

        const match_type &operator*() const { return current_; }
        const match_type *operator->() const { return &current_; }

        iterator &operator++() {
            find_next();
            return *this;
        }

        void operator++(int) { ++(*this); }

        friend bool operator==(const iterator &lhs, std::default_sentinel_t) { return lhs.done_; }
        friend bool operator==(std::default_sentinel_t, const iterator &rhs) { return rhs.done_; }

      private:
        void fail(status_code status) {
            view_->status_ = status;
            done_          = true;
        }

        void find_next() {
            if (done_) {
                return;
            }

            detail::cbor_tag_event<iterator_t> event{};
            while (walker_.next_tag(event)) {
                // Filter each tag in traversal order, including those in a
                // chain whose endpoint has already been validated.
                const bool rejected = !std::invoke(view_->predicate_, event.tag);
                if (remaining_chain_tags_ != 0) {
                    --remaining_chain_tags_;
                } else if (rejected) {
                    continue;
                } else if (!scan_payload(event.payload_begin)) {
                    return;
                }

                if (remaining_chain_tags_ == 0 && !has_tags_in_containers_) {
                    walker_.finish_tag(chain_end_);
                }
                if (!rejected) {
                    current_ = match_type{event.tag, event.payload_begin, chain_end_};
                    return;
                }
            }

            view_->status_ = walker_.status();
            done_          = true;
        }

        bool scan_payload(iterator_t cursor) {
            // Only a leading chain of tag headers shares this payload end.
            // Any other tag has an array or map between it and the chain.
            has_tags_in_containers_ = false;
            auto observe_tag        = [this](std::size_t depth, const detail::cbor_item_header &) {
                if (depth == remaining_chain_tags_) {
                    ++remaining_chain_tags_;
                } else {
                    has_tags_in_containers_ = true;
                }
                return status_code::success;
            };

            detail::cbor_item_skipper<max_stack_depth> scan;
            auto                                       status = status_code::success;
            if (!scan.resume(cursor, walker_.end(), status, walker_.stack_depth(), observe_tag)) {
                fail(status);
                return false;
            }
            chain_end_ = cursor;
            return true;
        }

        static constexpr std::size_t                          max_stack_depth = 256;
        tag_view                                             *view_{};
        detail::cbor_item_walker<max_stack_depth, iterator_t> walker_{};
        match_type                                            current_{};
        iterator_t                                            chain_end_{};
        std::size_t                                           remaining_chain_tags_{};
        bool                                                  has_tags_in_containers_{};
        bool                                                  done_{};
    };

    constexpr tag_view(buffer_type buffer, Predicate predicate) : buffer_(std::move(buffer)), predicate_(std::move(predicate)) {}

    iterator begin() {
        status_ = status_code::success;
        return iterator{this};
    }
    std::default_sentinel_t end() const noexcept { return {}; }

    [[nodiscard]] status_code status() const noexcept { return status_; }
    [[nodiscard]] bool        failed() const noexcept { return status_ != status_code::success; }

  private:
    buffer_type buffer_;
    Predicate   predicate_;
    status_code status_{status_code::success};

    friend class iterator;
};

template <std::uint64_t... Tags, detail::LazyTagViewableBuffer Buffer> [[nodiscard]] auto find_tags(Buffer &buffer) {
    auto view = std::views::all(buffer);
    return tag_view<decltype(view), detail::static_tag_filter<Tags...>>{std::move(view), {}};
}

template <std::uint64_t... Tags, CborInputBuffer Buffer>
auto find_tags(Buffer &&buffer)
    requires(!std::is_lvalue_reference_v<Buffer>)
= delete;

template <detail::LazyTagViewableBuffer Buffer, typename Predicate> [[nodiscard]] auto find_tags(Buffer &buffer, Predicate predicate) {
    auto view = std::views::all(buffer);
    return tag_view<decltype(view), std::remove_cvref_t<Predicate>>{std::move(view), std::forward<Predicate>(predicate)};
}

template <CborInputBuffer Buffer, typename Predicate>
auto find_tags(Buffer &&buffer, Predicate &&predicate)
    requires(!std::is_lvalue_reference_v<Buffer>)
= delete;

} // namespace cbor::tags
