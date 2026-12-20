#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_detail.h"

// #include <fmt/core.h>
// #include <magic_enum/magic_enum.hpp>
// #include <nameof.hpp>
#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <type_traits>
#include <vector>

namespace cbor::tags {

// Major Type  | Meaning           | Content
// ------------|-------------------|-------------------------
// 0           | unsigned integer  | N (integer in [0, uint64_max])
// 1           | negative integer  | -1-N (integer in [-2^64, -1])
// 2           | byte string       | N bytes
// 3           | text string       | N bytes (UTF-8 text)
// 4           | array             | N data items (elements)
// 5           | map               | 2N data items (N {key, value} pairs)
// 6           | tag of number N   | 1 data item
// 7           | simple/float      | specific encoding of a simple type

// Modified ConceptType
template <typename ByteType, typename T>
struct ConceptType : std::integral_constant<ByteType, static_cast<ByteType>(IsUnsigned<unwrap_type_t<T>>            ? 0
                                                                            : IsNegative<unwrap_type_t<T>>          ? 1
                                                                            : IsBinaryString<unwrap_type_t<T>>      ? 2
                                                                            : IsTextString<unwrap_type_t<T>>        ? 3
                                                                            : IsArray<unwrap_type_t<T>>             ? 4
                                                                            : IsMap<unwrap_type_t<T>>               ? 5
                                                                            : IsTag<unwrap_type_t<T>>               ? 6
                                                                            : IsSimple<unwrap_type_t<T>>            ? 7
                                                                            : IsIndefiniteBreak<unwrap_type_t<T>>   ? 7
                                                                            : IsRangeOfCborValues<unwrap_type_t<T>> ? 5
                                                                                                                    : 8)> {};

// Modified get_major
template <typename ByteType, typename T> constexpr auto get_major(const T &&) {
    return ConceptType<ByteType, std::remove_cvref_t<T>>::value;
}

// Modified is_valid_major for variants
template <typename ByteType, typename... T> constexpr bool is_valid_major(ByteType major) {
    // Helper to check if a type matches the major type
    constexpr auto matches_major = []<typename U>(ByteType m) {
        using Type = unwrap_type_t<U>;

        // fmt::print("Type: {}, major: {}\n", nameof::nameof_short_type<Type>(), static_cast<int>(m));

        // Special case for signed types which can be either positive or negative
        if constexpr (IsOptional<U>) {
            return m == static_cast<ByteType>(major_type::Simple) || is_valid_major<ByteType, typename U::value_type>(m);
        } else if constexpr (IsEnum<U>) {
            using enum_type = std::underlying_type_t<Type>;
            return is_valid_major<ByteType, enum_type>(m);
        } else if constexpr (IsSigned<Type>) {
            return m <= static_cast<ByteType>(major_type::NegativeInteger);
        } else if constexpr (IsClassWithTagOverload<U>) {
            return m == static_cast<ByteType>(major_type::Tag);
        } else {
            return m == ConceptType<ByteType, Type>::value;
        }
    };

    return (matches_major.template operator()<T>(major) || ...);
}

/**
 * A trick to pass concepts as template args
constexpr auto CheckUnsigned = [](IsUnsignedWithEnum auto) { return 0; };
constexpr auto CheckNegative = [](IsNegative auto) { return 1; };
constexpr auto CheckBinary   = [](IsBinaryString auto) { return 2; };
constexpr auto CheckText     = [](IsTextString auto) { return 3; };
constexpr auto CheckArray    = [](IsArray auto) { return 4; };
constexpr auto CheckMap      = [](IsMap auto) { return 5; };
constexpr auto CheckTag      = [](IsTag auto) { return 6; };
constexpr auto CheckSimple   = [](IsSimple auto) { return 7; };
constexpr auto CheckSigned   = [](IsSignedWithEnum auto) { return 8; };
*/

namespace detail {
struct MajorIndex {
    static constexpr std::uint64_t Unsigned     = 0;
    static constexpr std::uint64_t Negative     = 1;
    static constexpr std::uint64_t BStr         = 2;
    static constexpr std::uint64_t TStr         = 3;
    static constexpr std::uint64_t Array        = 4;
    static constexpr std::uint64_t Map          = 5;
    static constexpr std::uint64_t Tag          = 6;
    static constexpr std::uint64_t SimpleAny    = 7;
    static constexpr std::uint64_t Unmatched    = 8;
    static constexpr std::uint64_t DynamicTag   = 9;
    static constexpr std::uint64_t AnyTagHeader = 10;
    static constexpr std::uint64_t beginSimples = 11;
    static constexpr std::uint64_t Boolean      = 12;
    static constexpr std::uint64_t float16      = 13;
    static constexpr std::uint64_t float32      = 14;
    static constexpr std::uint64_t float64      = 15;
    static constexpr std::uint64_t Null         = 16;
    static constexpr std::uint64_t SimpleValued = 17;
    static constexpr std::uint64_t endSimples   = 18;
    static constexpr std::uint64_t Break        = 19;
};

constexpr std::uint64_t MaxBucketsForVariantChecking = 20;
constexpr std::uint64_t MaxTagsForVariantChecking    = 2048;

// Keep exact tags and simple values available to callers that need to
// distinguish alternatives sharing a major type.
struct variant_matches {
    std::array<std::uint64_t, MaxBucketsForVariantChecking> counts{};
    std::vector<std::uint64_t>                              tags;
    std::vector<SimpleType>                                 simples;

    constexpr void finalize() {
        if (!tags.empty()) {
            ++counts[MajorIndex::Tag];
        }
        if (counts[MajorIndex::AnyTagHeader] != 0U) {
            ++counts[MajorIndex::Tag];
        }

        if (!simples.empty()) {
            counts[MajorIndex::SimpleAny]    = 1;
            counts[MajorIndex::Boolean]      = std::count(simples.begin(), simples.end(), SimpleType::Bool_False);
            counts[MajorIndex::float16]      = std::count(simples.begin(), simples.end(), SimpleType::Float16);
            counts[MajorIndex::float32]      = std::count(simples.begin(), simples.end(), SimpleType::Float32);
            counts[MajorIndex::float64]      = std::count(simples.begin(), simples.end(), SimpleType::Float64);
            counts[MajorIndex::Null]         = std::count(simples.begin(), simples.end(), SimpleType::Null);
            counts[MajorIndex::SimpleValued] = std::count(simples.begin(), simples.end(), SimpleType::Simple);
        }
    }
};

template <typename T> struct is_dynamic_tagged_tuple : std::false_type {};
template <typename T>
    requires IsTaggedTuple<std::remove_cvref_t<T>>
struct is_dynamic_tagged_tuple<T>
    : std::bool_constant<is_dynamic_tag_t<std::remove_cvref_t<std::tuple_element_t<0, std::remove_cvref_t<T>>>>> {};
template <typename T> inline constexpr bool is_dynamic_tagged_tuple_v = is_dynamic_tagged_tuple<T>::value;

} // namespace detail

template <typename Variant, auto... Concepts> struct ValidConceptMapping;

template <typename Variant, auto... Concepts>
    requires IsVariant<Variant>
struct ValidConceptMapping<Variant, Concepts...> {
  private:
    using variant_type = std::remove_cvref_t<Variant>;

    template <std::size_t... Is>
    static constexpr void counts_fn_inner_impl(std::array<uint64_t, detail::MaxBucketsForVariantChecking> &result,
                                               std::vector<uint64_t> &tags, std::vector<SimpleType> &simples, std::index_sequence<Is...>) {
        (getMatchCount<detail::variant_alternative_t<Is, variant_type>>(result, tags, simples), ...);
    }

    template <std::size_t... Is>
    static constexpr void tags_fn_inner_impl(std::array<uint64_t, detail::MaxTagsForVariantChecking> &result, std::vector<uint64_t> &tags,
                                             std::vector<SimpleType> &simples, std::index_sequence<Is...>) {
        (getTagsCounts<detail::variant_alternative_t<Is, variant_type>>(result, tags, simples), ...);
    }

  public:
    static constexpr void counts_fn_inner(std::array<uint64_t, detail::MaxBucketsForVariantChecking> &result, std::vector<uint64_t> &tags,
                                          std::vector<SimpleType> &simples) {
        counts_fn_inner_impl(result, tags, simples, std::make_index_sequence<detail::variant_size_v<variant_type>>{});
    }

    static constexpr void tags_fn_inner(std::array<uint64_t, detail::MaxTagsForVariantChecking> &result, std::vector<uint64_t> &tags,
                                        std::vector<SimpleType> &simples) {
        tags_fn_inner_impl(result, tags, simples, std::make_index_sequence<detail::variant_size_v<variant_type>>{});
    }

    static constexpr auto counts_fn_outer() {
        detail::variant_matches matches;
        counts_fn_inner(matches.counts, matches.tags, matches.simples);
        matches.finalize();
        return matches.counts;
    }

    static constexpr auto tags_fn_outer() {
        using namespace detail;
        std::array<uint64_t, detail::MaxTagsForVariantChecking> result{};
        std::vector<uint64_t>                                   tags;
        std::vector<SimpleType>                                 simples;
        tags_fn_inner(result, tags, simples);

        for (uint64_t i = 0; i < tags.size(); i++) {
            result[i] = tags[i];
        }

        return result;
    }

    static constexpr auto tags_size_outer() {
        using namespace detail;
        std::array<uint64_t, detail::MaxTagsForVariantChecking> result{};
        std::vector<uint64_t>                                   tags;
        std::vector<SimpleType>                                 simples;
        tags_fn_inner(result, tags, simples);
        return tags.size();
    }

    static constexpr auto majors_and_subtypes_counts = counts_fn_outer();
    static constexpr auto tags                       = tags_fn_outer();

    static constexpr uint64_t number_of_tags = tags_size_outer();
    static constexpr bool     too_many_tags  = (number_of_tags >= detail::MaxTagsForVariantChecking); // Use a runtime map instead

    static constexpr bool no_dynamic_tags    = (majors_and_subtypes_counts[detail::MajorIndex::DynamicTag] == 0);
    static constexpr bool has_any_tag_header = (majors_and_subtypes_counts[detail::MajorIndex::AnyTagHeader] > 0);
    static constexpr bool types_map_uniquely =
        std::all_of(majors_and_subtypes_counts.begin(), majors_and_subtypes_counts.end(), [](auto count) { return count <= 1; });

    static constexpr auto number_of_unmatched = (majors_and_subtypes_counts[detail::MajorIndex::Unmatched]);
    static constexpr bool value               = (types_map_uniquely && no_dynamic_tags && !too_many_tags);
    static constexpr auto array               = (majors_and_subtypes_counts);
};

template <typename Variant, auto... Concepts>
inline constexpr bool valid_concept_mapping_v = ValidConceptMapping<Variant, Concepts...>::value;

template <typename Variant, auto... Concepts>
inline constexpr auto valid_concept_mapping_array_v = ValidConceptMapping<Variant, Concepts...>::array;

template <typename Variant, auto... Concepts>
inline constexpr auto valid_concept_mapping_n_unmatched_v = ValidConceptMapping<Variant, Concepts...>::number_of_unmatched;

template <typename T>
constexpr void getMatchCount(std::array<uint64_t, detail::MaxBucketsForVariantChecking> &result, std::vector<uint64_t> &tags,
                             std::vector<SimpleType> &simples) {
    using namespace detail;
    check_class_tag_sources<T>();

    bool unmatched = true;

    /* SPECIAL CASES */
    if constexpr (is_dynamic_tag_t<T> || HasDynamicTag<T>) {
        unmatched = false;
        result[MajorIndex::DynamicTag]++; // Not ok to have dynamic tags
        return;
    }
    if constexpr (detail::is_dynamic_tagged_tuple_v<T>) {
        unmatched = false;
        result[MajorIndex::DynamicTag]++; // Not ok to have dynamic tags
        return;
    }

    if constexpr (IsOptional<T>) {
        unmatched        = false;
        auto current_tag = get_simple_tag_of_primitive_type<std::nullptr_t>();
        simples.push_back(current_tag);
        getMatchCount<typename T::value_type>(result, tags, simples);
        return;
    }
    if constexpr (IsVariant<T>) {
        unmatched = false;
        ValidConceptMapping<T>::counts_fn_inner(result, tags, simples);
        return;
    }
    if constexpr (IsAnyBoundedSizeWrapper<T>) {
        using bounded_type = std::remove_cvref_t<T>;
        using wrapped_type = std::remove_cvref_t<typename bounded_type::value_type>;
        unmatched          = false;
        getMatchCount<wrapped_type>(result, tags, simples);
        return;
    }

    // Enum codecs use the underlying type, including bool for simple values.
    if constexpr (IsEnum<T>) {
        getMatchCount<std::underlying_type_t<T>>(result, tags, simples);
        return;
    }
    // if constexpr (IsExpected<T>) { /* ... */}
    /* ----------- */

    if constexpr (IsUnsigned<T> || IsSigned<T>) {
        unmatched = false;
        result[MajorIndex::Unsigned]++;
    }
    if constexpr (IsNegative<T> || IsSigned<T>) {
        unmatched = false;
        result[MajorIndex::Negative]++; // Helper to check if type exists in options
    }
    if constexpr (IsBinaryString<T>) {
        unmatched = false;
        result[MajorIndex::BStr]++;
    }
    if constexpr (IsTextString<T>) {
        unmatched = false;
        result[MajorIndex::TStr]++;
    }
    if constexpr (IsArray<T>) {
        unmatched = false;
        result[MajorIndex::Array]++;
    }
    if constexpr (IsMap<T>) {
        unmatched = false;
        result[MajorIndex::Map]++;
    }
    // This is a special case for tagged types
    if constexpr (IsTagHeader<T>) {
        unmatched = false;
        result[MajorIndex::AnyTagHeader]++;
    } else if constexpr (IsTag<T>) {
        unmatched = false;

        constexpr auto tag          = detail::get_tag_from_any<T>();
        constexpr bool IsTagInvalid = [] {
            if constexpr (IsSigned<decltype(tag)>) {
                return tag == -1;
            } else {
                return false;
            }
        }();
        constexpr bool IsTagOk = !IsTagInvalid;

        static_assert(IsTagOk, "T must be a tagged type");

        if constexpr (IsTagOk) {
            auto it = std::find(tags.begin(), tags.end(), tag);
            if (it == tags.end()) {
                tags.push_back(tag);
            } else {
                result[MajorIndex::Tag]++; // If duplicate tag is found
            }
        } else /* Will never happen because of static_assert */ {
            result[MajorIndex::Tag]++;
            result[MajorIndex::Unmatched]++;
        }
    }
    if constexpr (IsSimple<T>) {
        unmatched = false;

        auto current_tag = get_simple_tag_of_primitive_type<T>();
        if (current_tag == SimpleType::Unmatched) {
            result[detail::MajorIndex::Unmatched]++;
            return;
        }

        simples.push_back(current_tag);
    }
    if constexpr (IsIndefiniteBreak<T>) {
        unmatched = false;
        result[MajorIndex::Break]++;
    }

    if (unmatched) {
        result[MajorIndex::Unmatched]++;
    }
}

template <typename T>
constexpr void getTagsCounts(std::array<uint64_t, detail::MaxTagsForVariantChecking> &result, std::vector<uint64_t> &tags,
                             std::vector<SimpleType> &simples) {
    using namespace detail;
    check_class_tag_sources<T>();

    if constexpr (IsOptional<T>) {
        auto current_tag = get_simple_tag_of_primitive_type<std::nullptr_t>();
        simples.push_back(current_tag);
        getTagsCounts<typename T::value_type>(result, tags, simples);
        return;
    }
    if constexpr (IsVariant<T>) {
        ValidConceptMapping<T>::tags_fn_inner(result, tags, simples);
        return;
    }
    if constexpr (IsAnyBoundedSizeWrapper<T>) {
        using bounded_type = std::remove_cvref_t<T>;
        using wrapped_type = std::remove_cvref_t<typename bounded_type::value_type>;
        getTagsCounts<wrapped_type>(result, tags, simples);
        return;
    }
    if constexpr (detail::is_dynamic_tagged_tuple_v<T>) {
        result[MajorIndex::DynamicTag]++;
        return;
    }

    if constexpr (IsTagHeader<T>) {
        result[MajorIndex::AnyTagHeader]++;
    } else if constexpr (IsTag<T>) {
        constexpr auto tag          = detail::get_tag_from_any<T>();
        constexpr bool IsTagInvalid = [] {
            if constexpr (IsSigned<decltype(tag)>) {
                return tag == -1;
            } else {
                return false;
            }
        }();
        constexpr bool IsTagOk = !IsTagInvalid;

        static_assert(IsTagOk, "T must be a tagged type");

        if constexpr (IsTagOk) {
            auto it = std::find(tags.begin(), tags.end(), tag);
            if (it == tags.end()) {
                tags.push_back(tag);
            } else {
                result[MajorIndex::Tag]++; // If duplicate tag is found
            }
        } else /* Will never happen because of static_assert */ {
            result[MajorIndex::Tag]++;
            result[MajorIndex::Unmatched]++;
        }
    }
}

} // namespace cbor::tags
