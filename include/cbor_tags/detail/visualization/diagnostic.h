#pragma once

#include "cbor_tags/cbor_traversal.h"
#include "cbor_tags/detail/visualization/format.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <ranges>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace cbor::tags::detail {

// This stack records presentation state only. The shared walker owns all input
// consumption, child counts, and validation of container boundaries.
template <typename OutputBuffer> struct diagnostic_renderer {
    enum class item_kind { array, map, tag, text, binary };
    struct frame {
        item_kind     kind;
        bool          indefinite{};
        bool          rows{};
        std::size_t   indent{};
        std::size_t   children{};
        std::uint64_t payload_size{};
    };

    OutputBuffer      &output_buffer;
    DiagnosticOptions  options;
    bool               sequence{};
    bool               emitted{};
    std::size_t        row_depth{};
    std::vector<frame> frames{};

    void check_depth(std::size_t depth) const {
        if (options.current_depth >= options.max_depth || depth >= options.max_depth - options.current_depth) {
            throw std::runtime_error("CBOR diagnostic nesting depth exceeded");
        }
    }

    [[nodiscard]] std::string indent(std::size_t levels) const {
        const auto size = visualization_size_mul(options.row_options.offset, levels);
        ensure_visualization_capacity(output_buffer, size);
        std::string result(size, ' ');
        return result;
    }

    void before_item() {
        if (frames.empty()) {
            if (sequence && emitted) {
                append_diagnostic_separator(output_buffer, options.row_options.format_by_rows);
            }
            return;
        }
        const auto &parent = frames.back();
        if (parent.kind == item_kind::array || parent.kind == item_kind::map) {
            if (parent.kind == item_kind::map && parent.children % 2U != 0U) {
                return;
            }
            if (parent.children != 0U) {
                append_diagnostic_separator(output_buffer, parent.rows);
            }
            if (parent.rows) {
                text::format_to(std::back_inserter(output_buffer), "{}", indent(visualization_size_add(parent.indent, 1U)));
            }
        } else if (parent.kind == item_kind::text || parent.kind == item_kind::binary) {
            if (parent.children != 0U) {
                append_diagnostic_separator(output_buffer, false);
            } else {
                text::format_to(std::back_inserter(output_buffer), "(_ ");
            }
        }
    }

    void complete_item() {
        if (frames.empty()) {
            emitted = true;
            return;
        }
        auto &parent = frames.back();
        ++parent.children;
        if (parent.kind == item_kind::map && parent.children % 2U != 0U) {
            text::format_to(std::back_inserter(output_buffer), ": ");
        }
    }

    template <typename T> void scalar(const T &arg) {
        if constexpr (std::same_as<T, indefinite_break>) {
            throw std::runtime_error("CBOR break outside indefinite item");
        } else if constexpr (IsUnsigned<T>) {
            text::format_to(std::back_inserter(output_buffer), "{}", arg);
        } else if constexpr (IsNegative<T>) {
            text::format_to(std::back_inserter(output_buffer), "{}", negative_diagnostic_text(arg));
        } else if constexpr (IsSimple<T>) {
            if constexpr (IsBool<T>) {
                text::format_to(std::back_inserter(output_buffer), "{}", arg ? "true" : "false");
            } else if constexpr (IsNull<T>) {
                text::format_to(std::back_inserter(output_buffer), "null");
            } else if constexpr (std::same_as<T, float16_t> || std::same_as<T, float>) {
                text::format_to(std::back_inserter(output_buffer), "{}", static_cast<double>(arg));
            } else if constexpr (std::same_as<T, double>) {
                text::format_to(std::back_inserter(output_buffer), "{}", arg);
            } else if constexpr (std::same_as<T, simple>) {
                if (arg.value == static_cast<simple::value_type>(SimpleType::Undefined)) {
                    text::format_to(std::back_inserter(output_buffer), "undefined");
                } else {
                    text::format_to(std::back_inserter(output_buffer), "simple({})", arg.value);
                }
            } else {
                text::format_to(std::back_inserter(output_buffer), "simple");
            }
        } else {
            text::format_to(std::back_inserter(output_buffer), "unknown");
        }
    }

    template <typename T> void begin(const T &arg, std::size_t depth) {
        before_item();
        check_depth(depth);
        frame item{.kind = item_kind::tag, .indent = visualization_size_add(options.row_options.current_indent, row_depth)};
        if constexpr (IsArrayHeader<T> || IsMapHeader<T>) {
            item.kind       = IsArrayHeader<T> ? item_kind::array : item_kind::map;
            item.indefinite = arg.indefinite;
            item.rows       = options.row_options.format_by_rows && (IsMapHeader<T> || !options.row_options.override_array_by_columns);
            text::format_to(std::back_inserter(output_buffer), "{}{}{}", IsArrayHeader<T> ? "[" : "{", arg.indefinite ? "_ " : "",
                            item.rows ? "\n" : "");
            ++row_depth;
        } else if constexpr (IsTextHeader<T> || IsBinaryHeader<T>) {
            item.kind         = IsTextHeader<T> ? item_kind::text : item_kind::binary;
            item.indefinite   = arg.indefinite;
            item.payload_size = arg.size;
        } else if constexpr (IsTagHeader<T>) {
            text::format_to(std::back_inserter(output_buffer), "{}(", arg.tag);
        }
        frames.push_back(item);
    }

    template <typename Range> void payload(const Range &range) {
        if (frames.back().kind == item_kind::text) {
            if (options.check_tstr_utf8 && !is_valid_utf8(range)) {
                text::format_to(std::back_inserter(output_buffer), "non-utf8({})", frames.back().payload_size);
            } else {
                append_escaped_diagnostic_text(output_buffer, std::ranges::begin(range), std::ranges::end(range));
            }
        } else {
            text::format_to(std::back_inserter(output_buffer), "h'");
            for (const auto value : range) {
                text::format_to(std::back_inserter(output_buffer), "{:02x}", utf8_byte(value));
            }
            text::format_to(std::back_inserter(output_buffer), "'");
        }
    }

    void end() {
        const auto item = frames.back();
        frames.pop_back();
        if (item.kind == item_kind::array || item.kind == item_kind::map) {
            --row_depth;
            if (item.rows && item.children != 0U) {
                // Bound the leading newline and padding together before allocating.
                const auto padding = visualization_size_mul(options.row_options.offset, item.indent);
                ensure_visualization_capacity(output_buffer, visualization_size_add(padding, 1U));
                text::format_to(std::back_inserter(output_buffer), "\n{}", std::string(padding, ' '));
            }
            text::format_to(std::back_inserter(output_buffer), "{}", item.kind == item_kind::array ? "]" : "}");
        } else if (item.kind == item_kind::tag) {
            text::format_to(std::back_inserter(output_buffer), ")");
        } else if (item.indefinite) {
            // RFC 8949 section 8.1 distinguishes zero chunks from an empty chunk.
            text::format_to(std::back_inserter(output_buffer), "{}",
                            item.children != 0U            ? ")"
                            : item.kind == item_kind::text ? "\"\"_"
                                                           : "''_");
        }
        complete_item();
    }

    template <typename T, typename Iterator> void operator()(const T &arg, const walk_context<Iterator> &context) {
        if constexpr (IsAnyHeader<T>) {
            if (context.kind == walk_event_kind::enter) {
                begin(arg, context.depth);
            } else if (context.kind == walk_event_kind::leave) {
                end();
            }
        } else if constexpr (std::ranges::input_range<T>) {
            payload(arg);
        } else {
            before_item();
            scalar(arg);
            complete_item();
        }
    }

    [[noreturn]] void fail(const walk_failure &failure) {
        if (failure.reason == walk_failure_reason::unexpected_break) {
            before_item();
            throw std::runtime_error("CBOR break outside indefinite item");
        }
        if (failure.reason == walk_failure_reason::invalid_chunk) {
            throw std::runtime_error("Invalid indefinite CBOR diagnostic string chunk");
        }
        if (frames.empty()) {
            throw std::runtime_error("Malformed CBOR diagnostic top-level item");
        }
        const auto &parent = frames.back();
        switch (parent.kind) {
        case item_kind::map:
            throw std::runtime_error(parent.children % 2U == 0U ? "Malformed CBOR diagnostic map key"
                                                                : "Malformed CBOR diagnostic map value");
        case item_kind::array: throw std::runtime_error(text::format("Malformed CBOR diagnostic array item {}", parent.children));
        case item_kind::tag: throw std::runtime_error("Malformed CBOR diagnostic tag payload");
        case item_kind::text:
        case item_kind::binary: throw std::runtime_error("Unterminated indefinite CBOR diagnostic string");
        }
        throw std::runtime_error("Malformed CBOR diagnostic item");
    }

    template <typename Walk> void render(Walk &&walk) {
        walk_failure failure;
        status_code  status;
        try {
            status = std::forward<Walk>(walk)(*this, &failure);
        } catch (const std::runtime_error &) {
            if (failure.reason != walk_failure_reason::none && failure.reason != walk_failure_reason::payload) {
                fail(failure);
            }
            throw;
        }
        if (status != status_code::success) {
            fail(failure);
        }
    }
};

} // namespace cbor::tags::detail
