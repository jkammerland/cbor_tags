#pragma once

#include "cbor_tags/detail/text_format.h"

#include <cstddef>
#include <functional>
#include <limits>
#include <string_view>
#include <type_traits>

namespace cbor::tags {

namespace text = detail::text_format;

enum class AnnotationMode { no_annotation, smart };

struct AnnotationOptions {
    bool        diagnostic_data{false};
    std::size_t current_indent{0};
    std::size_t offset{0};
    // Maximum bytes per output line; max_structure_depth limits CBOR nesting.
    std::size_t    max_bytes_per_line{std::numeric_limits<std::size_t>::max()};
    AnnotationMode mode{AnnotationMode::smart};
    std::size_t    annotation_column{61};
    std::size_t    indent_width{3};
    std::size_t    comment_indent_width{2};
    std::size_t    max_structure_depth{64};
    std::size_t    max_input_size{std::numeric_limits<std::size_t>::max()};
    std::size_t    max_output_size{std::numeric_limits<std::size_t>::max()};
};

namespace cddl {

enum class enum_mode { underlying_integer, named_values };

struct options {
    struct RowOptions {
        bool        format_by_rows{true};
        std::size_t offset{2};
        std::size_t current_indent{0};
    } row_options;
    bool             always_inline{false};
    std::string_view root_name{};
    cddl::enum_mode  enum_mode{cddl::enum_mode::underlying_integer};
    bool             label_array_fields{false};
};

} // namespace cddl

struct DiagnosticOptions {
    struct RowOptions {
        bool        format_by_rows{true};
        bool        override_array_by_columns{false};
        std::size_t offset{2};
        std::size_t current_indent{0};
    } row_options;

    bool        check_tstr_utf8{false};
    std::size_t max_depth{64};
    std::size_t current_depth{0};
};

template <typename T>
concept IsReferenceWrapper = std::is_same_v<T, std::reference_wrapper<typename T::type>>;

} // namespace cbor::tags
