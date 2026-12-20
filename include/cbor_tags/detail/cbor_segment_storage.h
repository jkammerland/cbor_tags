#pragma once

#include "cbor_tags/cbor_concepts.h"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <utility>

namespace cbor::tags {
enum class byte_segment_kind : std::uint8_t;
}

namespace cbor::tags::detail {

template <typename T>
concept ByteSegment = requires(const T &segment) {
    { segment.kind() } -> std::same_as<byte_segment_kind>;
    { segment.is_owned() } -> std::convertible_to<bool>;
    { segment.is_borrowed() } -> std::convertible_to<bool>;
    { segment.bytes() } -> std::same_as<std::span<const std::byte>>;
    { segment.data() } -> std::same_as<const std::byte *>;
    { segment.size() } -> std::convertible_to<std::size_t>;
    { segment.empty() } -> std::convertible_to<bool>;
};

template <typename T>
concept ByteSegmentStorage = requires(T storage, std::span<const std::byte> bytes) {
    typename T::segment_type;
    typename T::container_type;
    requires ByteSegment<typename T::segment_type>;
    typename T::container_type::const_iterator;
    typename T::container_type::const_reference;
    { storage.make_container() } -> std::same_as<typename T::container_type>;
    { storage.make_owned(bytes) } -> std::same_as<typename T::segment_type>;
    { storage.make_borrowed(bytes) } -> std::same_as<typename T::segment_type>;
} && requires(typename T::container_type &segments, typename T::segment_type segment) {
    segments.push_back(std::move(segment));
    segments.begin();
    segments.end();
    segments.empty();
    segments.size();
    segments.back();
};

template <typename T>
concept ByteSegmentsOutputBuffer = CborSegmentOutputBuffer<T> && requires(T &segments, std::span<const std::byte> bytes) {
    { segments.size() } -> std::convertible_to<std::size_t>;
    segments.reserve_segments(std::size_t{});
    segments.append_owned(bytes);
    segments.append_borrowed(bytes);
};

template <typename Segments>
concept CanAppendOwnedSegment = requires(Segments &segments, std::span<const std::byte> bytes) { segments.append_owned_segment(bytes); };

template <ByteSegmentsOutputBuffer Segments> void append_owned_segment(Segments &segments, std::span<const std::byte> bytes) {
    if constexpr (CanAppendOwnedSegment<Segments>) {
        segments.append_owned_segment(bytes);
    } else {
        segments.append_owned(bytes);
    }
}

template <typename Segments> class byte_segment_byte_iterator {
  public:
    using iterator_category = std::input_iterator_tag;
    using iterator_concept  = std::input_iterator_tag;
    using value_type        = std::byte;
    using difference_type   = std::ptrdiff_t;

    byte_segment_byte_iterator() = default;
    byte_segment_byte_iterator(typename Segments::const_iterator current, typename Segments::const_iterator end)
        : current_(current), end_(end) {
        skip_empty_segments();
    }

    [[nodiscard]] std::byte operator*() const noexcept { return current_->bytes()[offset_]; }

    byte_segment_byte_iterator &operator++() {
        ++offset_;
        if (offset_ == current_->size()) {
            ++current_;
            offset_ = 0;
            skip_empty_segments();
        }
        return *this;
    }

    void operator++(int) { ++(*this); }

    friend bool operator==(const byte_segment_byte_iterator &lhs, const byte_segment_byte_iterator &rhs) noexcept {
        return lhs.current_ == rhs.current_ && (lhs.current_ == lhs.end_ || lhs.offset_ == rhs.offset_);
    }

    friend bool operator!=(const byte_segment_byte_iterator &lhs, const byte_segment_byte_iterator &rhs) noexcept { return !(lhs == rhs); }

  private:
    void skip_empty_segments() noexcept {
        while (current_ != end_ && current_->empty()) {
            ++current_;
        }
    }

    typename Segments::const_iterator current_{};
    typename Segments::const_iterator end_{};
    std::size_t                       offset_{};
};

} // namespace cbor::tags::detail
