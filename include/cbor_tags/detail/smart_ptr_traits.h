#pragma once

#include "cbor_tags/cbor_concepts_checking.h"
#include "cbor_tags/cbor_reflection.h"
#include "cbor_tags/detail/cbor_pointer_traits.h"

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace cbor::tags::smart_ptr::detail {

inline constexpr std::uint64_t shareable_tag = 28U;
inline constexpr std::uint64_t sharedref_tag = 29U;

template <typename T>
concept PointerValue = cbor::tags::detail::SmartPointerElement<T>;

template <typename T>
concept UniquePointer = cbor::tags::detail::IsUniquePointer<T>;

template <typename T>
concept SharedPointer = cbor::tags::detail::IsSharedPointer<T>;

template <typename T>
concept SmartPointer = cbor::tags::detail::IsSmartPointer<T>;

template <SmartPointer Pointer> using pointer_element_t = cbor::tags::detail::smart_pointer_element_t<Pointer>;

template <typename T, typename Self = void> inline constexpr bool known_null_wire_v = cbor::tags::detail::has_known_null_wire_v<T, Self>;

template <typename T> inline constexpr char graph_type_token{};
template <typename T> constexpr const void *graph_type_id() noexcept { return &graph_type_token<std::remove_cvref_t<T>>; }

template <typename T> consteval bool encodes_one_cbor_item();

using cbor::tags::detail::pointer_group_member_t;
using cbor::tags::detail::pointer_group_members;
using cbor::tags::detail::pointer_tuple_t;
using cbor::tags::detail::TransparentPointerGroup;

template <typename Tuple, std::size_t Offset, std::size_t... Is> consteval bool tuple_members_encode_one_item(std::index_sequence<Is...>) {
    using tuple_type = std::remove_cvref_t<Tuple>;
    return (encodes_one_cbor_item<std::tuple_element_t<Offset + Is, tuple_type>>() && ...);
}

template <typename Tuple, std::size_t Offset = 0U> consteval bool tuple_payload_encodes_one_item() {
    using tuple_type     = std::remove_cvref_t<Tuple>;
    constexpr auto total = std::tuple_size_v<tuple_type>;
    if constexpr (total <= Offset) {
        return false;
    } else {
        constexpr auto count = total - Offset;
        return tuple_members_encode_one_item<tuple_type, Offset>(std::make_index_sequence<count>{});
    }
}

template <typename T> consteval bool encodes_one_cbor_item() {
    using type = std::remove_cvref_t<T>;

    if constexpr (SmartPointer<type>) {
        return true;
    }
    if constexpr (IsAnyHeader<type> || IsTagOnlyTuple<type> || is_static_tag_t<type>::value || is_dynamic_tag_t<type>) {
        return false;
    }
    if constexpr (IsOptional<type>) {
        return encodes_one_cbor_item<typename type::value_type>();
    }
    if constexpr (IsVariant<type>) {
        return cbor::tags::detail::with_variant_alternatives<type>([]<typename... Ts>() { return (encodes_one_cbor_item<Ts>() && ...); });
    }
    if constexpr (IsMap<type> && cbor::tags::detail::HasMapTypes<type>) {
        return encodes_one_cbor_item<typename type::key_type>() && encodes_one_cbor_item<typename type::mapped_type>();
    }
    if constexpr (IsArray<type> && cbor::tags::detail::HasValueType<type>) {
        return encodes_one_cbor_item<typename type::value_type>();
    }
    if constexpr (IsTaggedTuple<type>) {
        return tuple_payload_encodes_one_item<type, 1U>();
    }
    if constexpr (IsClassWithTagOverload<type>) {
        return true;
    }
    if constexpr (IsAggregate<type> || IsUntaggedTuple<type>) {
        using tuple_type = pointer_tuple_t<type>;
        if constexpr (IsTag<type> && !HasInlineTag<type>) {
            return tuple_payload_encodes_one_item<tuple_type, 1U>();
        } else {
            return tuple_payload_encodes_one_item<tuple_type>();
        }
    }
    if constexpr (IsCborMajor<type>) {
        return true;
    }
    return false;
}

template <typename T> constexpr bool contains_decodable_unique_pointer();
template <typename T> constexpr bool contains_shared_pointer();

template <typename T> constexpr bool contains_decodable_unique_pointer() {
    using type = std::remove_cvref_t<T>;
    if constexpr (UniquePointer<type>) {
        return std::default_initializable<type> && std::default_initializable<pointer_element_t<type>>;
    }
    if constexpr (IsOptional<type>) {
        return contains_decodable_unique_pointer<typename type::value_type>();
    }
    if constexpr (IsVariant<type>) {
        return cbor::tags::detail::with_variant_alternatives<type>(
            []<typename... Ts>() { return (contains_decodable_unique_pointer<Ts>() || ...); });
    }
    if constexpr (IsMap<type> && cbor::tags::detail::HasMapTypes<type>) {
        return contains_decodable_unique_pointer<typename type::key_type>() ||
               contains_decodable_unique_pointer<typename type::mapped_type>();
    }
    if constexpr (IsArray<type> && cbor::tags::detail::HasValueType<type>) {
        return contains_decodable_unique_pointer<typename type::value_type>();
    }
    return false;
}

template <typename T> constexpr bool contains_shared_pointer() {
    using type = std::remove_cvref_t<T>;
    if constexpr (SharedPointer<type>) {
        return true;
    }
    if constexpr (IsOptional<type>) {
        return contains_shared_pointer<typename type::value_type>();
    }
    if constexpr (IsVariant<type>) {
        return cbor::tags::detail::with_variant_alternatives<type>([]<typename... Ts>() { return (contains_shared_pointer<Ts>() || ...); });
    }
    if constexpr (IsMap<type> && cbor::tags::detail::HasMapTypes<type>) {
        return contains_shared_pointer<typename type::key_type>() || contains_shared_pointer<typename type::mapped_type>();
    }
    if constexpr (IsArray<type> && cbor::tags::detail::HasValueType<type>) {
        return contains_shared_pointer<typename type::value_type>();
    }
    return false;
}

template <typename T> inline constexpr bool contains_decodable_unique_pointer_v = contains_decodable_unique_pointer<T>();
template <typename T> inline constexpr bool contains_shared_pointer_v           = contains_shared_pointer<T>();
template <typename T> inline constexpr bool contains_decodable_shared_pointer_v = contains_shared_pointer<T>();

template <bool AllowUnique, bool AllowShared, typename T, typename Self> consteval bool has_pointer_null_wire() {
    using type = cbor::tags::detail::pointer_wire_type_t<T, Self>;
    if constexpr (UniquePointer<type>) {
        return AllowUnique;
    } else if constexpr (SharedPointer<type>) {
        return AllowShared;
    } else if constexpr (IsOptional<type>) {
        return has_pointer_null_wire<AllowUnique, AllowShared, typename type::value_type, Self>();
    } else if constexpr (IsVariant<type>) {
        return cbor::tags::detail::with_variant_alternatives<type>(
            []<typename... Ts>() { return (has_pointer_null_wire<AllowUnique, AllowShared, Ts, Self>() || ...); });
    } else if constexpr (TransparentPointerGroup<type, Self>) {
        return has_pointer_null_wire<AllowUnique, AllowShared, pointer_group_member_t<type>, Self>();
    } else {
        return false;
    }
}

template <bool AllowUnique, bool AllowShared, typename T, typename Self = void>
inline constexpr bool has_pointer_null_wire_v = has_pointer_null_wire<AllowUnique, AllowShared, T, Self>();

// Record the outer alternative that accepts each wire shape. A nested variant
// checks its own alternatives separately, so a repeated owner is harmless.
template <std::size_t AlternativeCount> struct pointer_variant_shapes {
    using index = cbor::tags::detail::MajorIndex;

    struct tag_match {
        std::uint64_t number;
        std::size_t   owner;
    };

    std::array<std::size_t, cbor::tags::detail::MaxBucketsForVariantChecking> owners{};
    std::vector<tag_match>                                                    tags;

    constexpr pointer_variant_shapes() { owners.fill(AlternativeCount); }

    constexpr bool claim(std::size_t bucket, std::size_t owner) {
        if (owners[bucket] == AlternativeCount) {
            owners[bucket] = owner;
        }
        return owners[bucket] == owner;
    }

    template <typename T> constexpr bool add(std::size_t owner) {
        using type = std::remove_cvref_t<T>;

        if constexpr (IsVariant<type>) {
            return cbor::tags::detail::with_variant_alternatives<type>(
                [this, owner]<typename... Ts>() { return (this->template add<Ts>(owner) && ...); });
        } else if constexpr (UniquePointer<type>) {
            return claim(index::Null, owner) && add<pointer_element_t<type>>(owner);
        } else if constexpr (SharedPointer<type>) {
            tags.push_back({shareable_tag, owner});
            tags.push_back({sharedref_tag, owner});
            return claim(index::Null, owner);
        } else if constexpr (TransparentPointerGroup<type>) {
            return add<pointer_group_member_t<type>>(owner);
        } else if constexpr ((IsAggregate<type> || IsUntaggedTuple<type>) && !IsTag<type>) {
            return !cbor::tags::detail::group_has_array_header(std::tuple_size_v<pointer_tuple_t<type>>) || claim(index::Array, owner);
        } else {
            cbor::tags::detail::variant_matches matches;
            cbor::tags::getMatchCount<type>(matches.counts, matches.tags, matches.simples);
            matches.finalize();
            return add_matches(matches, owner);
        }
    }

    constexpr bool add_matches(const cbor::tags::detail::variant_matches &matches, std::size_t owner) {
        // Freshly constructed alternatives have no caller-supplied tag for dispatch.
        if (matches.counts[index::DynamicTag] != 0U) {
            return false;
        }

        // Tags compete by number. Exact simple values and the simple
        // catch-all have separate dispatch passes, so use their subtypes.
        for (std::size_t i = 0; i < matches.counts.size(); ++i) {
            if (i == index::Unmatched || i == index::Tag || i == index::SimpleAny) {
                continue;
            }
            if (matches.counts[i] != 0U && !claim(i, owner)) {
                return false;
            }
        }

        for (const auto tag : matches.tags) {
            tags.push_back({tag, owner});
        }
        return true;
    }

    constexpr bool tags_are_disjoint() {
        // A tag header accepts every concrete tag, including both shared pointer tags.
        if (const auto wildcard = owners[index::AnyTagHeader]; wildcard != AlternativeCount) {
            return std::all_of(tags.begin(), tags.end(), [wildcard](const auto &tag) { return tag.owner == wildcard; });
        }

        std::sort(tags.begin(), tags.end(), [](const auto &a, const auto &b) { return a.number < b.number; });
        for (std::size_t i = 1; i < tags.size(); ++i) {
            if (tags[i - 1].number == tags[i].number && tags[i - 1].owner != tags[i].owner) {
                return false;
            }
        }
        return true;
    }
};

template <typename Variant> consteval bool pointer_variant_is_unambiguous() {
    return cbor::tags::detail::with_variant_alternatives<Variant>([]<typename... Ts>() {
        pointer_variant_shapes<sizeof...(Ts)> shapes;
        std::size_t                           owner = 0;
        return (shapes.template add<Ts>(owner++) && ...) && shapes.tags_are_disjoint();
    });
}

} // namespace cbor::tags::smart_ptr::detail
