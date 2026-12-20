#pragma once

#include "cbor_tags/cbor_detail.h"
#include "cbor_tags/cbor_raw_views.h"
#include "cbor_tags/detail/cbor_segment_storage.h"

#include <array>
#include <concepts>
#include <cstddef>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>

namespace cbor::tags {
template <typename Storage>
    requires detail::ByteSegmentStorage<Storage>
class basic_byte_segments;
} // namespace cbor::tags

namespace cbor::tags::detail {

template <ByteSegmentStorage Storage> struct is_segment_output_buffer<basic_byte_segments<Storage>> : std::true_type {};

template <typename Storage> struct appender<basic_byte_segments<Storage>, false> {
    using value_type    = std::byte;
    using segments_type = basic_byte_segments<Storage>;

    void operator()(segments_type &segments, value_type value) { segments.append_owned(std::span<const std::byte>{&value, 1}); }

    template <typename... Ts> void multi_append(segments_type &segments, Ts &&...values) {
        static_assert(sizeof...(Ts) > 1, "multi_append requires at least 2 arguments, use operator() for single values");
        constexpr bool all_1_byte = ((sizeof(Ts) == 1) && ...);
        static_assert(all_1_byte, "multi_append requires all arguments to be 1 byte types");
        const std::array bytes{static_cast<value_type>(values)...};
        segments.append_owned(std::span<const std::byte>{bytes});
    }

    void operator()(segments_type &segments, std::span<const std::byte> values) { append_owned(segments, values); }

    void operator()(segments_type &segments, std::string_view value) {
        append_owned(segments, std::as_bytes(std::span{value.data(), value.size()}));
    }

    void append_owned(segments_type &segments, std::span<const std::byte> values) { segments.append_owned(values); }
    void append_borrowed(segments_type &segments, std::span<const std::byte> values) { segments.append_borrowed(values); }
};

template <typename Encoder, typename Bytes>
concept CanAppendSegments = requires(Encoder &enc, Bytes &bytes) {
    enc.appender_.append_borrowed(enc.data_, bytes);
    enc.appender_.append_owned(enc.data_, bytes);
};

template <typename Encoder, typename Segment> void append_segment_to_encoder(Encoder &enc, const Segment &segment) {
    const auto bytes = segment.bytes();
    if constexpr (CanAppendSegments<Encoder, decltype(bytes)>) {
        if (segment.is_borrowed()) {
            enc.appender_.append_borrowed(enc.data_, bytes);
        } else {
            enc.appender_.append_owned(enc.data_, bytes);
        }
    } else {
        append_byte_range(enc.appender_, enc.data_, bytes);
    }
}

template <typename Encoder, typename Storage> void append_segments_to_encoder(Encoder &enc, const basic_byte_segments<Storage> &segments) {
    for (const auto &segment : segments) {
        append_segment_to_encoder(enc, segment);
    }
}

template <typename T>
concept SpanBackedEncodedItemView =
    IsEncodedItemView<T> && requires { typename std::remove_cvref_t<T>::range_type; } &&
    std::ranges::contiguous_range<const typename std::remove_cvref_t<T>::range_type> &&
    std::ranges::sized_range<const typename std::remove_cvref_t<T>::range_type> && requires(const std::remove_cvref_t<T> &value) {
        { value.span() } -> std::same_as<std::span<const std::byte>>;
    };

template <typename T>
concept BorrowedSpanBackedEncodedItemView =
    SpanBackedEncodedItemView<T> && std::ranges::borrowed_range<typename std::remove_cvref_t<T>::range_type>;

template <CborAppendOutputBuffer OutputBuffer>
constexpr void append_segment_bytes(OutputBuffer &output, std::span<const std::byte> segment) {
    if (segment.empty()) {
        return;
    }
    using output_byte = typename std::remove_cvref_t<OutputBuffer>::value_type;
    output.insert(output.end(), reinterpret_cast<const output_byte *>(segment.data()),
                  reinterpret_cast<const output_byte *>(segment.data() + segment.size()));
}

} // namespace cbor::tags::detail
