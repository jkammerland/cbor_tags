#pragma once

#include "cbor_tags/cbor_detail.h"
#include "cbor_tags/cbor_raw_views.h"

#include <concepts>
#include <ranges>
#include <span>
#include <type_traits>

namespace cbor::tags::detail {

template <typename Encoder, typename RawView>
concept CanBorrowViewSpan = ByteSpanProvider<const RawView> &&
                            requires(Encoder &enc, const RawView &value) { enc.appender_.append_borrowed(enc.data_, value.span()); };

template <typename Encoder, typename RawView>
concept HasEncodedCborItemObserver = requires(Encoder &enc, const RawView &value) {
    { enc.observe_encoded_cbor_item(value) } -> std::same_as<void>;
};

// Public construction supports composition of codec mixins.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename T> struct cbor_raw_view_encoder {
    template <typename RawView>
        requires IsEncodedItemView<RawView>
    constexpr void encode_encoded_view(const RawView &value) {
        auto &enc = underlying<T>(this);
        if constexpr (HasEncodedCborItemObserver<T, RawView>) {
            enc.observe_encoded_cbor_item(value);
        }

        using range_type = typename std::remove_cvref_t<RawView>::range_type;
        if constexpr (std::ranges::borrowed_range<range_type> && CanBorrowViewSpan<T, RawView>) {
            enc.appender_.append_borrowed(enc.data_, value.span());
        } else {
            append_byte_range(enc.appender_, enc.data_, value.bytes());
        }
    }

    template <typename R> constexpr void encode(const basic_encoded_item_view<R> &value) { encode_encoded_view(value); }
    template <typename R> constexpr void encode(const basic_encoded_array_view<R> &value) { encode_encoded_view(value); }
    template <typename R> constexpr void encode(const basic_encoded_map_view<R> &value) { encode_encoded_view(value); }
};

} // namespace cbor::tags::detail
