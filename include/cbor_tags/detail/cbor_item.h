#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/detail/cbor_argument.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <ranges>
#include <type_traits>

namespace cbor::tags::detail {

struct cbor_item_header {
    major_type    major{};
    std::uint8_t  additional_info{};
    std::uint64_t argument{};
};

struct cbor_item_frame {
    bool          indefinite{};
    major_type    major{};
    std::uint64_t remaining{};
    bool          map_expects_value{};
};

struct cbor_item_reader {
    template <typename Iterator> static bool read_byte(Iterator &cursor, const Iterator &end, std::uint8_t &value, status_code &status) {
        if (cursor == end) {
            status = status_code::incomplete;
            return false;
        }
        value = cbor_byte_to_u8(*cursor);
        ++cursor;
        return true;
    }

    template <typename Iterator>
    static bool advance_bytes(Iterator &cursor, const Iterator &end, std::uint64_t length, status_code &status) {
        return advance_payload(cursor, end, length, status);
    }

    // Keep the remaining length when a fragmented payload runs out of input.
    template <typename Iterator>
    static bool advance_payload(Iterator &cursor, const Iterator &end, std::uint64_t &length, status_code &status) {
        if constexpr (std::random_access_iterator<Iterator>) {
            const auto remaining = end - cursor;
            if (remaining < 0) {
                // The caller supplied inconsistent range/iterator semantics.
                status = status_code::error;
                return false;
            }
            if (length > static_cast<std::uint64_t>(remaining)) {
                status = status_code::incomplete;
                return false;
            }
            cursor += static_cast<std::iter_difference_t<Iterator>>(length);
            length = 0;
            return true;
        }

        while (length != 0) {
            if (cursor == end) {
                status = status_code::incomplete;
                return false;
            }
            ++cursor;
            --length;
        }
        return true;
    }

    template <typename Iterator>
    static bool read_argument(Iterator &cursor, const Iterator &end, std::uint8_t additional_info, std::uint64_t &value,
                              status_code &status) {
        return read_cbor_argument(additional_info, value, status,
                                  [&cursor, &end, &status](std::uint8_t &byte) { return read_byte(cursor, end, byte, status); });
    }

    template <typename Iterator>
    static bool read_header(Iterator &cursor, const Iterator &end, cbor_item_header &header, status_code &status) {
        std::uint8_t initial{};
        if (!read_byte(cursor, end, initial, status)) {
            return false;
        }
        header.major           = static_cast<major_type>(initial >> 5U);
        header.additional_info = static_cast<std::uint8_t>(initial & 0x1FU);
        header.argument        = 0;
        return true;
    }

    template <typename Iterator>
    static bool skip_indefinite_string(Iterator &cursor, const Iterator &end, major_type expected_major, status_code &status) {
        while (true) {
            if (cursor == end) {
                status = status_code::incomplete;
                return false;
            }
            if (is_cbor_break_byte(cbor_byte_to_u8(*cursor))) {
                ++cursor;
                return true;
            }

            cbor_item_header chunk{};
            if (!read_header(cursor, end, chunk, status)) {
                return false;
            }
            if (chunk.major != expected_major || chunk.additional_info == 31U) {
                status = status_code::malformed_structure;
                return false;
            }
            if (!read_argument(cursor, end, chunk.additional_info, chunk.argument, status)) {
                return false;
            }
            if (!advance_bytes(cursor, end, chunk.argument, status)) {
                return false;
            }
        }
    }
};

template <typename Iterator> struct cbor_tag_event {
    std::uint64_t tag{};
    Iterator      payload_begin{};
};

template <std::size_t MaxDepth, typename Iterator> class cbor_item_walker {
  public:
    cbor_item_walker() = default;
    constexpr cbor_item_walker(const Iterator &begin, const Iterator &end) : cursor_(begin), end_(end) {}

    [[nodiscard]] constexpr Iterator    end() const { return end_; }
    [[nodiscard]] constexpr status_code status() const noexcept { return status_; }
    [[nodiscard]] constexpr bool        failed() const noexcept { return status_ != status_code::success; }
    [[nodiscard]] constexpr bool        done() const noexcept { return done_; }
    [[nodiscard]] constexpr std::size_t stack_depth() const noexcept { return stack_size_; }

    // Called after next_tag when the payload scan has validated the item
    // and reported no more tags inside it.
    constexpr void finish_tag(const Iterator &payload_end) {
        cursor_ = payload_end;
        stack_pop_back();
    }

    constexpr bool next_tag(cbor_tag_event<Iterator> &event) {
        if (done_) {
            return false;
        }

        while (true) {
            pop_completed_frames();

            if (cursor_ == end_) {
                if (stack_empty()) {
                    done_   = true;
                    status_ = status_code::success;
                } else {
                    fail(status_code::incomplete);
                }
                return false;
            }

            if (consume_indefinite_break_if_present()) {
                if (done_) {
                    return false;
                }
                continue;
            }

            if (is_cbor_break_byte(cbor_byte_to_u8(*cursor_))) {
                fail(status_code::malformed_structure);
                return false;
            }

            if (!consume_parent_item()) {
                // Exhausted definite frames are popped before an item is consumed.
                fail(status_code::error);
                return false;
            }

            cbor_item_header header{};
            auto             read_status = status_code::success;
            if (!cbor_item_reader::read_header(cursor_, end_, header, read_status)) {
                fail(read_status);
                return false;
            }

            switch (header.major) {
            case major_type::UnsignedInteger:
            case major_type::NegativeInteger: {
                std::uint64_t ignored{};
                if (header.additional_info == 31U || !read_argument(header.additional_info, ignored)) {
                    if (!done_) {
                        fail(status_code::invalid_additional_info);
                    }
                    return false;
                }
                break;
            }
            case major_type::ByteString:
            case major_type::TextString: {
                if (header.additional_info == 31U) {
                    if (!skip_indefinite_string(header.major)) {
                        return false;
                    }
                } else {
                    std::uint64_t length{};
                    if (!read_argument(header.additional_info, length) || !skip_bytes(length)) {
                        return false;
                    }
                }
                break;
            }
            case major_type::Array: {
                if (header.additional_info == 31U) {
                    if (!push_frame(cbor_item_frame{.indefinite = true, .major = major_type::Array})) {
                        return false;
                    }
                } else {
                    std::uint64_t length{};
                    if (!read_argument(header.additional_info, length)) {
                        return false;
                    }
                    if (length > 0U && !push_frame(cbor_item_frame{.major = major_type::Array, .remaining = length})) {
                        return false;
                    }
                }
                break;
            }
            case major_type::Map: {
                if (header.additional_info == 31U) {
                    if (!push_frame(cbor_item_frame{.indefinite = true, .major = major_type::Map})) {
                        return false;
                    }
                } else {
                    std::uint64_t length{};
                    if (!read_argument(header.additional_info, length)) {
                        return false;
                    }
                    if (length > (std::numeric_limits<std::uint64_t>::max() / 2U)) {
                        fail(status_code::size_limit_exceeded);
                        return false;
                    }
                    const auto item_count = length * 2U;
                    if (item_count > 0U && !push_frame(cbor_item_frame{.major = major_type::Map, .remaining = item_count})) {
                        return false;
                    }
                }
                break;
            }
            case major_type::Tag: {
                std::uint64_t tag{};
                if (header.additional_info == 31U || !read_argument(header.additional_info, tag)) {
                    if (!done_) {
                        fail(status_code::invalid_additional_info);
                    }
                    return false;
                }
                auto payload_begin = cursor_;
                if (!push_frame(cbor_item_frame{.major = major_type::Tag, .remaining = 1})) {
                    return false;
                }
                event = cbor_tag_event<Iterator>{.tag = tag, .payload_begin = payload_begin};
                return true;
            }
            case major_type::Simple:
                if (is_reserved_simple_argument(header.additional_info)) {
                    fail(status_code::invalid_additional_info);
                    return false;
                }
                if (header.additional_info >= 24U && !skip_bytes(std::uint64_t{1U << (header.additional_info - 24U)})) {
                    return false;
                }
                break;
            // Header extraction produces only the eight CBOR major types.
            default: fail(status_code::error); return false;
            }
        }
    }

  private:
    constexpr void fail(status_code status) noexcept {
        status_ = status;
        done_   = true;
    }

    constexpr void pop_completed_frames() noexcept {
        while (!stack_empty() && !stack_back().indefinite && stack_back().remaining == 0) {
            stack_pop_back();
        }
    }

    constexpr bool consume_parent_item() noexcept {
        if (stack_empty()) {
            return true;
        }
        auto &frame = stack_back();
        if (frame.indefinite) {
            if (frame.major == major_type::Map) {
                frame.map_expects_value = !frame.map_expects_value;
            }
            return true;
        }
        if (frame.remaining == 0) {
            return false;
        }
        --frame.remaining;
        return true;
    }

    constexpr bool consume_indefinite_break_if_present() {
        if (stack_empty() || !stack_back().indefinite || cursor_ == end_ || !is_cbor_break_byte(cbor_byte_to_u8(*cursor_))) {
            return false;
        }
        if (stack_back().major == major_type::Map && stack_back().map_expects_value) {
            fail(status_code::malformed_structure);
            return true;
        }
        ++cursor_;
        stack_pop_back();
        return true;
    }

    constexpr bool read_argument(std::uint8_t additional_info, std::uint64_t &value) {
        auto read_status = status_code::success;
        if (!cbor_item_reader::read_argument(cursor_, end_, additional_info, value, read_status)) {
            fail(read_status);
            return false;
        }
        return true;
    }

    constexpr bool skip_indefinite_string(major_type major) {
        auto read_status = status_code::success;
        if (!cbor_item_reader::skip_indefinite_string(cursor_, end_, major, read_status)) {
            fail(read_status);
            return false;
        }
        return true;
    }

    constexpr bool skip_bytes(std::uint64_t length) {
        auto read_status = status_code::success;
        if (!cbor_item_reader::advance_bytes(cursor_, end_, length, read_status)) {
            fail(read_status);
            return false;
        }
        return true;
    }

    [[nodiscard]] constexpr bool  stack_empty() const noexcept { return stack_size_ == 0; }
    [[nodiscard]] constexpr auto &stack_back() noexcept { return stack_[stack_size_ - 1]; }
    constexpr void                stack_pop_back() noexcept { --stack_size_; }
    constexpr bool                push_frame(cbor_item_frame frame) {
        if (stack_size_ == stack_.size()) {
            fail(status_code::size_limit_exceeded);
            return false;
        }
        stack_[stack_size_++] = frame;
        return true;
    }

    Iterator                              cursor_{};
    Iterator                              end_{};
    std::array<cbor_item_frame, MaxDepth> stack_{};
    std::size_t                           stack_size_{};
    status_code                           status_{status_code::success};
    bool                                  done_{};
};

template <std::size_t MaxDepth = 256> class cbor_item_skipper {
  public:
    template <typename Iterator>
    static bool skip_item(Iterator &cursor, const Iterator &end, status_code &status, std::size_t initial_depth = 0) {
        cbor_item_skipper scan;
        return scan.resume(cursor, end, status, initial_depth);
    }

    // Only incomplete scans may resume. The caller retains the working cursor
    // and supplies a fresh end after more input becomes available.
    template <typename Iterator, typename TagObserver = std::nullptr_t>
    bool resume(Iterator &cursor, const Iterator &end, status_code &status, std::size_t initial_depth = 0,
                TagObserver observe_tag = nullptr) {
        if (initial_depth > MaxDepth) {
            status = status_code::size_limit_exceeded;
            return false;
        }

        // A tag observer can suspend after the header but before its payload
        // frame exists. Retry it before popping a completed parent.
        if constexpr (!std::is_same_v<TagObserver, std::nullptr_t>) {
            if (pending_tag_ && !finish_header(initial_depth, status, observe_tag))
                return false;
        }

        for (;;) {
            if (payload_left_ && !cbor_item_reader::advance_payload(cursor, end, payload_left_, status))
                return false;

            // Finish a split argument before accounting for another child
            // or popping its parent, even if it is the parent's last item.
            if (argument_left_ == 0) {
                if (!chunk_major_) {
                    while (depth_ && !top().indefinite && top().remaining == 0)
                        --depth_;
                    if (started_ && depth_ == 0)
                        return true;
                }

                if (!cbor_item_reader::read_header(cursor, end, header_, status))
                    return false;
                if (header_.major == major_type::Simple && header_.additional_info == 31U) {
                    if (!end_indefinite(status))
                        return false;
                    continue;
                }
                if (!begin_item(status))
                    return false;
            }

            while (argument_left_) {
                std::uint8_t byte{};
                if (!cbor_item_reader::read_byte(cursor, end, byte, status))
                    return false;
                header_.argument = (header_.argument << 8U) | byte;
                --argument_left_;
            }

            if (!finish_header(initial_depth, status, observe_tag))
                return false;
        }
    }

  private:
    cbor_item_frame &top() { return stack_[depth_ - 1]; }

    bool end_indefinite(status_code &status) {
        if (chunk_major_) {
            chunk_major_.reset();
        } else if (depth_ && top().indefinite && !top().map_expects_value) {
            --depth_;
        } else {
            status = status_code::malformed_structure;
            return false;
        }
        return true;
    }

    bool begin_item(status_code &status) {
        // Indefinite strings contain only definite chunks of the same kind.
        // They occupy a single slot in the parent and no extra stack frame.
        if (chunk_major_) {
            if (header_.major != *chunk_major_ || header_.additional_info == 31U) {
                status = status_code::malformed_structure;
                return false;
            }
        } else if (depth_ == 0) {
            started_ = true;
        } else if (!top().indefinite) {
            --top().remaining;
        } else if (top().major == major_type::Map) {
            top().map_expects_value = !top().map_expects_value;
        }

        const auto info = header_.additional_info;
        if (info == 31U) {
            if (header_.major == major_type::Array || header_.major == major_type::Map || header_.major == major_type::TextString ||
                header_.major == major_type::ByteString)
                return true;
        }
        if (!is_valid_cbor_argument_info(info)) {
            status = status_code::invalid_additional_info;
            return false;
        }
        if (info < 24U)
            header_.argument = info;
        else if (header_.major != major_type::Simple)
            argument_left_ = cbor_argument_payload_size(info);
        return true;
    }

    template <typename TagObserver> bool finish_header(std::size_t initial_depth, status_code &status, TagObserver &observe_tag) {
        const bool indefinite = header_.additional_info == 31U;
        auto       count      = header_.argument;
        switch (header_.major) {
        case major_type::UnsignedInteger:
        case major_type::NegativeInteger: return true;
        case major_type::Simple: payload_left_ = cbor_argument_payload_size(header_.additional_info); return true;
        case major_type::ByteString:
        case major_type::TextString:
            if (indefinite)
                chunk_major_ = header_.major;
            else
                payload_left_ = count;
            return true;
        case major_type::Array: break;
        case major_type::Map:
            if (count > std::numeric_limits<std::uint64_t>::max() / 2U) {
                status = status_code::size_limit_exceeded;
                return false;
            }
            count *= 2U;
            break;
        case major_type::Tag:
            if constexpr (!std::is_same_v<TagObserver, std::nullptr_t>) {
                pending_tag_ = true;
                status       = observe_tag(depth_, header_);
                if (status != status_code::success)
                    return false;
                pending_tag_ = false;
            }
            count = 1;
            break;
        }

        if (!indefinite && count == 0)
            return true;
        if (depth_ == MaxDepth - initial_depth) {
            status = status_code::size_limit_exceeded;
            return false;
        }
        stack_[depth_++] = cbor_item_frame{.indefinite = indefinite, .major = header_.major, .remaining = count};
        return true;
    }

    std::array<cbor_item_frame, MaxDepth> stack_{};
    std::size_t                           depth_{};
    bool                                  started_{};
    bool                                  pending_tag_{};
    std::optional<major_type>             chunk_major_;
    cbor_item_header                      header_{};
    std::uint8_t                          argument_left_{};
    std::uint64_t                         payload_left_{};
};

} // namespace cbor::tags::detail
