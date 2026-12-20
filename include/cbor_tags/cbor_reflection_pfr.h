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

namespace cbor::tags::detail {
constexpr std::size_t MAX_REFLECTION_MEMBERS = std::numeric_limits<std::size_t>::max() - 1;

template <typename T> consteval auto aggregate_member_count() { return boost::pfr::tuple_size_v<std::remove_cvref_t<T>>; }

template <typename T, std::size_t I> consteval auto aggregate_member_name() { return boost::pfr::get_name<I, std::remove_cvref_t<T>>(); }

template <bool CheckNoexcept, typename T, std::size_t... Is> constexpr auto pfr_rvalue_fields(T &object, std::index_sequence<Is...>) {
    // PFR's rvalue get returns by value under noexcept. Defer the move to the tuple constructor.
    return detail::materialize_fields<CheckNoexcept>(std::move(boost::pfr::get<Is>(object))...);
}

template <bool CheckNoexcept, typename T> constexpr auto aggregate_fields(T &&object) {
    using type = std::remove_cvref_t<T>;
    static_assert(IsAggregate<type>, "Type must be an aggregate");

    if constexpr (std::is_lvalue_reference_v<T>) {
        return boost::pfr::structure_tie(object);
    } else {
        return detail::pfr_rvalue_fields<CheckNoexcept>(object, std::make_index_sequence<aggregate_member_count<type>()>{});
    }
}

} // namespace cbor::tags::detail

#include "cbor_tags/cbor_reflection_named.h"

#endif
