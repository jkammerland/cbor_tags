#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_detail.h"
#include "cbor_tags/detail/cbor_encode_error.h"
#include "cbor_tags/detail/cbor_raw_view_encoder.h"
#include "cbor_tags/detail/cbor_utf8.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace cbor::tags {

namespace detail {

template <typename R> struct segment_borrowable_byte_range : std::false_type {};
template <typename T, std::size_t Extent> struct segment_borrowable_byte_range<std::span<T, Extent>> : std::true_type {};
template <typename R> struct segment_borrowable_byte_range<std::ranges::ref_view<R>> : std::true_type {};

template <typename R> inline constexpr bool segment_borrowable_byte_range_v = segment_borrowable_byte_range<std::remove_cvref_t<R>>::value;

// Keep at most one lookahead byte so even a single-pass source is read once
// when a text chunk ends early or its output suspends.
template <typename Byte, typename R> class string_range_chunks {
    static constexpr std::size_t max_utf8_width = 4;

    std::ranges::iterator_t<R> current_;
    std::ranges::sentinel_t<R> end_;
    std::size_t                chunk_size_;
    bool                       text_;
    std::optional<Byte>        pending_;

  public:
    std::vector<Byte> bytes;

    constexpr string_range_chunks(R &range, std::size_t chunk_size, std::byte major)
        : current_(std::ranges::begin(range)), end_(std::ranges::end(range)), chunk_size_(chunk_size), text_(major == std::byte{0x60}) {
        bytes.reserve(text_ ? std::max(chunk_size, max_utf8_width) : chunk_size);
    }

    constexpr bool next() {
        bytes.clear();
        auto limit = chunk_size_;
        while (bytes.size() < limit) {
            if (!pending_) {
                if (current_ == end_)
                    break;
                pending_ = static_cast<Byte>(*current_);
                ++current_;
            }

            // Only a lead byte near the boundary can start a sequence that
            // won't fit. A code point larger than the target gets its own chunk.
            if (text_ && limit - bytes.size() < max_utf8_width) {
                const auto width = utf8_sequence_length(utf8_byte(*pending_));
                if (bytes.empty())
                    limit = std::max(limit, width);
                else if (width > limit - bytes.size())
                    break;
            }

            bytes.push_back(*pending_);
            pending_.reset();
        }
        return !bytes.empty();
    }
};

} // namespace detail

// Public construction supports composition of codec mixins.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename T> struct cbor_range_encoder : detail::cbor_raw_view_encoder<T> {
    using detail::cbor_raw_view_encoder<T>::encode;
    using detail::cbor_raw_view_encoder<T>::encode_encoded_view;

    template <typename Byte> static constexpr auto output_byte(Byte value) { return static_cast<typename T::byte_type>(value); }

  private:
    struct container_range_markers {
        std::byte definite_major;
        std::byte indefinite_start;
    };

    struct string_range_markers {
        std::byte   definite_major;
        std::byte   indefinite_start;
        const char *zero_chunk_message;
    };

    template <typename R, typename WriteItem>
    constexpr void encode_container_range(R &&range, container_range_markers markers, WriteItem &&write_item) {
        auto &enc = detail::underlying<T>(this);
        if constexpr (std::ranges::sized_range<R>) {
            enc.encode_major_and_size(static_cast<std::uint64_t>(std::ranges::size(range)),
                                      static_cast<typename T::byte_type>(markers.definite_major));
        } else {
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(markers.indefinite_start));
        }

        for (auto &&item : range) {
            write_item(enc, std::forward<decltype(item)>(item));
        }

        if constexpr (!std::ranges::sized_range<R>) {
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(0xFF));
        }
    }

    template <typename R, typename Item> constexpr void encode_array_range_item(Item &&item) {
        auto &enc = detail::underlying<T>(this);
        if constexpr (detail::CborRangeComponent<Item>) {
            enc.encode(std::forward<Item>(item));
        } else {
            using value_type = std::ranges::range_value_t<std::remove_reference_t<R>>;
            static_assert(detail::MaterializableCborRangeComponent<Item, value_type>);
            enc.encode(static_cast<value_type>(std::forward<Item>(item)));
        }
    }

    template <typename R> constexpr void append_string_payload(R &&range) {
        auto &enc = detail::underlying<T>(this);
        if constexpr (detail::segment_borrowable_byte_range_v<R> && std::ranges::contiguous_range<R> && std::ranges::sized_range<R> &&
                      requires { enc.appender_.append_borrowed(enc.data_, detail::as_byte_span(std::forward<R>(range))); }) {
            enc.appender_.append_borrowed(enc.data_, detail::as_byte_span(std::forward<R>(range)));
        } else {
            detail::append_byte_range(enc.appender_, enc.data_, std::forward<R>(range));
        }
    }

    template <typename R> constexpr void encode_string_range(R &&range, std::size_t chunk_size, string_range_markers markers) {
        auto &enc = detail::underlying<T>(this);
        if (chunk_size == 0) {
            throw std::runtime_error(markers.zero_chunk_message);
        }
        if constexpr (std::ranges::sized_range<R>) {
            enc.encode_major_and_size(static_cast<std::uint64_t>(std::ranges::size(range)),
                                      static_cast<typename T::byte_type>(markers.definite_major));
            append_string_payload(range);
        } else {
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(markers.indefinite_start));
            detail::string_range_chunks<typename T::byte_type, R> chunks{range, chunk_size, markers.definite_major};
            while (chunks.next()) {
                enc.encode_major_and_size(static_cast<std::uint64_t>(chunks.bytes.size()),
                                          static_cast<typename T::byte_type>(markers.definite_major));
                append_string_payload(chunks.bytes);
            }
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(0xFF));
        }
    }

    template <std::ranges::sized_range R> constexpr void require_bounded_range_size(R &&range, std::size_t min, std::size_t max) {
        const auto size = std::ranges::size(range);
        if (std::cmp_greater(size, std::numeric_limits<std::uint64_t>::max())) {
            throw detail::encode_status_exception{status_code::size_limit_exceeded};
        }
        if (detail::bounded_size_status(static_cast<std::uint64_t>(size), min, max) != status_code::success) {
            throw detail::encode_status_exception{status_code::size_limit_exceeded};
        }
    }

  public:
    template <typename R> constexpr void encode_array_range(R &&range) {
        auto *self = this;
        encode_container_range(
            std::forward<R>(range),
            container_range_markers{.definite_major = std::byte{0x80}, .indefinite_start = get_indefinite_start<as_indefinite_array>()},
            [self]<typename Enc, typename Item>(Enc &, Item &&item) {
                self->template encode_array_range_item<R>(std::forward<Item>(item));
            });
    }

    template <typename R> constexpr void encode(array_range<R> &value) { encode_array_range(value.range_); }
    template <typename R> constexpr void encode(array_range<R> &&value) { encode_array_range(value.range_); }
    template <typename R>
        requires std::ranges::range<const R>
    constexpr void encode(const array_range<R> &value) {
        encode_array_range(value.range_);
    }

    template <typename R> constexpr void encode_map_range(R &&range) {
        encode_container_range(
            std::forward<R>(range),
            container_range_markers{.definite_major = std::byte{0xA0}, .indefinite_start = get_indefinite_start<as_indefinite_map>()},
            [](auto &enc, auto &&entry) {
                enc.encode(detail::pair_first(entry));
                enc.encode(detail::pair_second(entry));
            });
    }

    template <typename R> constexpr void encode(map_range<R> &value) { encode_map_range(value.range_); }
    template <typename R> constexpr void encode(map_range<R> &&value) { encode_map_range(value.range_); }
    template <typename R>
        requires std::ranges::range<const R>
    constexpr void encode(const map_range<R> &value) {
        encode_map_range(value.range_);
    }

    template <typename R> constexpr void encode_bstr_range(R &&range, std::size_t chunk_size) {
        encode_string_range(std::forward<R>(range), chunk_size,
                            string_range_markers{.definite_major     = std::byte{0x40},
                                                 .indefinite_start   = get_indefinite_start<as_indefinite_byte_string>(),
                                                 .zero_chunk_message = "CBOR byte string chunk size must be greater than zero"});
    }

    template <typename R> constexpr void encode(bstr_range<R> &value) { encode_bstr_range(value.range_, value.chunk_size_); }
    template <typename R> constexpr void encode(bstr_range<R> &&value) { encode_bstr_range(value.range_, value.chunk_size_); }
    template <typename R>
        requires std::ranges::range<const R>
    constexpr void encode(const bstr_range<R> &value) {
        encode_bstr_range(value.range_, value.chunk_size_);
    }

    template <typename R> constexpr void encode_tstr_range(R &&range, std::size_t chunk_size) {
        encode_string_range(std::forward<R>(range), chunk_size,
                            string_range_markers{.definite_major     = std::byte{0x60},
                                                 .indefinite_start   = get_indefinite_start<as_indefinite_text_string>(),
                                                 .zero_chunk_message = "CBOR text string chunk size must be greater than zero"});
    }

    template <typename R> constexpr void encode(tstr_range<R> &value) { encode_tstr_range(value.range_, value.chunk_size_); }
    template <typename R> constexpr void encode(tstr_range<R> &&value) { encode_tstr_range(value.range_, value.chunk_size_); }
    template <typename R>
        requires std::ranges::range<const R>
    constexpr void encode(const tstr_range<R> &value) {
        encode_tstr_range(value.range_, value.chunk_size_);
    }

    template <detail::SizedExplicitRangeWrapper RangeWrapper, std::size_t Min, std::size_t Max>
    constexpr void encode(bounded_size<RangeWrapper, Min, Max> &value) {
        encode_bounded_explicit_range(value, Min, Max);
    }

    template <detail::ConstSizedExplicitRangeWrapper RangeWrapper, std::size_t Min, std::size_t Max>
    constexpr void encode(const bounded_size<RangeWrapper, Min, Max> &value) {
        encode_bounded_explicit_range(value, Min, Max);
    }

    template <detail::SizedExplicitRangeWrapper RangeWrapper, std::size_t Min, std::size_t Max>
    constexpr void encode(bounded_size<RangeWrapper, Min, Max> &&value) {
        encode_bounded_explicit_range(value, Min, Max);
    }

    template <detail::SizedExplicitRangeWrapper RangeWrapper> constexpr void encode(dynamic_bounded_size<RangeWrapper> &value) {
        encode_bounded_explicit_range(value, value.min_size(), value.max_size());
    }

    template <detail::ConstSizedExplicitRangeWrapper RangeWrapper> constexpr void encode(const dynamic_bounded_size<RangeWrapper> &value) {
        encode_bounded_explicit_range(value, value.min_size(), value.max_size());
    }

    template <detail::SizedExplicitRangeWrapper RangeWrapper> constexpr void encode(dynamic_bounded_size<RangeWrapper> &&value) {
        encode_bounded_explicit_range(value, value.min_size(), value.max_size());
    }

  private:
    template <typename B> constexpr void encode_bounded_explicit_range(B &value, std::size_t min, std::size_t max) {
        auto &&wrapped = value.value();
        require_bounded_range_size(wrapped.range_, min, max);
        encode(wrapped);
    }
};

} // namespace cbor::tags
