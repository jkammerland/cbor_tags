#pragma once

#include "cbor_tags/cbor_integer.h"
#include "cbor_tags/detail/visualization/types.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>

namespace cbor::tags {

template <typename OutputBuffer> void append_diagnostic_separator(OutputBuffer &output_buffer, bool format_by_rows) {
    text::format_to(std::back_inserter(output_buffer), "{}", format_by_rows ? ",\n" : ", ");
}

template <typename OutputBuffer, typename Iterator>
void append_escaped_diagnostic_text(OutputBuffer &output_buffer, Iterator begin, const Iterator &end) {
    text::format_to(std::back_inserter(output_buffer), "\"");
    for (; begin != end; ++begin) {
        const auto value = static_cast<unsigned char>(*begin);
        switch (value) {
        case '"': text::format_to(std::back_inserter(output_buffer), "\\\""); break;
        case '\\': text::format_to(std::back_inserter(output_buffer), "\\\\"); break;
        case '\n': text::format_to(std::back_inserter(output_buffer), "\\n"); break;
        case '\r': text::format_to(std::back_inserter(output_buffer), "\\r"); break;
        case '\t': text::format_to(std::back_inserter(output_buffer), "\\t"); break;
        default:
            if (value < 0x20) {
                text::format_to(std::back_inserter(output_buffer), "\\x{:02x}", value);
            } else {
                text::format_to(std::back_inserter(output_buffer), "{}", static_cast<char>(value));
            }
            break;
        }
    }
    text::format_to(std::back_inserter(output_buffer), "\"");
}

} // namespace cbor::tags

namespace cbor::tags::detail {

[[nodiscard]] inline std::string negative_diagnostic_text(negative value) {
    if (value.value == 0U) {
        return "-18446744073709551616";
    }
    return text::format("-{}", value.value);
}

[[nodiscard]] inline std::size_t visualization_size_add(std::size_t lhs, std::size_t rhs) {
    if (rhs > std::numeric_limits<std::size_t>::max() - lhs) {
        throw std::runtime_error("CBOR visualization size overflow");
    }
    return lhs + rhs;
}

[[nodiscard]] inline std::size_t visualization_size_mul(std::size_t lhs, std::size_t rhs) {
    if (lhs != 0U && rhs > std::numeric_limits<std::size_t>::max() / lhs) {
        throw std::runtime_error("CBOR visualization size overflow");
    }
    return lhs * rhs;
}

template <typename OutputBuffer>
concept ChecksVisualizationCapacity =
    requires(const OutputBuffer &output, std::size_t additional) { output.check_visualization_append(additional); };

template <typename OutputBuffer> void ensure_visualization_capacity(const OutputBuffer &output_buffer, std::size_t additional) {
    // Bounded sinks can reject padding before an intermediate string is allocated.
    if constexpr (ChecksVisualizationCapacity<OutputBuffer>) {
        output_buffer.check_visualization_append(additional);
    }
}

} // namespace cbor::tags::detail
