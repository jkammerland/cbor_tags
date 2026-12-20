#pragma once

#include "cbor_tags/cbor_tags_config.h"
#include "cbor_tags/detail/type_name.h"
#include "cbor_tags/detail/visualization/types.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <deque>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace cbor::tags::detail {

struct CDDLContext;

template <typename T> std::string ensure_cddl_definition(CDDLContext &context, cddl::options options, std::string_view preferred_name = {});

struct CDDLContext {
    enum class DefinitionState { visiting, done };

    struct definition_cddl_pair {
        std::pmr::string key;
        std::pmr::string name;
        std::pmr::string cddl;
        DefinitionState  state{DefinitionState::visiting};
        bool             recursive_reference{false};

        definition_cddl_pair() = default;

        definition_cddl_pair(std::pmr::string key_, std::pmr::string name_, std::pmr::string cddl_,
                             DefinitionState state_ = DefinitionState::visiting, bool recursive_reference_ = false)
            : key(std::move(key_)), name(std::move(name_)), cddl(std::move(cddl_)), state(state_),
              recursive_reference(recursive_reference_) {}
    };

    std::array<std::byte, 2000>           buffer;
    std::pmr::monotonic_buffer_resource   memory_resource{buffer.data(), buffer.size()};
    std::pmr::deque<definition_cddl_pair> definitions{&memory_resource};

    CDDLContext() = default;

    explicit CDDLContext(const CDDLContext &other) {
        for (const auto &def : other.definitions) {
            debug::println("copying definition: {} -> {}", def.name, def.cddl);
            definitions.emplace_back(std::pmr::string(def.key, &memory_resource), std::pmr::string(def.name, &memory_resource),
                                     std::pmr::string(def.cddl, &memory_resource), def.state, def.recursive_reference);
        }
    }

    template <typename T> bool contains(const T &name) const {
        const std::string_view expected{name.data(), name.size()};
        for (const auto &def : definitions) {
            const std::string_view actual_key{def.key.data(), def.key.size()};
            const std::string_view actual_name{def.name.data(), def.name.size()};
            if (actual_key == expected || actual_name == expected) {
                return true;
            }
        }
        return false;
    }

    definition_cddl_pair *find_by_key(std::string_view key) {
        for (auto &def : definitions) {
            if (std::string_view{def.key.data(), def.key.size()} == key) {
                return &def;
            }
        }
        return nullptr;
    }

    const definition_cddl_pair *find_by_key(std::string_view key) const {
        for (const auto &def : definitions) {
            if (std::string_view{def.key.data(), def.key.size()} == key) {
                return &def;
            }
        }
        return nullptr;
    }

    const definition_cddl_pair *find_by_name(std::string_view name) const {
        for (const auto &def : definitions) {
            if (std::string_view{def.name.data(), def.name.size()} == name) {
                return &def;
            }
        }
        return nullptr;
    }

    bool contains_name(std::string_view name) const {
        for (const auto &def : definitions) {
            if (std::string_view{def.name.data(), def.name.size()} == name) {
                return true;
            }
        }
        return false;
    }

    definition_cddl_pair &reserve(std::string_view key, std::string_view name) {
        definitions.emplace_back(std::pmr::string(key, &memory_resource), std::pmr::string(name, &memory_resource),
                                 std::pmr::string(&memory_resource), DefinitionState::visiting);
        return definitions.back();
    }

    bool erase_by_key(std::string_view key) {
        for (auto it = definitions.begin(); it != definitions.end(); ++it) {
            if (std::string_view{it->key.data(), it->key.size()} == key) {
                definitions.erase(it);
                return true;
            }
        }
        return false;
    }

    void clear() {
        std::destroy_at(std::addressof(definitions));
        memory_resource.release();
        std::construct_at(std::addressof(definitions), &memory_resource);
    }

    template <typename T, typename Context> void register_type(cddl::options options, Context context) {
        (void)context;
        (void)ensure_cddl_definition<std::remove_cvref_t<T>>(*this, options);
    }
};

constexpr bool is_cddl_id_start(char value) {
    return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') || value == '_' || value == '$' || value == '@';
}

constexpr bool is_cddl_id_continue(char value) { return is_cddl_id_start(value) || (value >= '0' && value <= '9'); }

inline bool is_valid_cddl_id(std::string_view raw) {
    if (raw.empty() || !is_cddl_id_start(raw.front())) {
        return false;
    }
    return std::ranges::all_of(raw.substr(1), is_cddl_id_continue);
}

inline bool is_cddl_prelude_rule_name(std::string_view name) {
    static constexpr std::string_view names[] = {
        "any",     "uint",         "nint",       "int",    "bstr",      "bytes",    "tstr",         "text",     "tdate",   "time",
        "number",  "biguint",      "bignint",    "bigint", "integer",   "unsigned", "decfrac",      "bigfloat", "eb64url", "eb64legacy",
        "eb16",    "encoded-cbor", "uri",        "b64url", "b64legacy", "regexp",   "mime-message", "cbor-any", "float16", "float32",
        "float64", "float16-32",   "float32-64", "float",  "false",     "true",     "bool",         "nil",      "null",    "undefined"};
    return std::ranges::find(names, name) != std::end(names);
}

inline std::string sanitize_cddl_id(std::string_view raw) {
    std::string result;
    result.reserve(raw.size());

    for (const auto value : raw) {
        result += is_cddl_id_continue(value) ? value : '_';
    }
    while (!result.empty() && result.front() == '_') {
        result.erase(result.begin());
    }
    if (result.empty()) {
        result = "type";
    }
    if (!is_cddl_id_start(result.front())) {
        result.insert(0, "type_");
    }
    return result;
}

template <typename T> std::string cddl_type_key() { return std::string(detail::full_type_name<std::remove_cvref_t<T>>()); }

template <typename T> std::string cddl_type_name() { return sanitize_cddl_id(detail::short_type_name<std::remove_cvref_t<T>>()); }

inline std::string quote_cddl_text(std::string_view raw) {
    std::string result = "\"";
    for (const auto value : raw) {
        switch (value) {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default: result += value; break;
        }
    }
    result += "\"";
    return result;
}

inline std::string cddl_member_key(std::string_view raw) { return is_valid_cddl_id(raw) ? std::string(raw) : quote_cddl_text(raw); }

template <typename T> std::string cddl_named_map_key() { return "__cddl_named_map:" + cddl_type_key<T>(); }

template <typename T> std::string cddl_named_group_key() { return "__cddl_named_group:" + cddl_type_key<T>(); }

template <typename T> std::string cddl_enum_key() { return "__cddl_enum:" + cddl_type_key<T>(); }

template <typename T, std::size_t I> std::string cddl_array_field_alias_key() {
    return text::format("__cddl_array_field:{}:{}", cddl_type_key<T>(), I);
}

inline std::string unique_cddl_name(CDDLContext &context, std::string_view key, std::string_view preferred_name) {
    const auto available = [&](std::string_view name) { return !is_cddl_prelude_rule_name(name) && !context.contains_name(name); };

    auto preferred = sanitize_cddl_id(preferred_name.empty() ? key : preferred_name);
    if (available(preferred)) {
        return preferred;
    }

    auto fallback = sanitize_cddl_id(key);
    if (available(fallback)) {
        return fallback;
    }

    for (std::size_t suffix = 2;; ++suffix) {
        auto candidate = text::format("{}_{}", fallback, suffix);
        if (available(candidate)) {
            return candidate;
        }
    }
}

inline std::string parenthesize_choice(std::string value) {
    if (value.find(" / ") == std::string::npos) {
        return value;
    }
    return "(" + value + ")";
}

template <std::size_t N> std::string join_cddl(const std::array<std::string, N> &items, std::string_view separator) {
    std::string result;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) {
            result += separator;
        }
        result += items[i];
    }
    return result;
}

inline std::string join_cddl(const std::vector<std::string> &items, std::string_view separator) {
    std::string result;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) {
            result += separator;
        }
        result += items[i];
    }
    return result;
}

} // namespace cbor::tags::detail
