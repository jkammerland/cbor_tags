#pragma once

#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_integer.h"
#include "cbor_tags/cbor_simple.h"
#include "cbor_tags/float16_ieee754.h"

#include <compare>
#include <cstddef>
#include <functional>
#include <ranges>
#include <type_traits>
#include <variant>

namespace cbor::tags {

template <typename Compare> struct cbor_variant_visitor {
    template <typename T, typename U> constexpr bool operator()(const T &lhs, const U &rhs) const noexcept {
        using namespace cbor::tags;

        if constexpr (std::is_same_v<T, U>) {
            if constexpr (IsUnsigned<T> || IsSigned<T> || IsTag<T>) {
                return Compare{}(lhs, rhs);
            } else if constexpr (IsBinaryString<T> || IsTextString<T> || IsArray<T> || IsMap<T>) {
                if (lhs.size() != rhs.size()) {
                    return Compare{}(lhs.size(), rhs.size());
                }

                // Not fully supported yet
                // auto cmp = std::lexicographical_compare_three_way(std::ranges::begin(lhs), std::ranges::end(lhs),
                // std::ranges::begin(rhs), std::ranges::end(rhs));
                auto cmp = [&]() {
                    auto first1 = std::ranges::begin(lhs);
                    auto last1  = std::ranges::end(lhs);
                    auto first2 = std::ranges::begin(rhs);
                    auto last2  = std::ranges::end(rhs);

                    while (first1 != last1 && first2 != last2) {
                        if (*first1 < *first2)
                            return std::weak_ordering::less;
                        if (*first2 < *first1)
                            return std::weak_ordering::greater;
                        ++first1;
                        ++first2;
                    }

                    if (first2 != last2)
                        return std::weak_ordering::less;
                    if (first1 != last1)
                        return std::weak_ordering::greater;
                    return std::weak_ordering::equivalent;
                }();

                if constexpr (std::is_same_v<Compare, std::less<>>) {
                    return std::is_lt(cmp);
                } else {
                    return std::is_gt(cmp);
                }

            } else if constexpr (IsSimple<T>) {
                // Handle simple types (null, undefined, bool, etc.)
                if constexpr (std::is_same_v<T, std::nullptr_t>) {
                    return false; // nullptr == nullptr
                } else {
                    return Compare{}(lhs, rhs);
                }
            } else {
                static_assert(always_false<T>::value, "Non-exhaustive visitor!");
            }
        } else {
            // Different types
            return false;
        }
    }
};

template <typename Compare = std::less<>> struct variant_comparator {
    template <IsVariant Variant> bool operator()(const Variant &lhs, const Variant &rhs) const {
        const auto lhs_index = detail::variant_index(lhs);
        const auto rhs_index = detail::variant_index(rhs);
        if (lhs_index != rhs_index) {
            return Compare{}(lhs_index, rhs_index);
        }

        return detail::variant_visit(cbor_variant_visitor<Compare>{}, lhs, rhs);
    }
};

} // namespace cbor::tags
