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

#if CBOR_TAGS_HAS_BOOST_PFR_NAMES

namespace cbor::tags {

namespace detail {
constexpr std::size_t MAX_REFLECTION_MEMBERS = std::numeric_limits<std::size_t>::max() - 1;

template <typename T> consteval auto aggregate_member_count() { return boost::pfr::tuple_size_v<std::remove_cvref_t<T>>; }

template <typename T, std::size_t I> consteval auto aggregate_member_name() { return boost::pfr::get_name<I, std::remove_cvref_t<T>>(); }

template <typename T, std::size_t... Is> constexpr auto pfr_rvalue_fields(T &object, std::index_sequence<Is...>) noexcept {
    // PFR's rvalue get returns by value under noexcept. Defer the move to the tuple constructor.
    return std::forward_as_tuple(std::move(boost::pfr::get<Is>(object))...);
}

template <typename T> constexpr auto aggregate_fields(T &&object) noexcept {
    using type = std::remove_cvref_t<T>;
    static_assert(IsAggregate<type>, "Type must be an aggregate");

    if constexpr (std::is_lvalue_reference_v<T>) {
        return boost::pfr::structure_tie(object);
    } else {
        return pfr_rvalue_fields(object, std::make_index_sequence<aggregate_member_count<type>()>{});
    }
}

} // namespace detail

} // namespace cbor::tags

#include "cbor_tags/cbor_reflection_named.h"

#endif
