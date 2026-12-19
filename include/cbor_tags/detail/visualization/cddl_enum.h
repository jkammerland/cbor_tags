#pragma once

#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_reflection.h"
#include "cbor_tags/detail/visualization/cddl_context.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef CBOR_TAGS_USE_MAGIC_ENUM_NAMES
#define CBOR_TAGS_USE_MAGIC_ENUM_NAMES 0
#endif

#if CBOR_TAGS_USE_MAGIC_ENUM_NAMES
#if !__has_include(<magic_enum/magic_enum.hpp>)
#error "CBOR_TAGS_USE_MAGIC_ENUM_NAMES requires magic_enum with <magic_enum/magic_enum.hpp>"
#endif
#include <magic_enum/magic_enum.hpp>
#define CBOR_TAGS_HAS_MAGIC_ENUM_NAMES 1
#else
#define CBOR_TAGS_HAS_MAGIC_ENUM_NAMES 0
#endif

namespace cbor::tags {
template <typename T> constexpr auto getName();
}

namespace cbor::tags::detail {

template <typename T> consteval std::size_t cddl_std_enum_entry_count() {
#if CBOR_TAGS_HAS_STD_REFLECTION
    using value_type = std::remove_cvref_t<T>;
    return std::meta::enumerators_of(^^value_type).size();
#else
    return 0;
#endif
}

template <typename T> std::string cddl_enum_value_literal(T value);

template <typename T> struct cddl_enum_item {
    T                value;
    std::string_view name;
};

template <typename T> bool cddl_enum_value_less(T lhs, T rhs) {
    using underlying_type = std::underlying_type_t<std::remove_cvref_t<T>>;
    if constexpr (std::is_signed_v<underlying_type>) {
        return static_cast<std::intmax_t>(static_cast<underlying_type>(lhs)) <
               static_cast<std::intmax_t>(static_cast<underlying_type>(rhs));
    } else {
        return static_cast<std::uintmax_t>(static_cast<underlying_type>(lhs)) <
               static_cast<std::uintmax_t>(static_cast<underlying_type>(rhs));
    }
}

template <typename T> std::vector<std::string> cddl_enum_items_to_cddl(std::vector<cddl_enum_item<T>> items) {
    std::stable_sort(items.begin(), items.end(),
                     [](const auto &lhs, const auto &rhs) { return cddl_enum_value_less(lhs.value, rhs.value); });

    std::vector<std::string> cddl_items;
    cddl_items.reserve(items.size());
    for (const auto &[value, name] : items) {
        cddl_items.push_back(text::format("{}: {}", cddl_member_key(name), cddl_enum_value_literal(value)));
    }
    return cddl_items;
}

#if CBOR_TAGS_HAS_STD_REFLECTION
template <typename T, std::size_t I> consteval std::meta::info cddl_std_enum_entry() {
    using value_type = std::remove_cvref_t<T>;
    return std::meta::enumerators_of(^^value_type)[I];
}

template <typename T, std::size_t I> consteval std::string_view cddl_std_enum_entry_name() {
    return std::meta::identifier_of(cddl_std_enum_entry<T, I>());
}

template <typename T, std::size_t I> consteval std::remove_cvref_t<T> cddl_std_enum_entry_value() {
    return std::meta::extract<std::remove_cvref_t<T>>(cddl_std_enum_entry<T, I>());
}

template <typename T, std::size_t... Is>
std::vector<cddl_enum_item<std::remove_cvref_t<T>>> cddl_std_enum_items(std::index_sequence<Is...>) {
    using value_type = std::remove_cvref_t<T>;
    std::vector<cddl_enum_item<value_type>> items;
    items.reserve(sizeof...(Is));
    (items.push_back({cddl_std_enum_entry_value<T, Is>(), cddl_std_enum_entry_name<T, Is>()}), ...);
    return items;
}
#endif

template <typename T> constexpr std::size_t cddl_enum_entry_count() {
#if CBOR_TAGS_HAS_STD_REFLECTION
    return cddl_std_enum_entry_count<std::remove_cvref_t<T>>();
#elif CBOR_TAGS_HAS_MAGIC_ENUM_NAMES
    return magic_enum::enum_count<std::remove_cvref_t<T>>();
#else
    return 0;
#endif
}

template <typename T> std::string cddl_enum_value_literal(T value) {
    using underlying_type = std::underlying_type_t<std::remove_cvref_t<T>>;
    const auto underlying = static_cast<underlying_type>(value);
    if constexpr (IsBool<underlying_type>) {
        return underlying ? "true" : "false";
    } else if constexpr (std::is_signed_v<underlying_type>) {
        return text::format("{}", static_cast<std::intmax_t>(underlying));
    } else {
        return text::format("{}", static_cast<std::uintmax_t>(underlying));
    }
}

template <typename T> std::vector<std::string> cddl_enum_items() {
#if CBOR_TAGS_HAS_STD_REFLECTION
    return cddl_enum_items_to_cddl(
        cddl_std_enum_items<std::remove_cvref_t<T>>(std::make_index_sequence<cddl_enum_entry_count<std::remove_cvref_t<T>>()>{}));
#elif CBOR_TAGS_HAS_MAGIC_ENUM_NAMES
    using value_type = std::remove_cvref_t<T>;
    std::vector<cddl_enum_item<value_type>> items;
    if constexpr (cddl_enum_entry_count<value_type>() != 0) {
        constexpr auto entries = magic_enum::enum_entries<value_type>();
        items.reserve(entries.size());
        for (const auto &[value, name] : entries) {
            items.push_back({value, name});
        }
    }
    return cddl_enum_items_to_cddl(std::move(items));
#else
    return {};
#endif
}

template <typename T> bool cddl_use_named_enum(cddl::options options) {
    return options.enum_mode == cddl::enum_mode::named_values && cddl_enum_entry_count<T>() != 0;
}

template <typename T> std::string cddl_enum_underlying_expr() { return getName<std::underlying_type_t<std::remove_cvref_t<T>>>(); }

template <typename T> std::string cddl_enum_expr(cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    auto items       = cddl_enum_items<value_type>();

    if (items.empty()) {
        return cddl_enum_underlying_expr<value_type>();
    }
    if (!options.row_options.format_by_rows) {
        return "&(" + join_cddl(items, ", ") + ")";
    }

    auto       result = std::string("&(\n");
    const auto indent = std::string(options.row_options.offset, ' ');
    result += indent;
    result += join_cddl(items, ",\n" + indent);
    result += "\n)";
    return result;
}

template <typename T>
std::string ensure_cddl_enum_definition(CDDLContext &context, cddl::options options, std::string_view preferred_name = {}) {
    using value_type = std::remove_cvref_t<T>;
    static_assert(IsEnum<value_type>, "CDDL enum definitions require an enum type");

    const auto key = cddl_enum_key<value_type>();
    if (auto *def = context.find_by_key(key)) {
        return std::string(def->name);
    }

    auto  name = unique_cddl_name(context, key, preferred_name.empty() ? cddl_type_name<value_type>() : preferred_name);
    auto &def  = context.reserve(key, name);
    auto  cddl = text::format("{} = {}", name, cddl_enum_expr<value_type>(options));
    def.cddl   = std::pmr::string(cddl, &context.memory_resource);
    def.state  = CDDLContext::DefinitionState::done;
    return std::string(def.name);
}

} // namespace cbor::tags::detail
