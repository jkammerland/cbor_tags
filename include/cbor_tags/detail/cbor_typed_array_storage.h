#pragma once

#include "cbor_tags/detail/cbor_typed_array_range.h"
#include "cbor_tags/rfc8746/types.h"

#include <concepts>
#include <cstdint>
#include <functional>
#include <ranges>
#include <span>
#include <type_traits>
#include <utility>

namespace cbor::tags::rfc8746::detail {

template <typename R, typed_array_byte_order ByteOrder>
concept TypedArrayRangeFor = tags::detail::TypedArraySequenceRange<R> && IsTypedArrayElementFor<std::ranges::range_value_t<R>, ByteOrder> &&
                             (std::same_as<std::ranges::range_reference_t<R>, std::ranges::range_value_t<R> &> ||
                              std::same_as<std::ranges::range_reference_t<R>, const std::ranges::range_value_t<R> &>);

template <typename R>
concept TypedArrayConstEquivalentRange =
    std::ranges::forward_range<const R> && std::same_as<std::ranges::range_reference_t<R>, std::ranges::range_reference_t<const R>> &&
    (std::ranges::contiguous_range<R> == std::ranges::contiguous_range<const R>) &&
    (std::ranges::sized_range<R> == std::ranges::sized_range<const R>);

// Simple descriptors and reference bindings remain usable in constant expressions.
template <typename Storage, bool Mutable = !std::is_reference_v<Storage> && !std::is_const_v<Storage> &&
                                           (!TypedArrayConstEquivalentRange<Storage> || tags::detail::TypedArrayAppendableRange<Storage>)>
class typed_array_range_storage {
  public:
    constexpr explicit typed_array_range_storage(Storage values) noexcept(std::is_nothrow_constructible_v<Storage, Storage &&>)
        : values_(std::forward<Storage>(values)) {}

    [[nodiscard]] constexpr decltype(auto) get() noexcept {
        if constexpr (std::is_reference_v<Storage>) {
            return values_.get();
        } else {
            return (values_);
        }
    }

    [[nodiscard]] constexpr decltype(auto) get() const noexcept {
        if constexpr (std::is_reference_v<Storage>) {
            return values_.get();
        } else {
            return (values_);
        }
    }

  private:
    using stored_type = std::conditional_t<std::is_reference_v<Storage>, std::reference_wrapper<std::remove_reference_t<Storage>>, Storage>;
    stored_type values_;
};

// Stateful iteration, changed const capabilities, and growable views need mutable
// descriptor access while preserving the selected borrowed-element constness.
template <typename Storage> class typed_array_range_storage<Storage, true> {
  public:
    constexpr explicit typed_array_range_storage(Storage values) noexcept(std::is_nothrow_constructible_v<Storage, Storage &&>)
        : values_(std::forward<Storage>(values)) {}

    [[nodiscard]] constexpr Storage &get() noexcept { return values_; }
    [[nodiscard]] constexpr Storage &get() const noexcept { return values_; }

  private:
    mutable Storage values_;
};

// Retain the sequence itself so decoding can reuse its storage and allocator.
// Borrowed view descriptors are stored by value; owning sequences by reference.
template <typename Storage, typed_array_byte_order ByteOrder> class typed_array_range_ref {
  public:
    using value_type                              = std::ranges::range_value_t<Storage>;
    using range_type                              = Storage;
    static constexpr auto          byte_order     = ByteOrder;
    static constexpr std::uint64_t cbor_array_tag = typed_array_traits<value_type, ByteOrder>::tag;
    static constexpr std::uint64_t cbor_tag       = cbor_array_tag;

    constexpr explicit typed_array_range_ref(Storage values) noexcept(std::is_nothrow_constructible_v<Storage, Storage &&>)
        : values_(std::forward<Storage>(values)) {}

    [[nodiscard]] constexpr decltype(auto) values() noexcept { return values_.get(); }
    [[nodiscard]] constexpr decltype(auto) values() const noexcept { return values_.get(); }

    // Explicit read-only annotations keep the existing snapshot/lifetime rules.
    constexpr operator typed_array_ref<value_type, ByteOrder>() const
        requires(std::ranges::contiguous_range<Storage> && std::ranges::sized_range<Storage>)
    {
        return typed_array_ref<value_type, ByteOrder>{
            std::span<const value_type>{std::ranges::data(values()), std::ranges::size(values())}};
    }

  private:
    typed_array_range_storage<Storage> values_;
};

// A const span still exposes mutable elements. A view whose const iteration
// exposes const elements must retain that read-only boundary when copied.
template <typename R>
using typed_array_descriptor_t =
    std::conditional_t<std::is_const_v<std::remove_reference_t<R>> && !tags::detail::TypedArrayWritableRange<R>,
                       const std::remove_cvref_t<R>, std::remove_cvref_t<R>>;

template <typename R>
using typed_array_stored_range_t =
    std::conditional_t<std::ranges::view<std::remove_cvref_t<R>> && std::ranges::borrowed_range<std::remove_cvref_t<R>> &&
                           std::copy_constructible<std::remove_cvref_t<R>>,
                       typed_array_descriptor_t<R>, R>;

template <typed_array_byte_order ByteOrder, typename R> [[nodiscard]] constexpr auto make_typed_array_range_ref(R &&values) {
    using value_type = std::ranges::range_value_t<R>;
    if constexpr (!tags::detail::TypedArrayDestinationRange<R> && std::ranges::contiguous_range<R> && std::ranges::sized_range<R>) {
        return typed_array_ref<value_type, ByteOrder>{std::span<const value_type>{std::ranges::data(values), std::ranges::size(values)}};
    } else {
        return typed_array_range_ref<typed_array_stored_range_t<R>, ByteOrder>{std::forward<R>(values)};
    }
}

} // namespace cbor::tags::rfc8746::detail
