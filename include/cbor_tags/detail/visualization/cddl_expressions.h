#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_concepts_checking.h"
#include "cbor_tags/cbor_reflection.h"
#include "cbor_tags/detail/cbor_cddl_tag_traits.h"
#include "cbor_tags/detail/cbor_optional_variant_traits.h"
#include "cbor_tags/detail/cbor_pointer_traits.h"
#include "cbor_tags/detail/smart_ptr_traits.h"
#include "cbor_tags/detail/visualization/cddl_context.h"
#include "cbor_tags/detail/visualization/cddl_enum.h"
#include "cbor_tags/extensions/cddl_traits.h"

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace cbor::tags::detail {

template <typename T> struct is_std_span : std::false_type {
    static constexpr std::size_t extent = std::dynamic_extent;
};
template <typename T, std::size_t Extent> struct is_std_span<std::span<T, Extent>> : std::true_type {
    using value_type                    = T;
    static constexpr std::size_t extent = Extent;
};

template <typename T> using aggregate_tuple_t = std::remove_cvref_t<decltype(to_tuple(std::declval<T &>()))>;

template <typename T, typename...> struct first_type {
    using type = T;
};

template <typename... Ts> using first_type_t = typename first_type<Ts...>::type;

template <typename T> std::string cddl_type_expr(CDDLContext &context, cddl::options options);
template <typename T>
std::string ensure_cddl_named_map_definition(CDDLContext &context, cddl::options options, std::string_view preferred_name = {});
template <typename T>
std::string ensure_cddl_named_group_definition(CDDLContext &context, cddl::options options, std::string_view preferred_name = {});
template <typename T> std::string cddl_named_map_expr(CDDLContext &context, cddl::options options);
template <typename T> std::string cddl_named_group_expr(CDDLContext &context, cddl::options options);

template <typename... Ts> struct cddl_seen_types {};

template <typename T, typename Seen> struct cddl_seen_contains;

template <typename T, typename... Seen>
struct cddl_seen_contains<T, cddl_seen_types<Seen...>> : std::bool_constant<(std::same_as<std::remove_cvref_t<T>, Seen> || ...)> {};

template <typename Seen, typename T> struct cddl_seen_append;

template <typename... Seen, typename T> struct cddl_seen_append<cddl_seen_types<Seen...>, T> {
    using type = cddl_seen_types<Seen..., std::remove_cvref_t<T>>;
};

template <typename Seen, typename T> using cddl_seen_append_t = typename cddl_seen_append<Seen, T>::type;

template <typename T, typename Seen = cddl_seen_types<>> consteval bool cddl_contains_smart_pointer();

template <typename Tuple, typename Seen, std::size_t... Is> consteval bool cddl_tuple_contains_smart_pointer(std::index_sequence<Is...>) {
    return (cddl_contains_smart_pointer<std::tuple_element_t<Is, Tuple>, Seen>() || ...);
}

template <typename T, typename Seen> consteval bool cddl_contains_smart_pointer() {
    using value_type = std::remove_cvref_t<T>;
    if constexpr (IsSmartPointer<value_type>) {
        return true;
    } else if constexpr (cddl_seen_contains<value_type, Seen>::value) {
        return false;
    } else {
        using next_seen = cddl_seen_append_t<Seen, value_type>;
        if constexpr (CDDLHomogeneousArray<value_type>) {
            using traits = homogeneous_array_traits<value_type>;
            return cddl_contains_smart_pointer<typename traits::array_type, next_seen>();
        } else if constexpr (CDDLMultiDimensionalArray<value_type>) {
            using traits = multi_dimensional_array_traits<value_type>;
            return cddl_contains_smart_pointer<typename traits::dimensions_type, next_seen>() ||
                   cddl_contains_smart_pointer<typename traits::array_type, next_seen>();
        } else if constexpr (IsAnyBoundedSizeWrapper<value_type> || IsArrayRangeWrapper<value_type> || IsOptional<value_type> ||
                             (IsArray<value_type> && !IsIndefiniteWrapper<value_type>)) {
            return cddl_contains_smart_pointer<typename value_type::value_type, next_seen>();
        } else if constexpr (IsVariant<value_type>) {
            return detail::with_variant_alternatives<value_type>(
                []<typename... Ts>() { return (cddl_contains_smart_pointer<Ts, next_seen>() || ...); });
        } else if constexpr (IsNamedMapWrapper<value_type>) {
            return cddl_contains_smart_pointer<named_map_value_t<value_type>, next_seen>();
        } else if constexpr (IsNamedGroupWrapper<value_type>) {
            return cddl_contains_smart_pointer<named_group_value_t<value_type>, next_seen>();
        } else if constexpr (IsNamedExtensionWrapper<value_type>) {
            return cddl_contains_smart_pointer<named_extension_value_t<value_type>, next_seen>();
        } else if constexpr (IsIndefiniteWrapper<value_type>) {
            return cddl_contains_smart_pointer<indefinite_value_t<value_type>, next_seen>();
        } else if constexpr (IsMapRangeWrapper<value_type> || IsMap<value_type>) {
            return cddl_contains_smart_pointer<typename value_type::key_type, next_seen>() ||
                   cddl_contains_smart_pointer<typename value_type::mapped_type, next_seen>();
        } else if constexpr (IsTuple<value_type>) {
            return cddl_tuple_contains_smart_pointer<value_type, next_seen>(std::make_index_sequence<std::tuple_size_v<value_type>>{});
        } else if constexpr (IsAggregate<value_type>) {
            using tuple_type = aggregate_tuple_t<value_type>;
            return cddl_tuple_contains_smart_pointer<tuple_type, next_seen>(std::make_index_sequence<std::tuple_size_v<tuple_type>>{});
        } else {
            return false;
        }
    }
}

template <typename T> std::string cddl_tagged_bstr_array_expr() {
    using value_type = std::remove_cvref_t<T>;
    return text::format("#6.{}(bstr)", tagged_bstr_array_traits<value_type>::tag);
}

template <std::size_t Min, std::size_t Max> std::string cddl_size_control(std::string_view base);

template <typename T>
concept CDDLBoundedTaggedByteStringArray = CDDLTaggedByteStringArray<T> && requires {
    { tagged_bstr_array_traits<std::remove_cvref_t<T>>::element_byte_size } -> std::convertible_to<std::uint64_t>;
};

template <typename T, std::size_t Min, std::size_t Max> std::string cddl_bounded_tagged_bstr_array_expr() {
    using value_type       = std::remove_cvref_t<T>;
    using traits           = tagged_bstr_array_traits<value_type>;
    constexpr auto element = traits::element_byte_size;
    static_assert(element > 0U, "bounded tagged byte-string array CDDL requires a non-zero element byte size");
    static_assert(element <= static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()),
                  "bounded tagged byte-string array element byte size exceeds size_t");
    constexpr auto element_size = static_cast<std::size_t>(element);
    static_assert(Min <= (std::numeric_limits<std::size_t>::max() / element_size),
                  "bounded tagged byte-string array minimum byte size overflows size_t");
    static_assert(Max <= (std::numeric_limits<std::size_t>::max() / element_size),
                  "bounded tagged byte-string array maximum byte size overflows size_t");
    return text::format("#6.{}({})", traits::tag, cddl_size_control<Min * element_size, Max * element_size>("bstr"));
}

template <typename T> std::string cddl_homogeneous_array_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using traits     = homogeneous_array_traits<value_type>;
    return text::format("#6.{}({})", traits::tag, cddl_type_expr<typename traits::array_type>(context, options));
}

template <typename T> std::string cddl_multi_dimensional_array_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using traits     = multi_dimensional_array_traits<value_type>;
    auto dimensions  = parenthesize_choice(cddl_type_expr<typename traits::dimensions_type>(context, options));
    auto array       = parenthesize_choice(cddl_type_expr<typename traits::array_type>(context, options));
    return text::format("#6.{}([{}, {}])", traits::tag, dimensions, array);
}

template <std::size_t N> std::string cddl_fixed_array_items_expr(const std::array<std::string, N> &items, cddl::options options) {
    if (!options.row_options.format_by_rows) {
        return "[" + join_cddl(items, ", ") + "]";
    }

    std::string result = "[\n";
    const auto  indent = std::string(options.row_options.offset, ' ');
    for (std::size_t i = 0; i < items.size(); ++i) {
        result += indent;
        result += items[i];
        if (i + 1 != items.size()) {
            result += ",\n";
        }
    }
    result += "\n]";
    return result;
}

template <typename... Ts> std::string cddl_fixed_array_expr(CDDLContext &context, cddl::options options) {
    std::array<std::string, sizeof...(Ts)> items{cddl_type_expr<std::remove_cvref_t<Ts>>(context, options)...};
    return cddl_fixed_array_items_expr(items, options);
}

template <typename... Ts> std::string cddl_payload_expr(CDDLContext &context, cddl::options options) {
    if constexpr (sizeof...(Ts) == 0) {
        return "[]";
    } else if constexpr (sizeof...(Ts) == 1) {
        return cddl_type_expr<std::remove_cvref_t<first_type_t<Ts...>>>(context, options);
    } else {
        return cddl_fixed_array_expr<Ts...>(context, options);
    }
}

template <typename Tuple, std::size_t Offset, std::size_t... Is>
std::string cddl_payload_from_tuple(CDDLContext &context, cddl::options options, std::index_sequence<Is...>) {
    return cddl_payload_expr<std::tuple_element_t<Offset + Is, Tuple>...>(context, options);
}

template <typename Tuple, std::size_t Offset> std::string cddl_payload_from_tuple(CDDLContext &context, cddl::options options) {
    using tuple_type               = std::remove_cvref_t<Tuple>;
    constexpr std::size_t size     = std::tuple_size_v<tuple_type>;
    constexpr std::size_t payloads = size >= Offset ? size - Offset : 0;
    return cddl_payload_from_tuple<tuple_type, Offset>(context, options, std::make_index_sequence<payloads>{});
}

#if CBOR_TAGS_HAS_NAMED_REFLECTION
template <typename T, std::size_t I> std::string cddl_labeled_array_member_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using tuple_type = aggregate_tuple_t<value_type>;
    using field_type = std::remove_cvref_t<std::tuple_element_t<I, tuple_type>>;

    constexpr auto raw_name = detail::aggregate_member_name<value_type, I>();
    return text::format("{}: {}", cddl_member_key(raw_name), cddl_type_expr<field_type>(context, options));
}

template <typename T, std::size_t I> std::string ensure_cddl_array_field_alias_definition(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using tuple_type = aggregate_tuple_t<value_type>;
    using field_type = std::remove_cvref_t<std::tuple_element_t<I, tuple_type>>;

    constexpr auto raw_name = detail::aggregate_member_name<value_type, I>();
    const auto     name     = std::string(raw_name);
    const auto     key      = cddl_array_field_alias_key<value_type, I>();
    if (auto *def = context.find_by_key(key)) {
        return std::string(def->name);
    }
    if (!is_valid_cddl_id(name)) {
        throw std::invalid_argument(text::format("CDDL label_array_fields alias '{}' is not a valid CDDL rule name", name));
    }
    if (is_cddl_prelude_rule_name(name)) {
        throw std::invalid_argument(text::format("CDDL label_array_fields alias '{}' collides with a CDDL prelude rule", name));
    }
    if (context.contains_name(name)) {
        throw std::invalid_argument(text::format("CDDL label_array_fields alias '{}' collides with an existing definition", name));
    }

    auto &def  = context.reserve(key, name);
    auto  cddl = text::format("{} = {}", name, cddl_type_expr<field_type>(context, options));
    def.cddl   = std::pmr::string(cddl, &context.memory_resource);
    def.state  = CDDLContext::DefinitionState::done;
    return std::string(def.name);
}

template <typename T, std::size_t Offset, std::size_t... Is>
std::string cddl_labeled_fixed_array_expr(CDDLContext &context, cddl::options options, std::index_sequence<Is...>) {
    std::array<std::string, sizeof...(Is)> items{cddl_labeled_array_member_expr<T, Offset + Is>(context, options)...};
    return cddl_fixed_array_items_expr(items, options);
}

template <typename T, std::size_t Offset> std::string cddl_labeled_payload_from_aggregate(CDDLContext &context, cddl::options options) {
    using value_type               = std::remove_cvref_t<T>;
    using tuple_type               = aggregate_tuple_t<value_type>;
    constexpr std::size_t size     = std::tuple_size_v<tuple_type>;
    constexpr std::size_t payloads = size >= Offset ? size - Offset : 0;
    if constexpr (payloads == 0U) {
        return "[]";
    } else if constexpr (payloads == 1U) {
        return ensure_cddl_array_field_alias_definition<value_type, Offset>(context, options);
    } else {
        return cddl_labeled_fixed_array_expr<value_type, Offset>(context, options, std::make_index_sequence<payloads>{});
    }
}
#endif

template <typename T, std::size_t Offset> std::string cddl_aggregate_payload_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using tuple_type = aggregate_tuple_t<value_type>;
    if (options.label_array_fields) {
#if CBOR_TAGS_HAS_NAMED_REFLECTION
        return cddl_labeled_payload_from_aggregate<value_type, Offset>(context, options);
#else
        throw std::invalid_argument("cddl::options::label_array_fields requires named reflection");
#endif
    }
    return cddl_payload_from_tuple<tuple_type, Offset>(context, options);
}

template <typename T> std::string cddl_tag_prefix() {
    using value_type = std::remove_cvref_t<T>;
    if constexpr (is_static_tag_t<value_type>::value) {
        return text::format("#6.{}", value_type::cbor_tag);
    } else {
        return "#6";
    }
}

template <typename T>
constexpr bool is_empty_cddl_aggregate_v = IsAggregate<std::remove_cvref_t<T>> && !IsTag<std::remove_cvref_t<T>> &&
                                           std::tuple_size_v<aggregate_tuple_t<std::remove_cvref_t<T>>> == 0;

template <typename T> constexpr bool is_cddl_tag_only_tuple_v = IsTagOnlyTuple<std::remove_cvref_t<T>>;

struct CDDLRootIdentity {
    std::string_view key;
    std::string_view name;
};

inline void reject_explicit_root_name_collision(CDDLContext &context, CDDLRootIdentity root) {
    const auto *existing = context.find_by_name(root.name);
    if (existing == nullptr) {
        return;
    }

    const std::string_view existing_key{existing->key.data(), existing->key.size()};
    if (existing_key != root.key) {
        throw std::invalid_argument(text::format("CDDL root_name '{}' collides with an existing definition", root.name));
    }
}

template <typename T>
concept HasCDDLWireType = requires { typename cddl::wire_type_t<T>; };

template <typename T> consteval bool cddl_external_tag_has_payload() {
    using fields         = aggregate_tuple_t<T>;
    constexpr auto check = []<typename Field>() { return HasCDDLWireType<Field> || !(IsHeaderOrBreak<Field> || IsTagOnlyTuple<Field>); };

    return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
        return sizeof...(Is) != 0 && (check.template operator()<std::remove_cvref_t<std::tuple_element_t<Is, fields>>>() && ...);
    }(std::make_index_sequence<std::tuple_size_v<fields>>{});
}

template <typename T> std::string cddl_aggregate_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    check_class_tag_sources<value_type>();
    static_assert(!is_empty_cddl_aggregate_v<value_type>, "empty aggregate has no CBOR data item shape; CDDL schema unsupported");

    if constexpr (HasInlineTag<value_type>) {
        return text::format("#6.{}({})", value_type::cbor_tag, cddl_aggregate_payload_expr<value_type, 0>(context, options));
    } else if constexpr (HasTagFreeFunction<value_type> || HasTagNonConstructible<value_type>) {
        static_assert(cddl_external_tag_has_payload<value_type>(), "external tag metadata requires a complete CBOR payload");
        using tag_type = decltype(get_major_6_tag_from_class(std::declval<const value_type &>()));
        return text::format("{}({})", cddl_tag_prefix<tag_type>(), cddl_aggregate_payload_expr<value_type, 0>(context, options));
    } else if constexpr (HasStaticTag<value_type>) {
        using tag_type = std::remove_cvref_t<decltype(value_type::cbor_tag)>;
        return text::format("{}({})", cddl_tag_prefix<tag_type>(), cddl_aggregate_payload_expr<value_type, 1>(context, options));
    } else if constexpr (HasDynamicTag<value_type>) {
        return text::format("#6({})", cddl_aggregate_payload_expr<value_type, 1>(context, options));
    } else {
        return cddl_aggregate_payload_expr<value_type, 0>(context, options);
    }
}

template <typename T> std::string cddl_tuple_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using tuple_type = value_type;
    static_assert(std::tuple_size_v<tuple_type> != 0, "empty tuple has no CBOR data item shape; CDDL schema unsupported");

    if constexpr (IsTaggedTuple<value_type>) {
        using tag_type = std::remove_cvref_t<std::tuple_element_t<0, tuple_type>>;
        return text::format("{}({})", cddl_tag_prefix<tag_type>(), cddl_payload_from_tuple<tuple_type, 1>(context, options));
    } else {
        return cddl_payload_from_tuple<tuple_type, 0>(context, options);
    }
}

template <typename T> std::string cddl_sequence_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using item_type  = std::remove_cvref_t<typename value_type::value_type>;

    auto item = parenthesize_choice(cddl_type_expr<item_type>(context, options));
    if constexpr (is_static_array<value_type>::value) {
        return text::format("[{}*{} {}]", is_static_array<value_type>::extent, is_static_array<value_type>::extent, item);
    } else if constexpr (is_std_span<value_type>::value) {
        if constexpr (is_std_span<value_type>::extent != std::dynamic_extent) {
            return text::format("[{}*{} {}]", is_std_span<value_type>::extent, is_std_span<value_type>::extent, item);
        } else {
            return text::format("[* {}]", item);
        }
    } else {
        return text::format("[* {}]", item);
    }
}

template <typename T> std::string cddl_map_expr(CDDLContext &context, cddl::options options) {
    using value_type  = std::remove_cvref_t<T>;
    using key_type    = std::remove_cvref_t<typename value_type::key_type>;
    using mapped_type = std::remove_cvref_t<typename value_type::mapped_type>;
    auto key          = parenthesize_choice(cddl_type_expr<key_type>(context, options));
    auto value        = parenthesize_choice(cddl_type_expr<mapped_type>(context, options));
    return text::format("{{* {} => {}}}", key, value);
}

template <std::size_t Min, std::size_t Max> std::string cddl_occurrence() { return text::format("{}*{}", Min, Max); }

template <std::size_t Min, std::size_t Max> std::string cddl_size_control(std::string_view base) {
    if constexpr (Min == Max) {
        return text::format("{} .size {}", base, Min);
    } else {
        return text::format("{} .size ({}..{})", base, Min, Max);
    }
}

template <std::size_t Min, std::size_t Max, typename T> consteval void validate_bounded_fixed_sequence() {
    using value_type = std::remove_cvref_t<T>;
    if constexpr (is_static_array<value_type>::value) {
        static_assert(Min <= is_static_array<value_type>::extent && is_static_array<value_type>::extent <= Max,
                      "bounded_size fixed array extent must be inside the configured CDDL size bounds");
    } else if constexpr (is_std_span<value_type>::value && is_std_span<value_type>::extent != std::dynamic_extent) {
        static_assert(Min <= is_std_span<value_type>::extent && is_std_span<value_type>::extent <= Max,
                      "bounded_size fixed span extent must be inside the configured CDDL size bounds");
    }
}

template <std::size_t Min, std::size_t Max, typename T> consteval void validate_bounded_fixed_string() {
    using value_type = std::remove_cvref_t<T>;
    if constexpr (is_static_array<value_type>::value) {
        static_assert(Min <= is_static_array<value_type>::extent && is_static_array<value_type>::extent <= Max,
                      "bounded_size fixed string extent must be inside the configured CDDL size bounds");
    } else if constexpr (is_std_span<value_type>::value && is_std_span<value_type>::extent != std::dynamic_extent) {
        static_assert(Min <= is_std_span<value_type>::extent && is_std_span<value_type>::extent <= Max,
                      "bounded_size fixed string extent must be inside the configured CDDL size bounds");
    }
}

template <std::size_t Min, std::size_t Max, typename T> std::string cddl_bounded_string_expr(std::string_view base) {
    using value_type = std::remove_cvref_t<T>;
    validate_bounded_fixed_string<Min, Max, value_type>();
    if constexpr (is_static_array<value_type>::value) {
        return cddl_size_control<is_static_array<value_type>::extent, is_static_array<value_type>::extent>(base);
    } else if constexpr (is_std_span<value_type>::value && is_std_span<value_type>::extent != std::dynamic_extent) {
        return cddl_size_control<is_std_span<value_type>::extent, is_std_span<value_type>::extent>(base);
    } else {
        return cddl_size_control<Min, Max>(base);
    }
}

template <typename T, std::size_t Min, std::size_t Max>
std::string cddl_bounded_sequence_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    validate_bounded_fixed_sequence<Min, Max, value_type>();
    if constexpr (is_static_array<value_type>::value ||
                  (is_std_span<value_type>::value && is_std_span<value_type>::extent != std::dynamic_extent)) {
        return cddl_sequence_expr<value_type>(context, options);
    } else {
        using item_type = std::remove_cvref_t<typename value_type::value_type>;
        auto item       = parenthesize_choice(cddl_type_expr<item_type>(context, options));
        return text::format("[{} {}]", cddl_occurrence<Min, Max>(), item);
    }
}

template <typename T, std::size_t Min, std::size_t Max> std::string cddl_bounded_map_expr(CDDLContext &context, cddl::options options) {
    using value_type  = std::remove_cvref_t<T>;
    using key_type    = std::remove_cvref_t<typename value_type::key_type>;
    using mapped_type = std::remove_cvref_t<typename value_type::mapped_type>;
    auto key          = parenthesize_choice(cddl_type_expr<key_type>(context, options));
    auto value        = parenthesize_choice(cddl_type_expr<mapped_type>(context, options));
    return text::format("{{{} {} => {}}}", cddl_occurrence<Min, Max>(), key, value);
}

template <typename T, std::size_t Min, std::size_t Max>
std::string cddl_bounded_array_range_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using item_type  = std::remove_cvref_t<typename value_type::value_type>;
    auto item        = parenthesize_choice(cddl_type_expr<item_type>(context, options));
    return text::format("[{} {}]", cddl_occurrence<Min, Max>(), item);
}

template <typename T, std::size_t Min, std::size_t Max>
std::string cddl_bounded_map_range_expr(CDDLContext &context, cddl::options options) {
    using value_type  = std::remove_cvref_t<T>;
    using key_type    = std::remove_cvref_t<typename value_type::key_type>;
    using mapped_type = std::remove_cvref_t<typename value_type::mapped_type>;
    auto key          = parenthesize_choice(cddl_type_expr<key_type>(context, options));
    auto value        = parenthesize_choice(cddl_type_expr<mapped_type>(context, options));
    return text::format("{{{} {} => {}}}", cddl_occurrence<Min, Max>(), key, value);
}

template <typename T> std::string cddl_array_range_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using item_type  = std::remove_cvref_t<typename value_type::value_type>;
    auto item        = parenthesize_choice(cddl_type_expr<item_type>(context, options));
    return text::format("[* {}]", item);
}

template <typename T> std::string cddl_map_range_expr(CDDLContext &context, cddl::options options) {
    using value_type  = std::remove_cvref_t<T>;
    using key_type    = std::remove_cvref_t<typename value_type::key_type>;
    using mapped_type = std::remove_cvref_t<typename value_type::mapped_type>;
    auto key          = parenthesize_choice(cddl_type_expr<key_type>(context, options));
    auto value        = parenthesize_choice(cddl_type_expr<mapped_type>(context, options));
    return text::format("{{* {} => {}}}", key, value);
}

template <typename T> std::string cddl_bounded_size_expr(CDDLContext &context, cddl::options options) {
    using bounded_type = std::remove_cvref_t<T>;
    using wrapped_type = std::remove_cvref_t<typename bounded_type::value_type>;
    using render_type  = std::conditional_t<IsIndefiniteWrapper<wrapped_type>, indefinite_value_t<wrapped_type>, wrapped_type>;

    if constexpr (CDDLBoundedTaggedByteStringArray<render_type>) {
        return cddl_bounded_tagged_bstr_array_expr<render_type, bounded_type::min_size, bounded_type::max_size>();
    } else if constexpr (IsBinaryString<render_type> || IsBstrRangeWrapper<render_type>) {
        return cddl_bounded_string_expr<bounded_type::min_size, bounded_type::max_size, render_type>("bstr");
    } else if constexpr (IsTextString<render_type> || IsTstrRangeWrapper<render_type>) {
        return cddl_bounded_string_expr<bounded_type::min_size, bounded_type::max_size, render_type>("tstr");
    } else if constexpr (IsArrayRangeWrapper<render_type>) {
        return cddl_bounded_array_range_expr<render_type, bounded_type::min_size, bounded_type::max_size>(context, options);
    } else if constexpr (IsMapRangeWrapper<render_type>) {
        return cddl_bounded_map_range_expr<render_type, bounded_type::min_size, bounded_type::max_size>(context, options);
    } else if constexpr (IsMap<render_type>) {
        return cddl_bounded_map_expr<render_type, bounded_type::min_size, bounded_type::max_size>(context, options);
    } else if constexpr (IsArray<render_type>) {
        return cddl_bounded_sequence_expr<render_type, bounded_type::min_size, bounded_type::max_size>(context, options);
    } else {
        static_assert(always_false<render_type>::value, "bounded_size CDDL requires a string, array, map, or explicit range wrapper");
        return {};
    }
}

#if CBOR_TAGS_HAS_NAMED_REFLECTION
inline std::string cddl_row_indent(cddl::options options, std::size_t extra_indent = 0) {
    return std::string((options.row_options.current_indent + extra_indent) * options.row_options.offset, ' ');
}

inline cddl::options cddl_nested_row_options(cddl::options options) {
    ++options.row_options.current_indent;
    return options;
}

template <typename T, std::size_t I> std::string cddl_named_member_entry(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    using tuple_type = aggregate_tuple_t<value_type>;
    using field_type = std::remove_cvref_t<std::tuple_element_t<I, tuple_type>>;

    constexpr auto raw_name = detail::aggregate_member_name<value_type, I>();
    if constexpr (IsNamedGroupWrapper<field_type>) {
        if (options.always_inline) {
            return cddl_named_group_expr<named_group_value_t<field_type>>(context, cddl_nested_row_options(options));
        }
        return ensure_cddl_named_group_definition<named_group_value_t<field_type>>(context, options, raw_name);
    } else if constexpr (IsNamedExtensionWrapper<field_type>) {
        using extension_type = named_extension_value_t<field_type>;
        static_assert(IsMap<extension_type> && IsTextString<typename extension_type::key_type>,
                      "as_named_extension requires a map with text-string keys");
        return text::format("* tstr => {}", cddl_type_expr<typename extension_type::mapped_type>(context, options));
    } else if constexpr (IsOptional<field_type>) {
        return text::format("? {}: {}", cddl_member_key(raw_name), cddl_type_expr<typename field_type::value_type>(context, options));
    } else {
        return text::format("{}: {}", cddl_member_key(raw_name), cddl_type_expr<field_type>(context, options));
    }
}

template <typename T, std::size_t... Is>
std::string cddl_named_entries(CDDLContext &context, cddl::options options, std::index_sequence<Is...>) {
    std::array<std::string, sizeof...(Is)> items{cddl_named_member_entry<T, Is>(context, options)...};
    return join_cddl(items, options.row_options.format_by_rows ? ",\n" + cddl_row_indent(options, 1) : ", ");
}

template <typename T> std::string cddl_named_body(CDDLContext &context, cddl::options options, char open, char close) {
    using value_type            = std::remove_cvref_t<T>;
    constexpr auto member_count = detail::aggregate_member_count<value_type>();
    static_assert(detail::named_fixed_member_keys_are_unique<value_type>(),
                  "as_named_map/as_named_group fixed field names must be unique after flattening as_named_group members");
    static_assert(detail::named_flattened_extension_count<value_type>() <= 1U,
                  "as_named_map/as_named_group may contain at most one as_named_extension field after flattening as_named_group members");
    if (!options.row_options.format_by_rows) {
        return text::format("{}{}{}", open, cddl_named_entries<value_type>(context, options, std::make_index_sequence<member_count>{}),
                            close);
    }

    auto entries = cddl_named_entries<value_type>(context, options, std::make_index_sequence<member_count>{});
    if (!entries.empty()) {
        entries = cddl_row_indent(options, 1) + entries;
    }
    return text::format("{}\n{}\n{}{}", open, entries, cddl_row_indent(options), close);
}

template <typename T> std::string cddl_named_map_expr(CDDLContext &context, cddl::options options) {
    return cddl_named_body<T>(context, options, '{', '}');
}

template <typename T> std::string cddl_named_group_expr(CDDLContext &context, cddl::options options) {
    return cddl_named_body<T>(context, options, '(', ')');
}

template <typename T>
std::string ensure_cddl_named_definition(CDDLContext &context, cddl::options options, std::string_view preferred_name,
                                         std::string (*key_fn)(), std::string (*expr_fn)(CDDLContext &, cddl::options)) {
    const auto key = key_fn();
    if (auto *def = context.find_by_key(key)) {
        if (def->state == CDDLContext::DefinitionState::visiting) {
            def->recursive_reference = true;
        }
        return std::string(def->name);
    }

    auto  name = unique_cddl_name(context, key, preferred_name.empty() ? cddl_type_name<T>() : preferred_name);
    auto &def  = context.reserve(key, name);
    auto  body = expr_fn(context, options);
    auto  cddl = text::format("{} = {}", name, body);
    def.cddl   = std::pmr::string(cddl, &context.memory_resource);
    def.state  = CDDLContext::DefinitionState::done;
    return std::string(def.name);
}

template <typename T>
std::string ensure_cddl_named_map_definition(CDDLContext &context, cddl::options options, std::string_view preferred_name) {
    using value_type = std::remove_cvref_t<T>;
    static_assert(IsAggregate<value_type>, "as_named_map requires an aggregate payload");
    return ensure_cddl_named_definition<value_type>(context, options, preferred_name, cddl_named_map_key<value_type>,
                                                    cddl_named_map_expr<value_type>);
}

template <typename T>
std::string ensure_cddl_named_group_definition(CDDLContext &context, cddl::options options, std::string_view preferred_name) {
    using value_type = std::remove_cvref_t<T>;
    static_assert(IsAggregate<value_type>, "as_named_group requires an aggregate payload");
    return ensure_cddl_named_definition<value_type>(context, options, preferred_name, cddl_named_group_key<value_type>,
                                                    cddl_named_group_expr<value_type>);
}
#else
template <typename T> std::string ensure_cddl_named_map_definition(CDDLContext &, cddl::options, std::string_view) {
    static_assert(always_false<std::remove_cvref_t<T>>::value,
                  "as_named_map requires named reflection (C++26 std::meta or Boost.PFR field names)");
    return {};
}

template <typename T> std::string ensure_cddl_named_group_definition(CDDLContext &, cddl::options, std::string_view) {
    static_assert(always_false<std::remove_cvref_t<T>>::value,
                  "as_named_group requires named reflection (C++26 std::meta or Boost.PFR field names)");
    return {};
}
#endif

template <typename T> std::string cddl_rule_expr(CDDLContext &context, cddl::options options, std::string_view name) {
    return text::format("{} = {}", name, cddl_aggregate_expr<T>(context, options));
}

template <typename T> std::string ensure_cddl_definition(CDDLContext &context, cddl::options options, std::string_view preferred_name) {
    using value_type = std::remove_cvref_t<T>;
    if constexpr (IsAggregate<value_type> && !is_static_tag_t<value_type>::value && !is_dynamic_tag_t<value_type>) {
        const auto key = cddl_type_key<value_type>();
        if (auto *def = context.find_by_key(key)) {
            if (def->state == CDDLContext::DefinitionState::visiting) {
                def->recursive_reference = true;
            }
            return std::string(def->name);
        }

        auto  name = unique_cddl_name(context, key, preferred_name.empty() ? cddl_type_name<value_type>() : preferred_name);
        auto &def  = context.reserve(key, name);
        auto  body = cddl_aggregate_expr<value_type>(context, options);
        if (options.always_inline && preferred_name.empty() && !def.recursive_reference) {
            context.erase_by_key(key);
            return body;
        }

        auto cddl = text::format("{} = {}", name, body);
        def.cddl  = std::pmr::string(cddl, &context.memory_resource);
        def.state = CDDLContext::DefinitionState::done;
        return std::string(def.name);
    } else {
        return cddl_type_expr<value_type>(context, options);
    }
}

template <typename T> consteval bool cddl_has_wire_type_alternative() {
    return has_matching_alternative<T, []<typename U>() { return HasCDDLWireType<U>; }>();
}

template <typename T> std::string cddl_type_expr(CDDLContext &context, cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    if constexpr (HasCDDLWireType<value_type>) {
        using wire_type = cddl::wire_type_t<value_type>;
        static_assert(!std::same_as<std::remove_cvref_t<wire_type>, value_type>, "CDDL wire type must differ from its wrapper");
        static_assert(!IsAnyHeader<wire_type> && !is_static_tag_t<wire_type>::value && !is_dynamic_tag_t<wire_type>,
                      "CDDL wire type must describe a complete CBOR item, not a header");
        return cddl_type_expr<wire_type>(context, options);
    } else if constexpr (IsDynamicBoundedSizeWrapper<value_type>) {
        static_assert(always_false<value_type>::value,
                      "dynamic_bounded_size cannot be represented by type-based CDDL; use bounded_size<T, Min, Max>");
        return {};
    } else if constexpr (IsBoundedSizeWrapper<value_type>) {
        return cddl_bounded_size_expr<value_type>(context, options);
    } else if constexpr (IsBstrRangeWrapper<value_type> || IsBinaryString<value_type>) {
        return "bstr";
    } else if constexpr (IsTstrRangeWrapper<value_type> || IsTextString<value_type>) {
        return "tstr";
    } else if constexpr (IsArrayRangeWrapper<value_type>) {
        return cddl_array_range_expr<value_type>(context, options);
    } else if constexpr (IsMapRangeWrapper<value_type>) {
        return cddl_map_range_expr<value_type>(context, options);
    } else if constexpr (IsEnum<value_type>) {
        if constexpr (cddl_enum_entry_count<value_type>() != 0) {
            if (cddl_use_named_enum<value_type>(options)) {
                if (options.always_inline) {
                    return cddl_enum_expr<value_type>(options);
                }
                return ensure_cddl_enum_definition<value_type>(context, options);
            }
        }
        return cddl_enum_underlying_expr<value_type>();
    } else if constexpr (IsUnsigned<value_type>) {
        return "uint";
    } else if constexpr (IsNegative<value_type>) {
        return "nint";
    } else if constexpr (IsSigned<value_type>) {
        return "int";
    } else if constexpr (IsIndefiniteWrapper<value_type>) {
        return cddl_type_expr<indefinite_value_t<value_type>>(context, options);
    } else if constexpr (IsOptional<value_type>) {
        static_assert(!smart_ptr::detail::has_pointer_null_wire_v<true, true, typename value_type::value_type>,
                      "CDDL std::optional<T> cannot contain a smart pointer null state because both empty states use CBOR null");
        return text::format("{} / null", cddl_type_expr<typename value_type::value_type>(context, options));
    } else if constexpr (IsSmartPointer<value_type>) {
        using element_type = smart_pointer_element_t<value_type>;
        static_assert(is_supported_smart_pointer_v<value_type>,
                      "CDDL smart pointer support requires a structurally compatible unique or shared pointer, and T must be "
                      "non-const, non-void, and non-array");
        static_assert(std::default_initializable<element_type>,
                      "CDDL smart pointer support requires default-initializable pointee types because pointer decode constructs T");
        static_assert(smart_ptr::detail::encodes_one_cbor_item<element_type>(),
                      "CDDL smart pointer pointee must encode exactly one CBOR item");
        if constexpr (IsSharedPointer<value_type>) {
            return text::format("null / #6.28({}) / #6.29(uint)", parenthesize_choice(cddl_type_expr<element_type>(context, options)));
        } else {
            static_assert(!has_known_null_wire_v<element_type>, "CDDL unique pointer cannot use T when T also has a CBOR null state");
            return text::format("{} / null", cddl_type_expr<element_type>(context, options));
        }
    } else if constexpr (CDDLTaggedByteStringArray<value_type>) {
        return cddl_tagged_bstr_array_expr<value_type>();
    } else if constexpr (CDDLHomogeneousArray<value_type>) {
        return cddl_homogeneous_array_expr<value_type>(context, options);
    } else if constexpr (CDDLMultiDimensionalArray<value_type>) {
        return cddl_multi_dimensional_array_expr<value_type>(context, options);
    } else if constexpr (IsVariant<value_type>) {
        static_assert(!cddl_has_wire_type_alternative<value_type>(),
                      "CDDL variants containing wire-type customizations require an explicit wire variant");
        return detail::with_variant_alternatives<value_type>([&context, &options]<typename... Ts>() {
            constexpr auto matching_major_types = valid_concept_mapping_array_v<value_type>;
            static_assert(matching_major_types[MajorIndex::Tag] <= 1,
                          "CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported");
            static_assert(!cddl_variant_has_tag_overlap<Ts...>(),
                          "CDDL for variant alternatives with duplicate or catch-all CBOR tag matches is unsupported");
            static_assert(matching_major_types[MajorIndex::DynamicTag] == 0,
                          "CDDL for variant alternatives with dynamic CBOR tags is unsupported");
            if constexpr ((cddl_contains_smart_pointer<Ts>() || ...)) {
                static_assert(smart_ptr::detail::pointer_variant_is_unambiguous<value_type>(),
                              "CDDL pointer variant alternatives overlap on the CBOR wire");
            }
            return join_cddl(std::array<std::string, sizeof...(Ts)>{cddl_type_expr<Ts>(context, options)...}, " / ");
        });
    } else if constexpr (IsArrayHeader<value_type>) {
        return "[* any]";
    } else if constexpr (IsMapHeader<value_type>) {
        return "{* any => any}";
    } else if constexpr (IsTagHeader<value_type>) {
        return "#6(any)";
    } else if constexpr (IsNamedMapWrapper<value_type>) {
        return ensure_cddl_named_map_definition<named_map_value_t<value_type>>(context, options);
    } else if constexpr (IsNamedGroupWrapper<value_type>) {
        return ensure_cddl_named_group_definition<named_group_value_t<value_type>>(context, options);
    } else if constexpr (IsNamedExtensionWrapper<value_type>) {
        static_assert(always_false<value_type>::value, "as_named_extension is only valid inside as_named_map aggregates");
        return {};
    } else if constexpr (IsMap<value_type>) {
        return cddl_map_expr<value_type>(context, options);
    } else if constexpr (IsArray<value_type>) {
        return cddl_sequence_expr<value_type>(context, options);
    } else if constexpr (is_static_tag_t<value_type>::value || is_dynamic_tag_t<value_type>) {
        return cddl_tag_prefix<value_type>();
    } else if constexpr (is_cddl_tag_only_tuple_v<value_type>) {
        static_assert(always_false<value_type>::value, "tag-only tuple has no CBOR payload; CDDL schema unsupported");
        return {};
    } else if constexpr (IsTuple<value_type>) {
        return cddl_tuple_expr<value_type>(context, options);
    } else if constexpr (IsAggregate<value_type>) {
        return ensure_cddl_definition<value_type>(context, options);
    } else if constexpr (IsSimple<value_type>) {
        if constexpr (IsBool<value_type>) {
            return "bool";
        } else if constexpr (IsFloat16<value_type>) {
            return "float16";
        } else if constexpr (IsFloat32<value_type>) {
            return "float32";
        } else if constexpr (IsFloat64<value_type>) {
            return "float64";
        } else if constexpr (IsNull<value_type>) {
            return "null";
        } else {
            return "#7.<0..23 / 32..255>";
        }
    } else {
        return cddl_type_name<value_type>();
    }
}

} // namespace cbor::tags::detail
