#pragma once

#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_reflection_config.h"
#include "cbor_tags/cbor_reflection_count.h"
#include "cbor_tags/detail/cbor_reflection_tuple.h"

#include <cstddef>
#include <limits>
#include <tuple>
#include <type_traits>
#include <utility>

#if CBOR_TAGS_HAS_STD_REFLECTION

namespace cbor::tags::detail {
constexpr std::size_t MAX_REFLECTION_MEMBERS = std::numeric_limits<std::size_t>::max() - 1;

template <typename T> consteval auto aggregate_member_count() {
    return std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::current()).size();
}

template <typename T, std::size_t I> consteval std::meta::info aggregate_member() {
    return std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::current())[I];
}

template <typename T, std::size_t I> consteval auto aggregate_member_name() { return std::meta::identifier_of(aggregate_member<T, I>()); }

template <bool CheckNoexcept, typename T, std::size_t... Is> constexpr auto aggregate_fields_impl(T &&object, std::index_sequence<Is...>) {
    using type = std::remove_cvref_t<T>;
    static_assert((!std::meta::is_bit_field(aggregate_member<type, Is>()) && ...), "Automatic reflection does not support bit-fields");
    return detail::forward_fields<CheckNoexcept, T, decltype(object.[:aggregate_member<type, Is>():])...>(
        object.[:aggregate_member<type, Is>():]...);
}

template <bool CheckNoexcept, typename T> constexpr auto aggregate_fields(T &&object) {
    using type = std::remove_cvref_t<T>;
    static_assert(IsAggregate<type>, "Type must be an aggregate");
    constexpr auto member_count = aggregate_member_count<type>();
    return detail::aggregate_fields_impl<CheckNoexcept>(std::forward<T>(object), std::make_index_sequence<member_count>{});
}

} // namespace cbor::tags::detail

#include "cbor_tags/cbor_reflection_named.h"

#endif
