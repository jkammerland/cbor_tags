#pragma once

#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_reflection_config.h"
#include "cbor_tags/cbor_reflection_count.h"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace cbor::tags::detail {

template <typename T> struct is_owning_float_array : std::false_type {};
template <typename T, std::size_t N>
struct is_owning_float_array<std::array<T, N>> : std::bool_constant<std::same_as<T, float> || std::same_as<T, double>> {};
template <typename T>
struct is_owning_float_array<std::vector<T>> : std::bool_constant<std::same_as<T, float> || std::same_as<T, double>> {};

template <typename T>
concept AppendableContainer = requires {
    typename T::value_type;
    typename T::size_type;
};

template <typename T>
concept AppendReservable = HasReserve<T> && requires(const T &value) {
    { value.size() } -> std::convertible_to<typename T::size_type>;
};

template <typename T, bool IsArray = IsFixedArray<T>>
    requires AppendableContainer<T>
struct appender;

template <typename Value, typename Container> constexpr bool uses_container_allocator_for() {
    if constexpr (HasAllocator<Container>) {
        using allocator_type = decltype(std::declval<Container &>().get_allocator());
        return std::uses_allocator_v<Value, allocator_type>;
    } else {
        return false;
    }
}

template <typename Value, typename Container> constexpr bool uses_optional_value_container_allocator_for() {
    using value_type = std::remove_cvref_t<Value>;
    if constexpr (is_optional_v<value_type>) {
        return uses_container_allocator_for<typename value_type::value_type, Container>();
    } else {
        return false;
    }
}

template <typename Value, typename Container> constexpr bool can_propagate_container_allocator_for() {
    return uses_container_allocator_for<Value, Container>() || uses_optional_value_container_allocator_for<Value, Container>();
}

template <typename Value, typename Container> constexpr Value make_decode_value_for(Container &container) {
    if constexpr (IsDynamicBoundedSizeWrapper<Value>) {
        static_assert(
            always_false<Value>::value,
            "dynamic_bounded_size requires a preconfigured decode destination; generic container decoding cannot create its bounds");
    } else if constexpr (uses_container_allocator_for<Value, Container>()) {
        return std::make_from_tuple<Value>(std::uses_allocator_construction_args<Value>(container.get_allocator()));
    } else if constexpr (uses_optional_value_container_allocator_for<Value, Container>()) {
        using value_type = std::remove_cvref_t<Value>;
        return std::make_from_tuple<Value>(std::tuple_cat(
            std::tuple{std::in_place}, std::uses_allocator_construction_args<typename value_type::value_type>(container.get_allocator())));
    } else {
        return Value{};
    }
}

template <typename Value, typename Optional> constexpr Value make_decode_value_for_optional(Optional &optional) {
    if constexpr (IsDynamicBoundedSizeWrapper<Value>) {
        static_assert(
            always_false<Value>::value,
            "dynamic_bounded_size requires a preconfigured decode destination; generic optional decoding cannot create its bounds");
    } else if constexpr (HasAllocator<Value>) {
        if (optional) {
            return std::make_from_tuple<Value>(std::uses_allocator_construction_args<Value>(optional->get_allocator()));
        }
    }
    return Value{};
}

template <typename Container, typename Pair>
concept AssignableInsertOrAssignMap = IsMap<Container> && IsPairLike<Pair> && requires(Container &container, Pair &&value) {
    requires std::assignable_from<typename Container::mapped_type &, decltype(pair_second(std::forward<Pair>(value)))>;
    container.insert_or_assign(pair_first(std::forward<Pair>(value)), pair_second(std::forward<Pair>(value)));
};

template <typename T> struct append_cursor {};

template <typename T>
    requires requires(T &container, typename T::value_type value) {
        container.before_begin();
        container.insert_after(container.before_begin(), std::move(value));
    }
struct append_cursor<T> {
    std::optional<decltype(std::declval<T &>().before_begin())> tail;
};

template <typename T> struct appender<T, false> : append_cursor<T> {
    using value_type = T::value_type;

    template <bool Geometric = false>
        requires(!Geometric ||
                 requires(T &container) {
                     { container.capacity() } -> std::convertible_to<typename T::size_type>;
                 })
    constexpr void reserve_for_append(T &container, std::uint64_t additional_size) const {
        if constexpr (AppendReservable<T>) {
            using size_type = typename T::size_type;

            const auto current_size = container.size();
            const auto maximum_size = [&]() {
                if constexpr (has_max_size) {
                    return container.max_size();
                } else {
                    return std::numeric_limits<size_type>::max();
                }
            }();

            if (std::cmp_greater(current_size, maximum_size) || std::cmp_greater(additional_size, maximum_size - current_size)) {
                throw std::length_error("CBOR string length exceeds target container max_size");
            }

            auto required_size = static_cast<size_type>(current_size + static_cast<size_type>(additional_size));
            if constexpr (Geometric) {
                // Each indefinite child has a known size, but many small children
                // must retain geometric growth instead of reallocating per child.
                const auto capacity = std::min<size_type>(container.capacity(), maximum_size);
                if (required_size <= capacity)
                    return;
                const size_type grown_size =
                    capacity > maximum_size - capacity ? static_cast<size_type>(maximum_size) : static_cast<size_type>(capacity + capacity);
                required_size = std::max(required_size, grown_size);
            }
            container.reserve(required_size);
        }
    }

    constexpr void operator()(T &container, const value_type &value)
        requires(!IsMap<T>)
    {
        append_value(container, value);
    }

    constexpr void operator()(T &container, value_type &&value)
        requires(!IsMap<T>)
    {
        append_value(container, std::move(value));
    }

    template <typename Pair>
        requires IsMap<T> && IsPairLike<Pair>
    constexpr void operator()(T &container, Pair &&value) {
        if constexpr (AssignableInsertOrAssignMap<T, Pair>) {
            container.insert_or_assign(pair_first(std::forward<Pair>(value)), pair_second(std::forward<Pair>(value)));
        } else {
            container.insert(std::forward<Pair>(value));
        }
    }

    template <typename... Ts> constexpr void multi_append(T &container, Ts &&...values) {
        static_assert(sizeof...(Ts) > 1, "multi_append requires at least 2 arguments, use operator() for single values");
        constexpr bool all_1_byte = ((sizeof(Ts) == 1) && ...);
        static_assert(all_1_byte, "multi_append requires all arguments to be 1 byte types");

        container.insert(container.end(), {std::forward<Ts>(values)...});
    }

    constexpr void operator()(T &container, std::span<const std::byte> values)
        requires IsCborBufferByte<value_type>
    {
        if (values.empty()) {
            return;
        }
        const auto *first = reinterpret_cast<const value_type *>(values.data());
        const auto *last  = reinterpret_cast<const value_type *>(values.data() + values.size());
        if constexpr (can_insert_byte_range) {
            container.insert(container.end(), first, last);
        } else {
            for (const auto value : values) {
                append_value(container, static_cast<value_type>(value));
            }
        }
    }
    constexpr void operator()(T &container, std::string_view value)
        requires IsCborBufferByte<value_type>
    {
        if (value.empty()) {
            return;
        }
        container.insert(container.end(), reinterpret_cast<const value_type *>(value.data()),
                         reinterpret_cast<const value_type *>(value.data() + value.size()));
    }

  private:
    // A destination can grant the appender access to private insertion and capacity operations.
    static constexpr bool has_max_size = requires(T &container) { container.max_size(); };

    static constexpr bool can_insert_byte_range =
        requires(T &container, const value_type *first, const value_type *last) { container.insert(container.end(), first, last); };

    template <typename Value>
    static constexpr bool can_push_back = requires(T &container, Value &&value) { container.push_back(std::forward<Value>(value)); };

    template <typename Value>
    static constexpr bool can_insert = requires(T &container, Value &&value) { container.insert(std::forward<Value>(value)); };

    template <typename Value> constexpr void append_value(T &container, Value &&value) {
        if constexpr (can_push_back<Value>) {
            container.push_back(std::forward<Value>(value));
        } else if constexpr (can_insert<Value>) {
            container.insert(std::forward<Value>(value));
        } else {
            // Find the end of a prepopulated singly linked destination once.
            // Only the destination is traversed; the CBOR input is never prewalked.
            if (!this->tail) {
                this->tail = container.before_begin();
                for (auto it = container.begin(); it != container.end(); ++it) {
                    this->tail = it;
                }
            }
            this->tail = container.insert_after(*this->tail, std::forward<Value>(value));
        }
    }
};

template <typename T> struct appender<T, true> {
    using size_type  = T::size_type;
    using value_type = T::value_type;
    size_type head_{};

    constexpr void ensure_capacity(const T &container, size_type additional) const {
        if (additional == 0) {
            return;
        }
        if (head_ > container.size() || (container.size() - head_) < additional) {
            throw std::runtime_error("CBOR output buffer too small");
        }
    }

    // Byte operands need no reference identity. Values avoid addressable
    // temporaries when a scalar writer is emitted as a separate function.
    template <typename... Ts> constexpr void multi_append(T &container, Ts... values) {
        static_assert(sizeof...(Ts) > 1, "multi_append requires at least 2 arguments, use operator() for single values");
        constexpr bool all_1_byte = ((sizeof(Ts) == 1) && ...);
        static_assert(all_1_byte, "multi_append requires all arguments to be 1 byte types");
        ensure_capacity(container, static_cast<size_type>(sizeof...(Ts)));
        ((container[head_++] = values), ...);
    }

    constexpr void operator()(T &container, value_type value) {
        ensure_capacity(container, 1);
        container[head_++] = value;
    }
    constexpr void operator()(T &container, std::span<const std::byte> values)
        requires IsCborBufferByte<value_type>
    {
        if (values.empty()) {
            return;
        }
        ensure_capacity(container, static_cast<size_type>(values.size()));
        std::memcpy(container.data() + head_, reinterpret_cast<const value_type *>(values.data()), values.size());
        head_ += values.size();
    }
    constexpr void operator()(T &container, std::string_view value)
        requires IsCborBufferByte<value_type>
    {
        if (value.empty()) {
            return;
        }
        ensure_capacity(container, static_cast<size_type>(value.size()));
        std::memcpy(container.data() + head_, reinterpret_cast<const value_type *>(value.data()), value.size());
        head_ += value.size();
    }
};

template <typename OutputBuffer, typename R>
concept DirectlyInsertableByteRange =
    (!IsFixedArray<std::remove_cvref_t<OutputBuffer>>) && std::ranges::common_range<R> &&
    std::same_as<std::remove_cvref_t<std::ranges::range_reference_t<R>>, typename std::remove_cvref_t<OutputBuffer>::value_type> &&
    requires(OutputBuffer &output, R &&range) { output.insert(output.end(), std::ranges::begin(range), std::ranges::end(range)); };

template <std::ranges::contiguous_range R>
    requires std::ranges::sized_range<R> && ByteLikeRange<R>
[[nodiscard]] constexpr std::span<const std::byte> as_byte_span(R &&range) {
    auto values = std::span{std::ranges::data(range), static_cast<std::size_t>(std::ranges::size(range))};
    return std::as_bytes(values);
}

template <typename R>
concept ByteSpanProvider = requires(R &range) {
    { range.span() } -> std::same_as<std::span<const std::byte>>;
};

template <typename Encoder, typename R>
concept CanBorrowByteRange =
    requires(Encoder &enc, R &&range) { enc.appender_.append_borrowed(enc.data_, detail::as_byte_span(std::forward<R>(range))); };

template <typename Appender, typename OutputBuffer, typename R>
    requires ByteLikeRange<R>
constexpr void append_byte_range(Appender &appender, OutputBuffer &output, R &&range) {
    using output_byte = typename std::remove_cvref_t<OutputBuffer>::value_type;

    if constexpr (ByteSpanProvider<R>) {
        appender(output, range.span());
    } else if constexpr (std::ranges::contiguous_range<R> && std::ranges::sized_range<R>) {
        appender(output, as_byte_span(std::forward<R>(range)));
    } else if constexpr (DirectlyInsertableByteRange<OutputBuffer, R>) {
        output.insert(output.end(), std::ranges::begin(range), std::ranges::end(range));
    } else {
        for (auto &&byte : range) {
            appender(output, static_cast<output_byte>(byte));
        }
    }
}

template <typename T, bool IsContiguous = IsContiguous<T>>
    requires CborInputBuffer<T>
struct reader;

// A nested size_type alone says nothing about an unsized range's extent.
// Only a range with a size operation supplies the type for the cursor count.
template <typename T, bool IsSizedRange = std::ranges::sized_range<const std::remove_cvref_t<T>>> struct reader_size_type {
    using type = std::size_t;
};

template <typename T> struct reader_size_type<T, true> {
    using type = std::ranges::range_size_t<const std::remove_cvref_t<T>>;
};

template <typename T, typename Position>
concept HasRemainingInputSize = requires(const T &input, const Position &position) {
    { input.remaining_size(position) } -> std::convertible_to<std::size_t>;
};

// Only library-owned positions opt into these internal fast paths. User
// iterators may have unrelated members with the same operation names.
struct bulk_input_position_tag {};

template <typename Position>
concept BuiltinBulkInputPosition =
    requires { typename Position::bulk_input_tag; } && std::same_as<typename Position::bulk_input_tag, bulk_input_position_tag>;

template <typename Position>
concept HasBulkUnsignedRead = BuiltinBulkInputPosition<Position> && requires(Position &position, std::size_t count) {
    { position.read_unsigned(count) } -> std::same_as<std::uint64_t>;
};

template <typename Position>
concept HasBulkByteRead = BuiltinBulkInputPosition<Position> && requires(Position &position, std::span<std::byte> bytes) {
    { position.read_bytes(bytes) } -> std::same_as<std::size_t>;
};

template <typename T>
concept HasOutputPositionOffset = requires(const T &output) {
    { output.position().offset() } -> std::integral;
};

template <typename T>
concept HasOutputTotalSize = requires(const T &output) {
    { output.total_size() } -> std::integral;
};

template <typename T>
concept OutputByteSegmentRange = std::ranges::forward_range<const T> && requires(std::ranges::range_reference_t<const T> segment) {
    { segment.bytes() } -> std::same_as<std::span<const std::byte>>;
};

[[nodiscard]] constexpr auto negative_seek_magnitude(std::ptrdiff_t value) noexcept {
    using magnitude_type = std::make_unsigned_t<std::ptrdiff_t>;
    if (value == std::numeric_limits<std::ptrdiff_t>::min()) {
        return static_cast<magnitude_type>(std::numeric_limits<std::ptrdiff_t>::max()) + magnitude_type{1};
    }
    return static_cast<magnitude_type>(-value);
}

template <typename T> struct reader<T, true> {
    using size_type  = typename reader_size_type<T>::type;
    using value_type = std::byte;
    using iterator   = std::ranges::iterator_t<const T>;
    size_type position_{0};

    constexpr reader(const T &) {}

    constexpr size_type size(const T &container) const noexcept {
        if constexpr (std::ranges::sized_range<const T>) {
            return static_cast<size_type>(std::ranges::size(container));
        } else {
            return static_cast<size_type>(std::ranges::distance(container));
        }
    }

    constexpr bool empty(const T &container) const noexcept { return position_ >= size(container); }
    constexpr bool empty(const T &container, size_type offset) const noexcept {
        const auto range_size = size(container);
        return position_ >= range_size || offset >= (range_size - position_);
    }
    constexpr value_type read(const T &container) noexcept {
        auto result = static_cast<value_type>(std::ranges::data(container)[position_]);
        ++position_;
        return result;
    }
    constexpr value_type read(const T &container, size_type offset) noexcept {
        return static_cast<value_type>(std::ranges::data(container)[position_ + offset]);
    }

    constexpr void seek(std::ptrdiff_t i) {
        if (i >= 0) {
            position_ += static_cast<size_type>(i);
        } else {
            const auto amount = negative_seek_magnitude(i);
            if (std::cmp_greater(amount, position_)) {
                throw std::runtime_error("CBOR input seek before begin");
            }
            position_ -= static_cast<size_type>(amount);
        }
    }
};

template <typename T> struct reader<T, false> {
    using size_type  = typename reader_size_type<T>::type;
    using value_type = std::byte;
    using iterator   = std::ranges::iterator_t<const T>;
    iterator  position_;
    size_type current_offset_{0};
    constexpr reader(const T &container) : position_(std::ranges::begin(container)) {}

    // Does not have random access so need to use iterator
    constexpr bool empty(const T &container) const {
        // Logical sources can answer availability without rebinding an iterator.
        if constexpr (HasRemainingInputSize<T, iterator>)
            return container.remaining_size(position_) == 0;
        else
            return position_ == std::ranges::end(container);
    }
    constexpr bool empty(const T &container, size_type offset) const {
        if constexpr (HasRemainingInputSize<T, iterator>) {
            // A retained range may start after an already reclaimed prefix.
            return offset >= container.remaining_size(position_);
        } else if constexpr (std::ranges::sized_range<const T>) {
            const auto range_size = static_cast<size_type>(std::ranges::size(container));
            return current_offset_ >= range_size || offset >= (range_size - current_offset_);
        }

        auto it = position_;
        for (size_type i = 0; i <= offset; ++i) {
            if (it == std::ranges::end(container)) {
                return true;
            }
            ++it;
        }
        return false;
    }
    constexpr value_type read(const T &) {
        auto result = static_cast<value_type>(*position_);
        ++position_;
        ++current_offset_;
        return result;
    }

    // Built-in segmented sources can traverse a scalar payload without
    // reconstructing an indexed inner iterator for every byte.
    constexpr std::uint64_t read_unsigned(const T &, std::size_t count)
        requires HasBulkUnsignedRead<iterator>
    {
        const auto value = position_.read_unsigned(count);
        current_offset_ += count;
        return value;
    }

    constexpr value_type read(const T &, size_type offset) {
        auto it = position_;
        std::advance(it, static_cast<std::ptrdiff_t>(offset));
        return static_cast<value_type>(*it);
    }

    constexpr void seek(std::ptrdiff_t i) {
        if (i < 0) {
            const auto amount = negative_seek_magnitude(i);
            if (std::cmp_greater(amount, current_offset_)) {
                throw std::runtime_error("CBOR input seek before begin");
            }
        }
        position_ = std::next(position_, i);
        if (i >= 0) {
            current_offset_ += static_cast<size_type>(i);
        } else {
            current_offset_ -= static_cast<size_type>(negative_seek_magnitude(i));
        }
    }
};

template <typename Tuple> constexpr auto tuple_tail(Tuple &&tuple) {
    return std::apply([](auto &&, auto &&...tail) { return std::forward_as_tuple(std::forward<decltype(tail)>(tail)...); },
                      std::forward<Tuple>(tuple));
}

// A suspended group must keep references to the original fields, including
// when the caller supplied a tuple of values.
template <typename Tuple> constexpr auto tuple_references(Tuple &value) {
    return std::apply([](auto &...field) { return std::tie(field...); }, value);
}

// Implicit wrapping counts payload fields only. An explicit wrap_as_array
// always supplies its own header, including for zero or one field.
constexpr bool group_has_array_header(std::size_t count) { return count > 1; }

// Inline constants and external tag functions contribute no reflected field.
template <typename Record> inline constexpr bool aggregate_has_tag_field = HasTagMember<Record> && !HasInlineTag<Record>;

template <typename Record, typename Tuple> constexpr decltype(auto) aggregate_payload(Tuple &fields) {
    check_class_tag_sources<Record>();

    if constexpr (aggregate_has_tag_field<Record>)
        return detail::tuple_tail(fields);
    else
        return (fields);
}

template <typename T, typename ThisPtr> constexpr T &underlying(ThisPtr this_ptr) { return static_cast<T &>(*this_ptr); }

template <typename Encoder, typename C> inline constexpr auto adl_indirect_encode(Encoder &enc, const C &c) { return encode(enc, c); }
template <typename Decoder, typename C> inline constexpr auto adl_indirect_decode(Decoder &dec, C &&c) {
    return decode(dec, std::forward<C>(c));
}

template <typename T> inline constexpr auto get_major_6_tag_from_tuple(const T &t) {
    if constexpr (HasDynamicTag<T> || HasStaticTag<T>) {
        return std::get<0>(t);
    }
}

// Explicit tag wrappers retain their dispatch; other admitted metadata names a tag number.
template <typename T> inline constexpr bool is_customization_tag_wrapper_v = is_static_tag_t<T>::value || is_dynamic_tag_t<T>;

template <typename T> static constexpr auto get_major_6_tag_from_class(const T &t) {
    check_class_tag_sources<T>();

    if constexpr (HasTagMember<T>) {
        return Access::cbor_tag(t);
    } else if constexpr (HasTagNonConstructible<T>) {
        return cbor_tag<T>();
    } else if constexpr (HasTagFreeFunction<T>) {
        return cbor_tag(t);
    } else {
        return -1;
    }
}

// Preserve the lvalue of a stored tag. Metadata supplies a temporary wrapper
// so ordinary and resumable decoders use the same expected tag and dispatch.
template <typename Record, typename Tuple> constexpr decltype(auto) aggregate_tag(const Record &value, Tuple &fields) {
    check_class_tag_sources<Record>();

    if constexpr (aggregate_has_tag_field<Record>) {
        static_assert(IsTag<std::remove_cvref_t<decltype(std::get<0>(fields))>>, "Tag must be first element of tuple");
        return std::get<0>(fields);
    } else if constexpr (HasInlineTag<Record>) {
        return static_tag<Record::cbor_tag>{};
    } else {
        auto tag = get_major_6_tag_from_class(value);
        if constexpr (is_customization_tag_wrapper_v<decltype(tag)>)
            return tag;
        else
            return dynamic_tag<std::uint64_t>{static_cast<std::uint64_t>(std::move(tag))};
    }
}

template <typename T> static constexpr auto get_major_6_tag_from_class() {
    check_class_tag_sources<T>();

    if constexpr (HasTagMember<T>) {
        return Access::cbor_tag<T>();
    } else if constexpr (HasTagNonConstructible<T>) {
        return cbor_tag<T>();
    } else if constexpr (HasTagFreeFunction<T>) {
        using tag_type = std::remove_cvref_t<decltype(cbor_tag(std::declval<const T &>()))>;
        if constexpr (is_static_tag_t<tag_type>::value) {
            return tag_type{};
        } else {
            return cbor_tag(T{});
        }
    } else {
        return -1;
    }
}

template <typename T> static constexpr auto get_tag_from_any() {
    check_class_tag_sources<T>();

    if constexpr (HasInlineTag<T> || is_static_tag_t<T>::value)
        return T::cbor_tag;
    else if constexpr (HasStaticTag<T> || HasDynamicTag<T>)
        return decltype(T::cbor_tag){};
    else if constexpr (IsTaggedTuple<T>) {
        using FirstTupleMemberType = std::remove_reference_t<decltype(std::get<0>(T{}))>;
        static_assert(is_static_tag_t<FirstTupleMemberType>::value || is_dynamic_tag_t<FirstTupleMemberType>,
                      "T must be a static or dynamic tag");
        return std::get<0>(T{}).cbor_tag;
    } else {
        return get_major_6_tag_from_class<T>();
    }
}

} // namespace cbor::tags::detail
