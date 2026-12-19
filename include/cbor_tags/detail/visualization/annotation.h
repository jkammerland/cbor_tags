#pragma once

#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_traversal.h"
#include "cbor_tags/detail/cbor_extension_decode.h"
#include "cbor_tags/detail/cbor_item.h"
#include "cbor_tags/detail/visualization/format.h"

#include <algorithm>
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace cbor::tags::detail {

template <typename Iterator> void format_bytes(auto &output_buffer, Iterator begin, Iterator end, AnnotationOptions options = {}) {
    if (begin == end) {
        return;
    }
    const auto indent_size = visualization_size_mul(options.current_indent, 2U);
    ensure_visualization_capacity(output_buffer, visualization_size_add(visualization_size_add(indent_size, options.offset), 2U));
    std::string indent(indent_size, ' ');
    std::string offset(options.offset, ' ');

    const size_t bytes_per_line = options.max_bytes_per_line == std::numeric_limits<size_t>::max()
                                      ? std::distance(begin, end) // no wrapping if max_bytes_per_line is max
                                      : options.max_bytes_per_line;

    size_t current_count = 0;
    bool   is_first_line = true;

    while (begin != end) {
        if (current_count == 0) {
            if (!is_first_line) {
                text::format_to(std::back_inserter(output_buffer), "\n");
            }
            text::format_to(std::back_inserter(output_buffer), "{}{}", indent, offset);
            is_first_line = false;
        }

        text::format_to(std::back_inserter(output_buffer), "{:02x}", static_cast<std::uint8_t>(*begin));
        ++begin;

        ++current_count;
        if (current_count >= bytes_per_line) {
            current_count = 0;
        }
    }
}

template <typename OutputBuffer> struct smart_annotator {
    const std::vector<std::byte> &bytes;
    OutputBuffer                 &output_buffer;
    AnnotationOptions             options;
    std::size_t                   position{};

    struct item_header {
        std::size_t  begin{};
        std::uint8_t major{};
        std::uint8_t additional_info{};
    };

    [[nodiscard]] bool empty() const noexcept { return position >= bytes.size(); }

    [[nodiscard]] std::uint8_t byte_at(std::size_t index) const { return std::to_integer<std::uint8_t>(bytes[index]); }

    [[nodiscard]] bool next_is_break() const noexcept { return !empty() && bytes[position] == static_cast<std::byte>(0xFF); }

    [[nodiscard]] static std::size_t checked_add(std::size_t lhs, std::size_t rhs) {
        if (lhs > std::numeric_limits<std::size_t>::max() - rhs) {
            throw std::runtime_error("CBOR annotation size overflow");
        }
        return lhs + rhs;
    }

    [[nodiscard]] static std::size_t checked_mul(std::size_t lhs, std::size_t rhs) {
        if (lhs != 0U && rhs > std::numeric_limits<std::size_t>::max() / lhs) {
            throw std::runtime_error("CBOR annotation size overflow");
        }
        return lhs * rhs;
    }

    void check_depth(std::size_t depth) const {
        if (depth >= options.max_structure_depth) {
            throw std::runtime_error("CBOR annotation nesting depth exceeded");
        }
    }

    std::uint8_t read_byte() {
        if (empty()) {
            throw std::runtime_error("Unexpected end of CBOR annotation input");
        }
        return byte_at(position++);
    }

    std::uint16_t read_uint16_raw() {
        const auto byte0 = static_cast<std::uint16_t>(read_byte());
        const auto byte1 = static_cast<std::uint16_t>(read_byte());
        return static_cast<std::uint16_t>((byte0 << 8U) | byte1);
    }

    std::uint32_t read_uint32_raw() {
        const auto byte0 = static_cast<std::uint32_t>(read_byte());
        const auto byte1 = static_cast<std::uint32_t>(read_byte());
        const auto byte2 = static_cast<std::uint32_t>(read_byte());
        const auto byte3 = static_cast<std::uint32_t>(read_byte());
        return (byte0 << 24U) | (byte1 << 16U) | (byte2 << 8U) | byte3;
    }

    std::uint64_t read_uint64_raw() {
        const auto byte0 = static_cast<std::uint64_t>(read_byte());
        const auto byte1 = static_cast<std::uint64_t>(read_byte());
        const auto byte2 = static_cast<std::uint64_t>(read_byte());
        const auto byte3 = static_cast<std::uint64_t>(read_byte());
        const auto byte4 = static_cast<std::uint64_t>(read_byte());
        const auto byte5 = static_cast<std::uint64_t>(read_byte());
        const auto byte6 = static_cast<std::uint64_t>(read_byte());
        const auto byte7 = static_cast<std::uint64_t>(read_byte());
        return (byte0 << 56U) | (byte1 << 48U) | (byte2 << 40U) | (byte3 << 32U) | (byte4 << 24U) | (byte5 << 16U) | (byte6 << 8U) | byte7;
    }

    std::uint64_t read_argument(std::uint8_t additional_info) {
        std::uint64_t value{};
        auto          status = status_code::success;
        const auto    ok     = read_cbor_argument(additional_info, value, status, [this](std::uint8_t &byte_value) {
            byte_value = read_byte();
            return true;
        });
        if (!ok) {
            throw std::runtime_error("Invalid CBOR additional information");
        }
        return value;
    }

    [[nodiscard]] std::string hex_range(std::size_t begin, std::size_t end, bool spaces) const {
        std::string result;
        for (auto index = begin; index < end; ++index) {
            if (spaces && index != begin) {
                result.push_back(' ');
            }
            text::format_to(std::back_inserter(result), "{:02x}", byte_at(index));
        }
        return result;
    }

    [[nodiscard]] std::string header_hex(std::size_t begin, std::size_t end) const {
        if (end - begin <= 1U) {
            return hex_range(begin, end, false);
        }
        auto result = hex_range(begin, begin + 1U, false);
        result.push_back(' ');
        result.append(hex_range(begin + 1U, end, false));
        return result;
    }

    [[nodiscard]] std::size_t indent_size(std::size_t depth) const {
        const auto levels = checked_add(options.current_indent, depth);
        return checked_add(checked_mul(levels, options.indent_width), options.offset);
    }

    void ensure_output_capacity(std::size_t additional) const {
        if (additional > options.max_output_size || output_buffer.size() > options.max_output_size - additional) {
            throw std::runtime_error("CBOR annotation output size limit exceeded");
        }
    }

    void emit_annotated_line(std::size_t depth, std::string left, std::string_view comment) {
        const auto indentation = indent_size(depth);
        const auto left_size   = checked_add(left.size(), indentation);
        if (left_size >= options.annotation_column) {
            throw std::runtime_error("CBOR annotation column too narrow");
        }
        const auto padding        = options.annotation_column - left_size;
        const auto comment_indent = checked_mul(depth, options.comment_indent_width);
        const auto output_size =
            checked_add(checked_add(checked_add(checked_add(left_size, padding), 2U), comment_indent), checked_add(comment.size(), 1U));
        ensure_output_capacity(output_size);
        left.insert(0, indentation, ' ');
        text::format_to(std::back_inserter(output_buffer), "{}{}# {}{}\n", left, std::string(padding, ' '),
                        std::string(comment_indent, ' '), comment);
    }

    void emit_plain_line(std::size_t depth, std::string left) {
        const auto indentation = indent_size(depth);
        const auto left_size   = checked_add(left.size(), indentation);
        if (left_size >= options.annotation_column) {
            throw std::runtime_error("CBOR annotation column too narrow");
        }
        ensure_output_capacity(checked_add(left_size, 1U));
        left.insert(0, indentation, ' ');
        text::format_to(std::back_inserter(output_buffer), "{}\n", left);
    }

    void emit_header(std::size_t depth, std::size_t begin, std::size_t end, std::string_view comment) {
        emit_annotated_line(depth, header_hex(begin, end), comment);
    }

    [[nodiscard]] std::size_t payload_bytes_per_line(std::size_t depth) const {
        const auto left_indent = indent_size(depth);
        if (checked_add(left_indent, 2U) >= options.annotation_column) {
            throw std::runtime_error("CBOR annotation column too narrow for payload");
        }
        auto max_bytes = (options.annotation_column - left_indent - 1U) / 2U;
        if (options.max_bytes_per_line != std::numeric_limits<std::size_t>::max()) {
            max_bytes = std::min(max_bytes, options.max_bytes_per_line);
        }
        if (max_bytes == 0U) {
            throw std::runtime_error("CBOR annotation payload wrap width too small");
        }
        return max_bytes;
    }

    void emit_payload(std::size_t depth, std::size_t begin, std::size_t length, std::string_view comment) {
        if (length == 0U) {
            return;
        }
        check_depth(depth);
        const auto bytes_per_line = payload_bytes_per_line(depth);
        auto       offset         = std::size_t{};
        while (offset < length) {
            const auto chunk = std::min(bytes_per_line, length - offset);
            ensure_output_capacity(checked_add(checked_add(indent_size(depth), checked_mul(chunk, 2U)), 1U));
            auto left = hex_range(begin + offset, begin + offset + chunk, false);
            if (offset == 0U) {
                emit_annotated_line(depth, std::move(left), comment);
            } else {
                emit_plain_line(depth, std::move(left));
            }
            offset += chunk;
        }
    }

    [[nodiscard]] std::string text_comment(std::size_t begin, std::size_t length) const {
        std::string text;
        text.reserve(length);
        for (auto index = begin; index < begin + length; ++index) {
            text.push_back(static_cast<char>(byte_at(index)));
        }

        std::string result;
        cbor::tags::append_escaped_diagnostic_text(result, text.begin(), text.end());
        return result;
    }

    [[nodiscard]] std::string bytes_comment(std::size_t begin, std::size_t length) const {
        return text::format("h'{}'", hex_range(begin, begin + length, false));
    }

    [[nodiscard]] std::size_t text_comment_size(std::size_t begin, std::size_t length) const {
        auto size = std::size_t{2};
        for (auto index = begin; index < begin + length; ++index) {
            const auto value = byte_at(index);
            if (value == static_cast<std::uint8_t>('"') || value == static_cast<std::uint8_t>('\\') ||
                value == static_cast<std::uint8_t>('\n') || value == static_cast<std::uint8_t>('\r') ||
                value == static_cast<std::uint8_t>('\t')) {
                size = checked_add(size, 2U);
            } else if (value < 0x20U) {
                size = checked_add(size, 4U);
            } else {
                size = checked_add(size, 1U);
            }
        }
        return size;
    }

    [[nodiscard]] static std::size_t bytes_comment_size(std::size_t length) { return checked_add(3U, checked_mul(length, 2U)); }

    [[nodiscard]] static std::string negative_comment(std::uint64_t argument) {
        return text::format("negative({})", detail::negative_diagnostic_text(negative{argument + 1U}));
    }

    [[nodiscard]] static std::string tag_comment(std::uint64_t tag) {
        switch (tag) {
        case 0: return "tdate, tag(0)";
        case 1: return "time, tag(1)";
        case 21: return "eb64url, tag(21)";
        case 22: return "eb64legacy, tag(22)";
        case 23: return "eb16, tag(23)";
        case 24: return "encoded-cbor, tag(24)";
        case 32: return "uri, tag(32)";
        case 33: return "b64url, tag(33)";
        case 34: return "b64legacy, tag(34)";
        case 35: return "regexp, tag(35)";
        case 36: return "mime-message, tag(36)";
        case 55799: return "cbor-any, tag(55799)";
        default: return text::format("tag({})", tag);
        }
    }

    [[nodiscard]] static std::string simple_comment(std::uint8_t value) {
        switch (value) {
        case 20: return "false, simple(20)";
        case 21: return "true, simple(21)";
        case 22: return "null, simple(22)";
        case 23: return "undefined, simple(23)";
        default: return text::format("simple({})", value);
        }
    }

    [[nodiscard]] std::string text_or_non_utf8_comment(std::size_t begin, std::size_t length) const {
        const auto payload_begin = bytes.begin() + static_cast<std::ptrdiff_t>(begin);
        const auto payload_end   = bytes.begin() + static_cast<std::ptrdiff_t>(begin + length);
        if (!is_valid_utf8(payload_begin, payload_end)) {
            auto comment = text::format("non-utf8({})", length);
            ensure_output_capacity(comment.size());
            return comment;
        }
        ensure_output_capacity(text_comment_size(begin, length));
        return text_comment(begin, length);
    }

    void ensure_payload_available(std::uint64_t length) const {
        const auto remaining = bytes.size() - position;
        if (length > remaining) {
            throw std::runtime_error("Unexpected end of CBOR annotation payload");
        }
    }

    void parse_string(std::size_t depth, item_header header) {
        check_depth(depth);
        const auto kind =
            header.major == static_cast<std::uint8_t>(major_type::TextString) ? std::string_view{"text"} : std::string_view{"bytes"};
        if (header.additional_info == 31U) {
            emit_header(depth, header.begin, position, text::format("{}(*)", kind));
            while (true) {
                if (empty()) {
                    throw std::runtime_error("Unterminated indefinite CBOR string");
                }
                if (next_is_break()) {
                    consume_break(depth + 1U);
                    return;
                }
                const auto chunk_begin  = position;
                const auto initial_byte = read_byte();
                const auto chunk_major  = initial_byte >> 5U;
                const auto chunk_info   = initial_byte & 0x1FU;
                if (chunk_major != header.major || chunk_info == 31U) {
                    throw std::runtime_error("Invalid indefinite CBOR string chunk");
                }
                parse_string(depth + 1U, {.begin           = chunk_begin,
                                          .major           = static_cast<std::uint8_t>(chunk_major),
                                          .additional_info = static_cast<std::uint8_t>(chunk_info)});
            }
        }

        const auto length = read_argument(header.additional_info);
        emit_header(depth, header.begin, position, text::format("{}({})", kind, length));
        ensure_payload_available(length);
        const auto payload_begin = position;
        const auto payload_size  = static_cast<std::size_t>(length);
        position += payload_size;
        const auto is_text = header.major == static_cast<std::uint8_t>(major_type::TextString);
        if (!is_text) {
            ensure_output_capacity(bytes_comment_size(payload_size));
        }
        const auto comment = is_text ? text_or_non_utf8_comment(payload_begin, payload_size) : bytes_comment(payload_begin, payload_size);
        emit_payload(depth + 1U, payload_begin, payload_size, comment);
    }

    void parse_array(std::size_t depth, item_header header) {
        if (header.additional_info == 31U) {
            emit_header(depth, header.begin, position, "array(*)");
            while (true) {
                if (empty()) {
                    throw std::runtime_error("Unterminated indefinite CBOR array");
                }
                if (next_is_break()) {
                    consume_break(depth + 1U);
                    return;
                }
                parse_item(depth + 1U);
            }
        }

        const auto size = read_argument(header.additional_info);
        emit_header(depth, header.begin, position, text::format("array({})", size));
        for (std::uint64_t index = 0; index < size; ++index) {
            parse_item(depth + 1U);
        }
    }

    void parse_map(std::size_t depth, item_header header) {
        if (header.additional_info == 31U) {
            emit_header(depth, header.begin, position, "map(*)");
            while (true) {
                if (empty()) {
                    throw std::runtime_error("Unterminated indefinite CBOR map");
                }
                if (next_is_break()) {
                    consume_break(depth + 1U);
                    return;
                }
                parse_item(depth + 1U);
                if (empty() || next_is_break()) {
                    throw std::runtime_error("Indefinite CBOR map missing value");
                }
                parse_item(depth + 1U);
            }
        }

        const auto size = read_argument(header.additional_info);
        emit_header(depth, header.begin, position, text::format("map({})", size));
        for (std::uint64_t index = 0; index < size; ++index) {
            parse_item(depth + 1U);
            parse_item(depth + 1U);
        }
    }

    void parse_tag(std::size_t depth, item_header header) {
        const auto tag = read_argument(header.additional_info);
        emit_header(depth, header.begin, position, tag_comment(tag));
        parse_item(depth + 1U);
    }

    void parse_simple(std::size_t depth, item_header header) {
        if (header.additional_info == 31U) {
            throw std::runtime_error("CBOR break outside indefinite item");
        }
        if (header.additional_info < 24U) {
            emit_header(depth, header.begin, position, simple_comment(header.additional_info));
            return;
        }

        switch (header.additional_info) {
        case 24: {
            const auto value = read_byte();
            if (value >= 24U && value <= 31U) {
                throw std::runtime_error("Invalid CBOR simple value");
            }
            emit_header(depth, header.begin, position, simple_comment(value));
            return;
        }
        case 25: {
            const auto bits  = read_uint16_raw();
            const auto value = static_cast<double>(float16_t{bits});
            emit_header(depth, header.begin, position, text::format("float16({})", value));
            return;
        }
        case 26: {
            const auto bits  = read_uint32_raw();
            const auto value = std::bit_cast<float>(bits);
            emit_header(depth, header.begin, position, text::format("float32({})", value));
            return;
        }
        case 27: {
            const auto bits  = read_uint64_raw();
            const auto value = std::bit_cast<double>(bits);
            emit_header(depth, header.begin, position, text::format("float64({})", value));
            return;
        }
        default: throw std::runtime_error("Invalid CBOR simple additional information");
        }
    }

    void consume_break(std::size_t depth) {
        check_depth(depth);
        const auto header_begin = position;
        const auto initial_byte = read_byte();
        if (initial_byte != 0xFFU) {
            throw std::runtime_error("Expected CBOR break");
        }
        emit_header(depth, header_begin, position, "break");
    }

    void parse_item(std::size_t depth) {
        check_depth(depth);
        const auto header_begin = position;
        const auto initial_byte = read_byte();
        const auto header       = item_header{.begin           = header_begin,
                                              .major           = static_cast<std::uint8_t>(initial_byte >> 5U),
                                              .additional_info = static_cast<std::uint8_t>(initial_byte & 0x1FU)};

        switch (header.major) {
        case 0: {
            const auto value = read_argument(header.additional_info);
            emit_header(depth, header.begin, position, text::format("unsigned({})", value));
            return;
        }
        case 1: {
            const auto value = read_argument(header.additional_info);
            emit_header(depth, header.begin, position, negative_comment(value));
            return;
        }
        case 2:
        case 3: parse_string(depth, header); return;
        case 4: parse_array(depth, header); return;
        case 5: parse_map(depth, header); return;
        case 6: parse_tag(depth, header); return;
        case 7: parse_simple(depth, header); return;
        default: throw std::runtime_error("Invalid CBOR major type");
        }
    }

    void annotate_sequence() {
        while (!empty()) {
            parse_item(0);
        }
    }
};

template <typename CborBuffer, typename OutputBuffer>
void buffer_annotate_smart(const CborBuffer &cbor_buffer, OutputBuffer &output_buffer, AnnotationOptions options) {
    if (cbor_buffer.size() > options.max_input_size) {
        throw std::runtime_error("CBOR annotation input size limit exceeded");
    }

    std::vector<std::byte> bytes;
    bytes.reserve(cbor_buffer.size());
    for (const auto value : cbor_buffer) {
        if constexpr (std::same_as<std::remove_cvref_t<decltype(value)>, std::byte>) {
            bytes.push_back(value);
        } else {
            bytes.push_back(static_cast<std::byte>(static_cast<unsigned char>(value)));
        }
    }

    std::string staged_output;
    smart_annotator<std::string>{.bytes = bytes, .output_buffer = staged_output, .options = options}.annotate_sequence();
    text::format_to(std::back_inserter(output_buffer), "{}", staged_output);
}

template <typename CborBuffer, typename OutputBuffer>
void buffer_annotate_plain(const CborBuffer &cbor_buffer, OutputBuffer &output_buffer, AnnotationOptions options) {
    auto dec = make_decoder(cbor_buffer);

    auto check_depth = [&](std::size_t depth) {
        if (depth >= options.max_structure_depth) {
            throw std::runtime_error("CBOR annotation nesting depth exceeded");
        }
    };
    auto annotate = [&](const auto &value, const auto &context) {
        using T    = std::remove_cvref_t<decltype(value)>;
        auto depth = context.depth;
        if (context.kind == walk_event_kind::leave) {
            if (context.source.empty()) {
                return;
            }
            // A break occupies a child row even though it closes its owning item.
            ++depth;
        }
        // Borrowed string payloads and scalars share the value event kind.
        if constexpr (!std::ranges::input_range<T>) {
            check_depth(depth);
        }
        auto item_options           = options;
        item_options.current_indent = detail::visualization_size_add(item_options.current_indent, depth);
        item_options.offset         = detail::visualization_size_add(item_options.offset, depth);
        if constexpr (std::ranges::input_range<T>) {
            item_options.current_indent = detail::visualization_size_add(item_options.current_indent, 1U);
            item_options.offset         = detail::visualization_size_add(item_options.offset, 1U);
            detail::format_bytes(output_buffer, context.source.begin(), context.source.end(), item_options);
        } else {
            const auto after_initial = std::next(context.source.begin());
            detail::format_bytes(output_buffer, context.source.begin(), after_initial, item_options);
            detail::format_bytes(output_buffer, after_initial, context.source.end(), {.current_indent = 0, .offset = 1});
        }
        text::format_to(std::back_inserter(output_buffer), "\n");
        if constexpr (IsTextHeader<T> || IsBinaryHeader<T>) {
            if (context.kind == walk_event_kind::enter && !value.indefinite && value.size != 0U) {
                check_depth(depth + 1U);
            }
        }
    };
    auto fail = [&](const detail::walk_failure &failure) {
        check_depth(failure.depth);
        if (failure.reason == detail::walk_failure_reason::unexpected_break) {
            throw std::runtime_error("Malformed CBOR input: break outside indefinite item");
        }
        if (failure.reason == detail::walk_failure_reason::invalid_chunk) {
            throw std::runtime_error("Malformed CBOR input: invalid indefinite string chunk");
        }
        throw std::runtime_error("Malformed CBOR input: incomplete or invalid item");
    };
    while (!detail::decoder_at_end(dec)) {
        detail::walk_failure failure;
        status_code          status;
        try {
            status = detail::walk_item_status(dec, annotate, {.max_depth = std::numeric_limits<std::size_t>::max()}, &failure);
        } catch (const std::runtime_error &error) {
            if (failure.reason == detail::walk_failure_reason::payload) {
                throw std::runtime_error(text::format("Malformed CBOR input: {}", error.what()));
            }
            if (failure.reason != detail::walk_failure_reason::none) {
                fail(failure);
            }
            throw;
        }
        if (status != status_code::success) {
            fail(failure);
        }
    }
}

} // namespace cbor::tags::detail
