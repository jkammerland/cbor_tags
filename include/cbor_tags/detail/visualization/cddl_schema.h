#pragma once

#include "cbor_tags/detail/visualization/cddl_expressions.h"

#include <iterator>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace cbor::tags::detail {

template <typename Context> decltype(auto) cddl_context_ref(Context &context) {
    if constexpr (IsReferenceWrapper<Context>) {
        return context.get();
    } else {
        return (context);
    }
}

inline void reject_unavailable_cddl_array_field_labels(cddl::options options) {
#if CBOR_TAGS_HAS_NAMED_REFLECTION
    (void)options;
#else
    if (options.label_array_fields) {
        throw std::invalid_argument("cddl::options::label_array_fields requires named reflection");
    }
#endif
}

template <typename T> std::string root_rule_name(cddl::options options) {
    using value_type = std::remove_cvref_t<T>;
    if (!options.root_name.empty()) {
        return sanitize_cddl_id(options.root_name);
    } else if constexpr (IsEnum<value_type>) {
        if (cddl_use_named_enum<value_type>(options)) {
            return cddl_type_name<value_type>();
        }
        return "root";
    } else if constexpr (IsAggregate<value_type> && !is_static_tag_t<value_type>::value && !is_dynamic_tag_t<value_type>) {
        return cddl_type_name<value_type>();
    } else {
        return "root";
    }
}

template <typename T> std::string tag_marker_root_expr(CDDLContext &context, cddl::options options) {
    (void)context;
    (void)options;
    return text::format("{}(any)", cddl_tag_prefix<std::remove_cvref_t<T>>());
}

template <typename OutputBuffer> void emit_cddl_root_definition(OutputBuffer &output_buffer, std::string_view definition) {
    text::format_to(std::back_inserter(output_buffer), "{}", definition);
}

template <typename T, typename OutputBuffer>
void cddl_schema_root_expr_to(OutputBuffer &output_buffer, CDDLContext &cddl_context, cddl::options options) {
    using value_type       = std::remove_cvref_t<T>;
    auto root_name         = root_rule_name<value_type>(options);
    auto root_key          = text::format("__cddl_root:{}", root_name);
    bool reserved_root_key = false;
    if (!options.root_name.empty()) {
        reject_explicit_root_name_collision(cddl_context, {.key = root_key, .name = root_name});
    } else if (is_cddl_prelude_rule_name(root_name) || cddl_context.contains_name(root_name)) {
        root_name = unique_cddl_name(cddl_context, root_key, root_name);
        root_key  = text::format("__cddl_root:{}", root_name);
    }
    if (!cddl_context.contains_name(root_name)) {
        (void)cddl_context.reserve(root_key, root_name);
        reserved_root_key = true;
    }
    auto root_expr = cddl_type_expr<value_type>(cddl_context, options);
    if (reserved_root_key) {
        cddl_context.erase_by_key(root_key);
    }
    text::format_to(std::back_inserter(output_buffer), "{} = {}", root_name, root_expr);
}

template <typename T, typename OutputBuffer, typename Context>
auto cddl_schema_to_impl(OutputBuffer &output_buffer, cddl::options options, Context &context) {
    using value_type   = std::remove_cvref_t<T>;
    auto &cddl_context = cddl_context_ref(context);
    debug::println("cddl::schema_to: {}", detail::short_type_name<T>());

    if (!options.root_name.empty() && is_cddl_prelude_rule_name(sanitize_cddl_id(options.root_name))) {
        throw std::invalid_argument(text::format("CDDL root_name '{}' collides with a CDDL prelude rule", options.root_name));
    }

    const auto emit_root_expression = [&] { cddl_schema_root_expr_to<value_type, OutputBuffer>(output_buffer, cddl_context, options); };

    // Wire types must override the reflected root categories before the common fallback.
    // NOLINTNEXTLINE(bugprone-branch-clone)
    if constexpr (HasCDDLWireType<value_type>) {
        emit_root_expression();
    } else if constexpr (IsNamedMapWrapper<value_type>) {
        using named_value_type = named_map_value_t<value_type>;
        const auto requested_root_name =
            options.root_name.empty() ? cddl_type_name<named_value_type>() : sanitize_cddl_id(options.root_name);
        const auto root_key = cddl_named_map_key<named_value_type>();
        if (!options.root_name.empty()) {
            reject_explicit_root_name_collision(cddl_context, {.key = root_key, .name = requested_root_name});
        }
        (void)ensure_cddl_named_map_definition<named_value_type>(cddl_context, options, requested_root_name);
        if (const auto *root_def = cddl_context.find_by_key(root_key); root_def != nullptr) {
            emit_cddl_root_definition(output_buffer, std::string_view{root_def->cddl.data(), root_def->cddl.size()});
        }
    } else if constexpr (IsNamedGroupWrapper<value_type>) {
        using named_value_type = named_group_value_t<value_type>;
        const auto requested_root_name =
            options.root_name.empty() ? cddl_type_name<named_value_type>() : sanitize_cddl_id(options.root_name);
        const auto root_key = cddl_named_group_key<named_value_type>();
        if (!options.root_name.empty()) {
            reject_explicit_root_name_collision(cddl_context, {.key = root_key, .name = requested_root_name});
        }
        (void)ensure_cddl_named_group_definition<named_value_type>(cddl_context, options, requested_root_name);
        if (const auto *root_def = cddl_context.find_by_key(root_key); root_def != nullptr) {
            emit_cddl_root_definition(output_buffer, std::string_view{root_def->cddl.data(), root_def->cddl.size()});
        }
    } else if constexpr (IsEnum<value_type>) {
        if (cddl_use_named_enum<value_type>(options) && !options.always_inline) {
            const auto requested_root_name = options.root_name.empty() ? cddl_type_name<value_type>() : sanitize_cddl_id(options.root_name);
            const auto root_key            = cddl_enum_key<value_type>();
            if (!options.root_name.empty()) {
                reject_explicit_root_name_collision(cddl_context, {.key = root_key, .name = requested_root_name});
            }
            (void)ensure_cddl_enum_definition<value_type>(cddl_context, options, requested_root_name);
            if (const auto *root_def = cddl_context.find_by_key(root_key); root_def != nullptr) {
                emit_cddl_root_definition(output_buffer, std::string_view{root_def->cddl.data(), root_def->cddl.size()});
            }
        } else {
            emit_root_expression();
        }
    } else if constexpr (IsAggregate<value_type> && !is_static_tag_t<value_type>::value && !is_dynamic_tag_t<value_type>) {
        static_assert(!is_empty_cddl_aggregate_v<value_type>, "empty aggregate has no CBOR data item shape; CDDL schema unsupported");
        const auto requested_root_name = root_rule_name<value_type>(options);
        const auto root_key            = cddl_type_key<value_type>();
        if (!options.root_name.empty()) {
            reject_explicit_root_name_collision(cddl_context, {.key = root_key, .name = requested_root_name});
        }
        const auto  root_name = ensure_cddl_definition<value_type>(cddl_context, options, requested_root_name);
        const auto *root_def  = cddl_context.find_by_key(root_key);
        if (root_def != nullptr) {
            emit_cddl_root_definition(output_buffer, std::string_view{root_def->cddl.data(), root_def->cddl.size()});
        } else {
            const auto definition = text::format("{} = {}", root_name, cddl_aggregate_expr<value_type>(cddl_context, options));
            emit_cddl_root_definition(output_buffer, definition);
        }
    } else if constexpr (is_static_tag_t<value_type>::value || is_dynamic_tag_t<value_type>) {
        const auto definition =
            text::format("{} = {}", root_rule_name<value_type>(options), tag_marker_root_expr<value_type>(cddl_context, options));
        emit_cddl_root_definition(output_buffer, definition);
    } else {
        emit_root_expression();
    }

    if constexpr (!IsReferenceWrapper<Context>) {
        std::string root_key;
        if constexpr (IsNamedMapWrapper<value_type>) {
            root_key = cddl_named_map_key<named_map_value_t<value_type>>();
        } else if constexpr (IsNamedGroupWrapper<value_type>) {
            root_key = cddl_named_group_key<named_group_value_t<value_type>>();
        } else if constexpr (IsEnum<value_type>) {
            if (cddl_use_named_enum<value_type>(options) && !options.always_inline) {
                root_key = cddl_enum_key<value_type>();
            }
        } else if constexpr (IsAggregate<value_type> && !is_static_tag_t<value_type>::value && !is_dynamic_tag_t<value_type>) {
            root_key = cddl_type_key<value_type>();
        }

        for (const auto &def : cddl_context.definitions | std::views::reverse) {
            const std::string_view key{def.key.data(), def.key.size()};
            if (key != root_key && def.state == CDDLContext::DefinitionState::done) {
                text::format_to(std::back_inserter(output_buffer), "\n{}", def.cddl);
            }
        }
    }
}

} // namespace cbor::tags::detail
