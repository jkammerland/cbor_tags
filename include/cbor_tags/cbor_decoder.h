#pragma once

#include "cbor_concepts.h"
#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_detail.h"
#include "cbor_tags/cbor_integer.h"
#include "cbor_tags/cbor_reflection.h"
#include "cbor_tags/cbor_simple.h"
#include "cbor_tags/cbor_sinks.h"
#include "cbor_tags/detail/cbor_decode_elements.h"
#include "cbor_tags/detail/cbor_decode_error.h"
#include "cbor_tags/detail/cbor_item.h"
#include "cbor_tags/detail/cbor_item_shape.h"
#include "cbor_tags/detail/cbor_raw_view_decode.h"
#include "cbor_tags/detail/cbor_variant_dispatch.h"
#include "cbor_tags/float16_ieee754.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
// #include <fmt/base.h>
// #include <fmt/ranges.h>
#include <exception>
#include <functional>
// #include <fmt/base.h>
#include <iterator>
#include <new>
// #include <magic_enum/magic_enum.hpp>
// #include <nameof.hpp>
#include "cbor_tags/cbor_tags_config.h"

#include <limits>
#include <memory>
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

namespace cbor::tags {

namespace detail {
struct walk_token_access;
struct observed_tag_access;

// One address per type, to tell types apart without RTTI
template <typename T> inline constexpr char decoded_type_token{};

template <typename T> constexpr bool unsigned_value_fits(std::uint64_t value) {
    return value <= static_cast<std::uint64_t>(std::numeric_limits<T>::max());
}

template <typename T> constexpr bool negative_argument_fits(std::uint64_t value) {
    static_assert(std::is_signed_v<T>);
    constexpr auto min_value         = std::numeric_limits<T>::min();
    constexpr auto max_cbor_argument = static_cast<std::uint64_t>(-(min_value + T{1}));
    return value <= max_cbor_argument;
}

template <typename InputBuffer, typename Reader>
constexpr status_code skip_sized_string_payload(Reader &reader, const InputBuffer &data, std::uint64_t length) {
    using size_type = typename Reader::size_type;

    if (length == 0) {
        return status_code::success;
    }

    if constexpr (std::numeric_limits<size_type>::max() < std::numeric_limits<std::uint64_t>::max()) {
        if (length > static_cast<std::uint64_t>(std::numeric_limits<size_type>::max())) {
            return status_code::size_limit_exceeded;
        }
    }

    const auto needed = static_cast<size_type>(length);

    // The caller owns the input range's extent promise; this decoder owns
    // parsing the declared segment. A contiguous or sized input can use its
    // range-provided extent without an explicit decoder prewalk. For unsized
    // non-contiguous input, consume in place below: incomplete input is
    // terminal, not transactional.
    if constexpr (IsContiguous<InputBuffer> || std::ranges::sized_range<const InputBuffer>) {
        if (reader.empty(data, needed - 1)) {
            return status_code::incomplete;
        }
    }

    if constexpr (IsContiguous<InputBuffer>) {
        reader.position_ += needed;
    } else if constexpr (std::ranges::sized_range<const InputBuffer>) {
        if (std::cmp_greater(needed, std::numeric_limits<std::ptrdiff_t>::max())) {
            return status_code::size_limit_exceeded;
        }
        reader.position_ = std::next(reader.position_, static_cast<std::ptrdiff_t>(needed));
        reader.current_offset_ += needed;
    } else {
        const auto end = std::ranges::end(data);
        for (auto remaining = needed; remaining != 0; --remaining) {
            if (reader.position_ == end) {
                return status_code::incomplete;
            }
            ++reader.position_;
            ++reader.current_offset_;
        }
    }

    return status_code::success;
}

template <typename InputBuffer, typename Reader>
constexpr status_code require_minimum_container_payload(Reader &reader, const InputBuffer &data, std::uint64_t length) {
    using size_type = typename Reader::size_type;

    if (length == 0U) {
        return status_code::success;
    }

    if constexpr (std::numeric_limits<size_type>::max() < std::numeric_limits<std::uint64_t>::max()) {
        if (length > static_cast<std::uint64_t>(std::numeric_limits<size_type>::max())) {
            return status_code::incomplete;
        }
    }

    const auto minimum_bytes = static_cast<size_type>(length);
    return reader.empty(data, minimum_bytes - 1U) ? status_code::incomplete : status_code::success;
}

} // namespace detail

template <typename InputBuffer, IsOptions Options, template <typename> typename... Decoders>
    requires CborInputBuffer<InputBuffer>
struct decoder : public Decoders<decoder<InputBuffer, Options, Decoders...>>... {
  private:
    struct decode_size_bounds {
        std::uint64_t min_size{};
        std::uint64_t max_size{std::numeric_limits<std::uint64_t>::max()};
    };

  public:
    using self_t = decoder<InputBuffer, Options, Decoders...>;
    using Decoders<self_t>::decode...;

    using reader_type       = detail::reader<InputBuffer>;
    using size_type         = typename reader_type::size_type;
    using buffer_byte_t     = std::ranges::range_value_t<InputBuffer>;
    using input_buffer_type = InputBuffer;
    using byte              = std::byte;

    using iterator_t         = std::ranges::iterator_t<const InputBuffer>;
    using subrange           = std::ranges::subrange<iterator_t>;
    using bstr_view_t        = bstr_view<subrange>;
    using tstr_view_t        = tstr_view<subrange>;
    using encoded_byte_view  = encoded_byte_view_for<InputBuffer>;
    using encoded_item_view  = encoded_item_view_for<InputBuffer>;
    using encoded_array_view = encoded_array_view_for<InputBuffer>;
    using encoded_map_view   = encoded_map_view_for<InputBuffer>;

    using expected_type   = typename detail::decoder_return_type<Options, InputBuffer>::type;
    using unexpected_type = typename expected_type::error_type;
    using options         = Options;

    explicit decoder(const InputBuffer &data) : data_(data), reader_(data) {}

    template <typename... T> expected_type operator()(T &&...args) noexcept {
        try {
            if constexpr (detail::return_consumed_bytes_option_v<Options>) {
                return decode_with_consumed_bytes(std::forward<T>(args)...);
            } else {
                // Local snapshots include nested customization calls without
                // adding a second traversal of non-contiguous input.
                [[maybe_unused]] const auto start = [&] {
                    if constexpr (detail::returns_byte_count_v<expected_type>) {
                        return current_offset();
                    } else {
                        return std::size_t{};
                    }
                }();

                status_collector<self_t> collect_status{*this};

                auto success = (collect_status(std::forward<T>(args)) && ...);

                if (!success) {
                    return unexpected<decltype(collect_status.result)>(collect_status.result);
                }
                if constexpr (detail::returns_byte_count_v<expected_type>) {
                    return detail::make_byte_count_result<expected_type>(current_offset() - start);
                } else {
                    return expected_type{};
                }
            }
        } catch (const std::bad_alloc &) { return unexpected<status_code>(status_code::out_of_memory); } catch (const std::length_error &) {
            return unexpected<status_code>(status_code::out_of_memory);
        } catch (const detail::decode_status_exception &error) {
            return unexpected<status_code>(error.status);
        } catch (const parse_incomplete_exception &) {
            return unexpected<status_code>(status_code::incomplete);
        } catch ([[maybe_unused]] const std::exception &e) {
            debug::println("Caught exception: {}", e.what());
            // Exceptions from application customizations have no library parse classification.
            return unexpected<status_code>(status_code::error);
        } catch (...) { return unexpected<status_code>(status_code::error); }
    }

    constexpr status_code decode(integer &value, major_type major, byte additionalInfo) {
        if (major == major_type::UnsignedInteger) {
            value = integer(decode_unsigned(additionalInfo));
        } else if (major == major_type::NegativeInteger) {
            const auto decoded = decode_unsigned(additionalInfo);
            value              = integer(negative(decoded + 1));
        } else {
            return status_code::no_match_for_int_on_buffer;
        }

        return status_code::success;
    }

    template <IsSigned T>
        requires(!std::is_same_v<T, integer>)
    constexpr status_code decode(T &value, major_type major, byte additionalInfo) {
        if (major == major_type::UnsignedInteger) {
            const auto decoded = decode_unsigned(additionalInfo);
            // Default native integer decode intentionally slices through the target type.
            // strict_integer_decode keeps this check enabled for users that need representability.
            if constexpr (detail::strict_integer_decode_option_v<Options>) {
                if (!detail::unsigned_value_fits<T>(decoded)) {
                    return status_code::no_match_for_int_on_buffer;
                }
            }
            value = static_cast<T>(decoded);
        } else if (major == major_type::NegativeInteger) {
            const auto decoded = decode_unsigned(additionalInfo);
            // Default native integer decode intentionally slices through the target type.
            // strict_integer_decode keeps this check enabled for users that need representability.
            if constexpr (detail::strict_integer_decode_option_v<Options>) {
                if (!detail::negative_argument_fits<T>(decoded)) {
                    return status_code::no_match_for_int_on_buffer;
                }
            }
            value = static_cast<T>(T{-1} - static_cast<T>(decoded));
        } else {
            return status_code::no_match_for_int_on_buffer;
        }

        return status_code::success;
    }

    template <IsEnum U> constexpr status_code decode(U &value, major_type major, std::byte additionalInfo) {
        using underlying_type = std::underlying_type_t<U>;
        underlying_type result;

        // The encoder writes the number through its codecs, so read it through them
        auto status = this->decode_after_header(result, major, additionalInfo);
        if (status != status_code::success) {
            // Keep enum mismatch diagnostics, but let incomplete and codec failures propagate.
            return status == status_code::no_match_for_int_on_buffer || status == status_code::no_match_for_uint_on_buffer
                       ? status_code::no_match_for_enum_on_buffer
                       : status;
        }
        value = static_cast<U>(result);
        return status_code::success;
    }

    template <IsEnum U> constexpr status_code decode(U &value) {
        auto [major, additionalInfo] = read_initial_byte();
        return decode(value, major, additionalInfo);
    }

    template <IsUnsigned T> constexpr status_code decode(T &value, major_type major, byte additionalInfo) {
        if (major != major_type::UnsignedInteger) {
            return status_code::no_match_for_uint_on_buffer;
        }
        const auto decoded = decode_unsigned(additionalInfo);
        // Default native integer decode intentionally slices through the target type.
        // strict_integer_decode keeps this check enabled for users that need representability.
        if constexpr (detail::strict_integer_decode_option_v<Options>) {
            if (!detail::unsigned_value_fits<T>(decoded)) {
                return status_code::no_match_for_uint_on_buffer;
            }
        }
        value = static_cast<T>(decoded);

        return status_code::success;
    }

    constexpr status_code decode(negative &value, major_type major, byte additionalInfo) {
        if (major != major_type::NegativeInteger) {
            return status_code::no_match_for_nint_on_buffer;
        }
        const auto decoded = decode_unsigned(additionalInfo);
        value              = negative(decoded + 1);

        return status_code::success;
    }

    template <IsBinaryString T, std::size_t Min, std::size_t Max>
    constexpr status_code decode(bounded_size<T, Min, Max> &value, major_type major, byte additionalInfo) {
        return decode_bounded_bstr(value.value(), major, additionalInfo, Min, Max);
    }

    template <IsTextString T, std::size_t Min, std::size_t Max>
    constexpr status_code decode(bounded_size<T, Min, Max> &value, major_type major, byte additionalInfo) {
        return decode_bounded_tstr(value.value(), major, additionalInfo, Min, Max);
    }

    template <IsArray T, std::size_t Min, std::size_t Max>
    constexpr status_code decode(bounded_size<T, Min, Max> &value, major_type major, byte additionalInfo) {
        return decode_bounded_array(value.value(), major, additionalInfo, Min, Max);
    }

    template <IsMap T, std::size_t Min, std::size_t Max>
    constexpr status_code decode(bounded_size<T, Min, Max> &value, major_type major, byte additionalInfo) {
        return decode_bounded_map(value.value(), major, additionalInfo, Min, Max);
    }

    template <IsBinaryString T> constexpr status_code decode(dynamic_bounded_size<T> &value, major_type major, byte additionalInfo) {
        return decode_bounded_bstr(value.value(), major, additionalInfo, value.min_size(), value.max_size());
    }

    template <IsTextString T> constexpr status_code decode(dynamic_bounded_size<T> &value, major_type major, byte additionalInfo) {
        return decode_bounded_tstr(value.value(), major, additionalInfo, value.min_size(), value.max_size());
    }

    template <IsArray T> constexpr status_code decode(dynamic_bounded_size<T> &value, major_type major, byte additionalInfo) {
        return decode_bounded_array(value.value(), major, additionalInfo, value.min_size(), value.max_size());
    }

    template <IsMap T> constexpr status_code decode(dynamic_bounded_size<T> &value, major_type major, byte additionalInfo) {
        return decode_bounded_map(value.value(), major, additionalInfo, value.min_size(), value.max_size());
    }

    template <IsBinaryString T> constexpr status_code decode(T &t, major_type major, byte additionalInfo) {
        static_assert(!IsView<T> || IsConstView<T>, "if T is a view, it must be const, e.g std::span<const std::byte>");

        // Early return for incompatible view/buffer combination, before waiting on the payload
        if constexpr (IsConstView<T> && (!IsContiguous<InputBuffer> && IsContiguous<T>)) {
            return status_code::contiguous_view_on_non_contiguous_data;
        }

        // Early validation
        if (major != major_type::ByteString) {
            return status_code::no_match_for_bstr_on_buffer;
        }

        if (additionalInfo == static_cast<byte>(31)) {
            if constexpr (IsConstView<T>) {
                return status_code::no_match_for_bstr_on_buffer;
            } else if constexpr (IsFixedArray<T>) {
                return status_code::unexpected_group_size;
            } else {
                return decode_indef_bstr(t);
            }
        }

        return decode_definite_bstr(t, decode_unsigned(additionalInfo));
    }

    template <IsBinaryString T> constexpr status_code decode_definite_bstr(T &t, std::uint64_t bstring_size) {
        if constexpr (IsFixedArray<T> || (IsConstBinaryView<T> && detail::is_static_extent_span_v<T>)) {
            if (bstring_size != static_cast<std::uint64_t>(t.size())) {
                debug::println("Fixed array size mismatch: {} != {}", bstring_size, t.size());
                return status_code::unexpected_group_size;
            }
        }

        // Contiguous or sized input can validate this from its range-provided
        // extent without an explicit decoder prewalk. Unsized input deliberately
        // consumes and appends in one pass below; do not reserve from this
        // header alone. Incomplete decodes are terminal and may retain an
        // output prefix.
        const auto payload_size = require_bytes(bstring_size);
        if constexpr (!IsConstView<T>) {
            if (string_target_aliases_input(t)) {
                return status_code::input_output_aliasing;
            }
        }

        if constexpr (!IsConstView<T> && !IsContiguous<InputBuffer>) {
            if constexpr (!IsFixedArray<T> && std::ranges::sized_range<const InputBuffer>) {
                detail::appender<T>{}.reserve_for_append(t, bstring_size);
            }

            detail::appender<T> append;
            for (auto remaining = payload_size; remaining != 0; --remaining) {
                if constexpr (!std::ranges::sized_range<const InputBuffer>) {
                    if (reader_.empty(data_)) {
                        return status_code::incomplete;
                    }
                }
                append(t, static_cast<typename T::value_type>(reader_.read(data_)));
            }
            return status_code::success;
        }

        if constexpr (!IsConstView<T> && !IsFixedArray<T>) {
            detail::appender<T>{}.reserve_for_append(t, bstring_size);
        }

        auto bstring = take_bstring_payload(payload_size);

        // Now handle the target assignment based on contiguity constraints
        if constexpr (std::is_same_v<T, decltype(bstring)>) {
            // Direct assignment for same types
            t = std::move(bstring);
        } else if constexpr (IsConstView<T> && !IsContiguous<decltype(bstring)>) {
            // Can't directly construct a contiguous container from non-contiguous data
            // Either return an error or implement a copy-based approach

            // Error approach:
            return status_code::contiguous_view_on_non_contiguous_data;

            // Copy approach (if ownership semantics allow):
            // std::vector<typename T::value_type> temp(bstring.begin(), bstring.end());
            // t = T(...); // Construct from temp somehow
        } else if constexpr (IsConstView<T>) {
            t = T(std::ranges::data(bstring), std::ranges::size(bstring));
        } else if constexpr (IsFixedArray<T>) {
            if (bstring_size == 0U) {
                return status_code::success;
            }
            if constexpr (IsContiguous<T> && IsContiguous<decltype(bstring)>) {
                if (std::is_constant_evaluated()) {
                    std::ranges::copy(bstring, t.begin());
                } else {
                    std::memmove(std::ranges::data(t), std::ranges::data(bstring),
                                 std::ranges::size(bstring) * sizeof(typename T::value_type));
                }
            } else {
                std::ranges::copy(bstring, t.begin());
            }
        } else {
            detail::appender<T> append;
            detail::append_byte_range(append, t, bstring);
        }

        return status_code::success;
    }

    template <IsTextString T> constexpr status_code decode(T &t, major_type major, byte additionalInfo) {
        static_assert(!IsView<T> || IsConstView<T>, "if T is a view, it must be const, e.g tstr_view<std::deque<char>>");

        // Early return for incompatible view/buffer combination
        if constexpr (IsConstView<T> && (!IsContiguous<InputBuffer> && IsContiguous<T>)) {
            return status_code::contiguous_view_on_non_contiguous_data;
        }

        // Type check
        if (major != major_type::TextString) {
            return status_code::no_match_for_tstr_on_buffer;
        }

        if (additionalInfo == static_cast<byte>(31)) {
            if constexpr (IsConstView<T>) {
                return status_code::no_match_for_tstr_on_buffer;
            } else if constexpr (IsFixedArray<T>) {
                return status_code::unexpected_group_size;
            } else {
                return decode_indef_tstr(t);
            }
        }

        return decode_definite_tstr(t, decode_unsigned(additionalInfo));
    }

    template <IsTextString T> constexpr status_code decode_definite_tstr(T &t, std::uint64_t text_size) {
        if constexpr (IsConstTextView<T> && detail::is_static_extent_span_v<T>) {
            if (text_size != static_cast<std::uint64_t>(t.size())) {
                return status_code::unexpected_group_size;
            }
        }

        // Match definite bstr handling: only a range-provided availability
        // check can justify a reservation. Unsized input consumes once below
        // and retains a prefix if it reaches the end.
        const auto payload_size = require_bytes(text_size);
        if constexpr (!IsConstView<T>) {
            if (string_target_aliases_input(t)) {
                return status_code::input_output_aliasing;
            }
        }
        if constexpr (!IsConstView<T> && !IsContiguous<InputBuffer>) {
            if constexpr (!IsFixedArray<T> && std::ranges::sized_range<const InputBuffer>) {
                detail::appender<T>{}.reserve_for_append(t, text_size);
            }

            detail::appender<T> append;
            for (auto remaining = payload_size; remaining != 0; --remaining) {
                if constexpr (!std::ranges::sized_range<const InputBuffer>) {
                    if (reader_.empty(data_)) {
                        return status_code::incomplete;
                    }
                }
                const auto byte_value = std::to_integer<unsigned char>(reader_.read(data_));
                append(t, static_cast<typename T::value_type>(byte_value));
            }
            return status_code::success;
        }

        if constexpr (!IsConstView<T>) {
            detail::appender<T>{}.reserve_for_append(t, text_size);
        }

        auto text = take_text_payload(payload_size);
        if constexpr (IsConstView<T>) {
            using text_char = typename std::remove_cvref_t<T>::value_type;
            if constexpr (IsContiguous<T> && !IsContiguous<decltype(text)>) {
                return status_code::contiguous_view_on_non_contiguous_data;
            } else if constexpr (std::same_as<text_char, char> && !detail::is_static_extent_span_v<T>) {
                t = std::move(text);
            } else {
                t = T{reinterpret_cast<const text_char *>(text.data()), text.size()};
            }
        } else {
            detail::appender<T> append;
            detail::append_byte_range(append, t, text);
        }
        return status_code::success;
    }

    template <IsRangeOfCborValues T> constexpr status_code decode(T &value, major_type major, byte additionalInfo) {
        // Only the unbounded count-driven route needs this guard. Fixed targets
        // and bounded_size routes already have an application-selected count cap.
        if constexpr (IsMap<T>) {
            static_assert(!detail::builtin_decode_consumes_zero_bytes<self_t, typename T::key_type>() ||
                              !detail::builtin_decode_consumes_zero_bytes<self_t, typename T::mapped_type>(),
                          "Zero-byte container entries require an explicit count bound");
        } else if constexpr (!IsFixedArray<T>) {
            static_assert(!detail::builtin_decode_consumes_zero_bytes<self_t, typename T::value_type>(),
                          "Zero-byte container entries require an explicit count bound");
        }

        if constexpr (IsMap<T>) {
            if (major != major_type::Map) {
                return status_code::no_match_for_map_on_buffer;
            }
        } else {
            if (major != major_type::Array) {
                return status_code::no_match_for_array_on_buffer;
            }
        }

        if (additionalInfo == static_cast<byte>(31)) {
            if constexpr (IsFixedArray<T>) {
                return status_code::unexpected_group_size;
            } else if constexpr (IsMap<T>) {
                return decode_indef_map(value);
            } else {
                return decode_indef_array(value);
            }
        }

        return decode_definite_range(value, decode_unsigned(additionalInfo));
    }

    template <IsRangeOfCborValues T> constexpr status_code decode_definite_range(T &value, std::uint64_t length) {
        if constexpr (IsFixedArray<T>) {
            if (length != static_cast<std::uint64_t>(value.size())) {
                return status_code::unexpected_group_size;
            }
        }
        if constexpr (HasReserve<T>) {
            if constexpr (std::ranges::sized_range<const InputBuffer>) {
                // A known input size permits this lower-bound check without traversing
                // the input. A map entry has a key and a value, whereas an array
                // element has only one child. Do not walk an unsized range merely to
                // reserve from an untrusted container header.
                auto minimum_payload_length = length;
                if constexpr (IsMap<T>) {
                    if (length > std::numeric_limits<std::uint64_t>::max() / 2U) {
                        return status_code::incomplete;
                    }
                    minimum_payload_length = length * 2U;
                }

                const auto payload_status = detail::require_minimum_container_payload(reader_, data_, minimum_payload_length);
                if (payload_status != status_code::success) {
                    return payload_status;
                }
                if (std::cmp_greater(length, std::numeric_limits<typename T::size_type>::max())) {
                    throw std::length_error("CBOR array length exceeds target container size_type");
                }
                value.reserve(static_cast<typename T::size_type>(length));
            } else if (std::cmp_greater(length, std::numeric_limits<typename T::size_type>::max())) {
                throw std::length_error("CBOR array length exceeds target container size_type");
            }
        }
        // A header declares the segment to parse; it does not prove that an
        // unsized input contains it. Keep the element loop one-pass rather
        // than adding a validation traversal.
        detail::appender<T> appender_;
        if constexpr (!IsMap<T>) {
            return detail::decode_array_elements(*this, value, appender_, length);
        } else {
            std::optional<detail::decoded_map_pair<T>> entry;
            bool                                       key_complete{};
            bool                                       ended{};
            std::uint64_t                              count{};
            return detail::decode_map_elements<false>(*this, value, appender_, entry, key_complete, count, ended, 0, length);
        }

        return status_code::success;
    }

    template <std::uint64_t N> constexpr status_code decode(static_tag<N>, major_type major, byte additionalInfo) {
        if (major != major_type::Tag) {
            return status_code::no_match_for_tag_on_buffer;
        }
        std::uint64_t tag{};
        const auto    status = decode_tag_argument(additionalInfo, tag);
        if (status != status_code::success) {
            return status;
        }
        if (tag != N) {
            return status_code::no_match_for_tag;
        }
        return status_code::success;
    }

    template <std::uint64_t N> constexpr status_code decode(static_tag<N>, std::uint64_t tag) {
        if (tag != N) {
            return status_code::no_match_for_tag;
        }
        return status_code::success;
    }

    template <std::uint64_t N> constexpr status_code decode(static_tag<N> value) {
        auto [major, additionalInfo] = read_initial_byte();
        return decode(value, major, additionalInfo);
    }

    template <IsUnsigned T> constexpr status_code decode(dynamic_tag<T> &value, major_type major, byte additionalInfo) {
        if (major != major_type::Tag) {
            return status_code::no_match_for_tag_on_buffer;
        }

        std::uint64_t tag{};
        const auto    status = decode_tag_argument(additionalInfo, tag);
        if (status != status_code::success) {
            return status;
        }
        if (tag != static_cast<std::uint64_t>(value.cbor_tag)) {
            return status_code::no_match_for_tag;
        }

        return status_code::success;
    }

    template <IsUnsigned T> constexpr status_code decode(dynamic_tag<T> &value) {
        auto [major, additionalInfo] = read_initial_byte();
        return decode(value, major, additionalInfo);
    }

    template <IsTaggedTuple T> constexpr status_code decode(T &t, major_type major, byte additionalInfo) {
        if (major != major_type::Tag) {
            return status_code::no_match_for_tag_on_buffer;
        }

        std::uint64_t tag{};
        const auto    tag_status = decode_tag_argument(additionalInfo, tag);
        if (tag_status != status_code::success) {
            return tag_status;
        }
        if (tag != std::get<0>(t)) {
            return status_code::no_match_for_tag;
        }

        auto array_header_status = this->decode_wrapped_group(detail::tuple_tail(t));
        if (array_header_status != status_code::success) {
            return array_header_status;
        }
        return std::apply([this](auto &&...args) { return this->applier(std::forward<decltype(args)>(args)...); }, detail::tuple_tail(t));
    }

    template <IsTaggedTuple T> constexpr status_code decode(T &t, std::uint64_t tag) {
        if (tag != std::get<0>(t)) {
            return status_code::no_match_for_tag;
        }

        auto array_header_status = this->decode_wrapped_group(detail::tuple_tail(t));
        if (array_header_status != status_code::success) {
            return array_header_status;
        }
        return std::apply([this](auto &&...args) { return this->applier(std::forward<decltype(args)>(args)...); }, detail::tuple_tail(t));
    }

    template <typename T>
        requires(IsAggregate<T> && !IsClassWithDecodingOverload<self_t, T> && !HasIncompatibleDecodingCustomization<self_t, T>)
    constexpr status_code decode(T &value) {
        auto &&tuple = to_tuple(value);

        // Decode the tag
        auto result = status_code::success;
        if constexpr (HasInlineTag<T>) {
            result = decode(static_tag<T::cbor_tag>{});
        } else if constexpr (IsTag<T>) {
            result = decode(std::get<0>(tuple));
        }
        // Check if the tag was decoded successfully
        if (result != status_code::success) {
            return result;
        }

        // Decode the group header
        auto group_status = status_code::success;
        if constexpr (HasInlineTag<T> || !IsTag<T>) {
            group_status = this->decode_wrapped_group(tuple);
        } else {
            group_status = this->decode_wrapped_group(detail::tuple_tail(tuple));
        }
        // Check if the group was decoded successfully
        if (group_status != status_code::success) {
            return group_status;
        }

        // Decode the group and return the result
        if constexpr (HasInlineTag<T> || !IsTag<T>) {
            return std::apply([this](auto &&...args) { return this->applier(std::forward<decltype(args)>(args)...); }, tuple);
        } else {
            return std::apply([this](auto &&...args) { return this->applier(std::forward<decltype(args)>(args)...); },
                              detail::tuple_tail(tuple));
        }
    }

    template <typename T>
        requires(IsAggregate<T> && !IsClassWithDecodingOverload<self_t, T> && !HasIncompatibleDecodingCustomization<self_t, T>)
    constexpr status_code decode(T &value, major_type major, byte additionalInfo) {
        if constexpr (IsTag<T>) {
            if (major != major_type::Tag) {
                return status_code::no_match_for_tag_on_buffer;
            }

            auto        &&tuple = to_tuple(value);
            std::uint64_t tag{};
            const auto    status = decode_tag_argument(additionalInfo, tag);
            if (status != status_code::success) {
                return status;
            }
            return this->decode_tagged_aggregate(value, tag, tuple);
        } else {
            return decode_group_from_header(to_tuple(value), major, additionalInfo);
        }
    }

    template <typename T>
        requires(IsAggregate<T> && !IsClassWithDecodingOverload<self_t, T> && !HasIncompatibleDecodingCustomization<self_t, T>)
    constexpr status_code decode(T &value, std::uint64_t tag) {
        auto &&tuple = to_tuple(value);
        return this->decode_tagged_aggregate(value, tag, tuple);
    }

    template <typename T>
        requires IsClassWithTagOverload<T> && IsClassWithDecodingOverload<self_t, T> && (!HasIncompatibleDecodingCustomization<self_t, T>)
    constexpr status_code decode(T &value, std::uint64_t tag) {
        std::uint64_t class_tag;
        if constexpr (HasTagMember<T>) {
            class_tag = Access::cbor_tag(value);
        } else if constexpr (HasTagNonConstructible<T>) {
            class_tag = cbor_tag<T>();
        } else if constexpr (HasTagFreeFunction<T>) {
            class_tag = cbor_tag(value);
        }

        if (static_cast<decltype(tag)>(class_tag) != tag) {
            return status_code::no_match_for_tag;
        }
        return this->decode_without_tag(value);
    }

    template <typename T> constexpr status_code decode_tagged_aggregate(T &, const std::uint64_t tag, auto &&tuple) {
        static_assert(IsTag<T>, "Only tagged objects end up here. Otherwise they should have called the array overload because of tuple "
                                "cast. Are you calling this directly? Please don't.");

        if constexpr (HasInlineTag<T>) {
            if (tag != T::cbor_tag) {
                return status_code::no_match_for_tag;
            }
            auto array_header_status = this->decode_wrapped_group(tuple);
            if (array_header_status != status_code::success) {
                return array_header_status;
            }
            return std::apply([this](auto &&...args) { return this->applier(std::forward<decltype(args)>(args)...); }, tuple);
        } else {
            if (tag != std::get<0>(tuple)) {
                return status_code::no_match_for_tag;
            }
            auto array_header_status = this->decode_wrapped_group(detail::tuple_tail(tuple));
            if (array_header_status != status_code::success) {
                return array_header_status;
            }
            return std::apply([this](auto &&...args) { return this->applier(std::forward<decltype(args)>(args)...); },
                              detail::tuple_tail(tuple));
        }
    }

    template <IsUntaggedTuple T> constexpr status_code decode(T &value) {
        auto group_status = this->decode_wrapped_group(value);
        if (group_status != status_code::success) {
            return group_status;
        }
        return std::apply([this](auto &&...args) { return this->applier(std::forward<decltype(args)>(args)...); }, value);
    }

    template <IsUntaggedTuple T> constexpr status_code decode(T &value, major_type major, byte additionalInfo) {
        return decode_group_from_header(value, major, additionalInfo);
    }

    constexpr status_code decode(bool &value, major_type major, byte additionalInfo) {
        if (major != major_type::Simple) {
            return status_code::no_match_for_simple_on_buffer;
        }
        if (additionalInfo == static_cast<byte>(20)) {
            value = false;
        } else if (additionalInfo == static_cast<byte>(21)) {
            value = true;
        } else {

            return status_code::no_match_for_tag_simple_on_buffer;
        }
        return status_code::success;
    }

    constexpr status_code decode(std::nullptr_t &value, major_type major, byte additionalInfo) {
        if (major != major_type::Simple) {
            return status_code::no_match_for_simple_on_buffer;
        } else if (additionalInfo != static_cast<byte>(22)) {
            return status_code::no_match_for_tag_simple_on_buffer;
        }
        value = nullptr;
        return status_code::success;
    }

    constexpr status_code decode(float16_t &value, major_type major, byte additionalInfo) {
        if (major != major_type::Simple) {
            return status_code::no_match_for_simple_on_buffer;
        } else if (additionalInfo != static_cast<byte>(25)) {
            return status_code::no_match_for_tag_simple_on_buffer;
        }
        value = read_float16();
        return status_code::success;
    }

    constexpr status_code decode(float &value, major_type major, byte additionalInfo) {
        if (major != major_type::Simple) {
            return status_code::no_match_for_simple_on_buffer;
        } else if (additionalInfo != static_cast<byte>(26)) {
            return status_code::no_match_for_tag_simple_on_buffer;
        }
        value = read_float();
        return status_code::success;
    }

    constexpr status_code decode(double &value, major_type major, byte additionalInfo) {
        if (major != major_type::Simple) {
            return status_code::no_match_for_simple_on_buffer;
        } else if (additionalInfo != static_cast<byte>(27)) {
            return status_code::no_match_for_tag_simple_on_buffer;
        }
        value = read_double();
        return status_code::success;
    }

    constexpr status_code decode(std::string &value, major_type major, byte additionalInfo) {
        if (major != major_type::TextString) {
            return status_code::no_match_for_tstr_on_buffer;
        }
        if (additionalInfo == static_cast<byte>(31)) {
            return decode_indef_tstr(value);
        }
        return decode_definite_tstr(value, decode_unsigned(additionalInfo));
    }

    constexpr status_code decode_definite_tstr(std::string &value, std::uint64_t text_size) {
        // Match the generic text-string path: do not prewalk an unsized input
        // to validate this header or justify reservation.
        const auto payload_size = require_bytes(text_size);
        if (string_target_aliases_input(value)) {
            return status_code::input_output_aliasing;
        }

        if constexpr (!IsContiguous<InputBuffer>) {
            if constexpr (std::ranges::sized_range<const InputBuffer>) {
                const auto old_size = value.size();
                if (std::cmp_greater(payload_size, value.max_size() - old_size)) {
                    throw std::length_error("CBOR string length exceeds target container max_size");
                }
                value.reserve(old_size + static_cast<std::string::size_type>(payload_size));
            }

            for (auto remaining = payload_size; remaining != 0; --remaining) {
                if constexpr (!std::ranges::sized_range<const InputBuffer>) {
                    if (reader_.empty(data_)) {
                        return status_code::incomplete;
                    }
                }
                value.push_back(static_cast<char>(std::to_integer<unsigned char>(reader_.read(data_))));
            }
            return status_code::success;
        }

        if constexpr (IsContiguous<InputBuffer>) {
            auto text = take_text_payload(payload_size);
            // Append also reuses retained storage when the caller has cleared the target.
            value.append(text.data(), text.size());
        } else {
            const auto old_size = value.size();
            if (std::cmp_greater(payload_size, value.max_size() - old_size)) {
                throw std::length_error("CBOR string length exceeds target container max_size");
            }
            value.resize(old_size + static_cast<std::string::size_type>(payload_size));

            auto       text        = take_text_payload(payload_size);
            const auto destination = value.begin() + static_cast<std::string::difference_type>(old_size);
            std::ranges::copy(text, destination);
        }
        return status_code::success;
    }

    template <typename Traits>
    constexpr status_code decode(std::basic_string_view<std::byte, Traits> &value, major_type major, byte additionalInfo) {
        if constexpr (!IsContiguous<InputBuffer>) {
            return status_code::contiguous_view_on_non_contiguous_data;
        } else {
            if (major != major_type::ByteString) {
                return status_code::no_match_for_bstr_on_buffer;
            }
            if (additionalInfo == static_cast<byte>(31)) {
                return status_code::no_match_for_bstr_on_buffer;
            }
            return decode_definite_bstr(value, decode_unsigned(additionalInfo));
        }
    }

    template <typename Traits>
    constexpr status_code decode_definite_bstr(std::basic_string_view<std::byte, Traits> &value, std::uint64_t length_u64) {
        if constexpr (!IsContiguous<InputBuffer>) {
            return status_code::contiguous_view_on_non_contiguous_data;
        } else {
            if (length_u64 == 0) {
                value = {};
                return status_code::success;
            }

            if constexpr (std::numeric_limits<size_type>::max() < std::numeric_limits<std::uint64_t>::max()) {
                if (length_u64 > static_cast<std::uint64_t>(std::numeric_limits<size_type>::max())) {
                    return status_code::size_limit_exceeded;
                }
            }

            const auto length = static_cast<size_type>(length_u64);
            if (reader_.empty(data_, length - 1)) {
                return status_code::incomplete;
            }

            const auto *begin = std::ranges::data(data_) + reader_.position_;
            value             = std::basic_string_view<std::byte, Traits>(reinterpret_cast<const std::byte *>(begin), length);
            reader_.position_ += length;
            return status_code::success;
        }
    }

    constexpr status_code decode(std::string_view &value, major_type major, byte additionalInfo) {
        if constexpr (!IsContiguous<InputBuffer>) {
            return status_code::contiguous_view_on_non_contiguous_data;
        } else {
            if (major != major_type::TextString) {
                return status_code::no_match_for_tstr_on_buffer;
            }
            if (additionalInfo == static_cast<byte>(31)) {
                return status_code::no_match_for_tstr_on_buffer;
            }
            return decode_definite_tstr(value, decode_unsigned(additionalInfo));
        }
    }

    constexpr status_code decode_definite_tstr(std::string_view &value, std::uint64_t text_size) {
        if constexpr (!IsContiguous<InputBuffer>) {
            return status_code::contiguous_view_on_non_contiguous_data;
        } else {
            value = decode_text_payload(text_size);
            return status_code::success;
        }
    }

    template <typename T> constexpr status_code decode(std::optional<T> &value, major_type major, byte additionalInfo) {
        if (major == major_type::Simple && additionalInfo == static_cast<byte>(22)) {
            value = std::nullopt;
            return status_code::success;
        } else {
            using value_type = std::remove_cvref_t<T>;
            auto t           = detail::make_decode_value_for_optional<value_type>(value);
            auto result      = decode_after_header(t, major, additionalInfo);
            if (result == status_code::success) {
                value = std::move(t);
            }
            return result;
        }
        return status_code::no_match_for_optional_on_buffer;
    }

    template <typename U> constexpr status_code decode([[maybe_unused]] as_named_map<U> value) {
#if CBOR_TAGS_HAS_NAMED_REFLECTION
        return detail::decode_named_map(*this, value.value_);
#else
        static_assert(always_false<std::remove_cvref_t<U>>::value,
                      "as_named_map requires named reflection (C++26 std::meta or Boost.PFR field names)");
        return status_code::error;
#endif
    }

    template <IsVariant Variant> constexpr status_code decode(Variant &value, major_type major, byte additionalInfo) {
        std::optional<std::uint64_t> tag;
        return decode_variant(value, major, additionalInfo, tag);
    }

    template <typename Header>
        requires(IsTextHeader<Header> || IsBinaryHeader<Header> || IsArrayHeader<Header> || IsMapHeader<Header>)
    constexpr status_code decode_size_header(Header &value, byte additionalInfo) {
        const bool indefinite = additionalInfo == static_cast<byte>(31);
        value                 = {.size = indefinite ? 0 : decode_unsigned(additionalInfo), .indefinite = indefinite};
        return status_code::success;
    }

    constexpr status_code decode(as_text_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::TextString) {
            return status_code::no_match_for_tstr_on_buffer;
        }
        return decode_size_header(value, additionalInfo);
    }
    constexpr status_code decode_definite_tstr(as_text_any &value, std::uint64_t text_size) {
        value = {.size = text_size, .indefinite = false};
        return status_code::success;
    }
    constexpr status_code decode(as_bstr_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::ByteString) {
            return status_code::no_match_for_bstr_on_buffer;
        }
        return decode_size_header(value, additionalInfo);
    }
    constexpr status_code decode_definite_bstr(as_bstr_any &value, std::uint64_t bstring_size) {
        value = {.size = bstring_size, .indefinite = false};
        return status_code::success;
    }
    constexpr status_code decode(as_array_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::Array) {
            return status_code::no_match_for_array_on_buffer;
        }
        return decode_size_header(value, additionalInfo);
    }
    constexpr status_code decode(as_map_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::Map) {
            return status_code::no_match_for_map_on_buffer;
        }
        return decode_size_header(value, additionalInfo);
    }
    constexpr status_code decode(as_tag_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::Tag) {
            return status_code::no_match_for_tag_on_buffer;
        }
        return decode_tag_argument(additionalInfo, value.tag);
    }
    constexpr status_code decode(as_tag_any &value, std::uint64_t tag) {
        value.tag = tag;
        return status_code::success;
    }

    constexpr status_code decode(indefinite_break &, major_type major, byte additionalInfo) {
        if (major != major_type::Simple) {
            return status_code::no_match_for_simple_on_buffer;
        }
        return additionalInfo == static_cast<byte>(31) ? status_code::success : status_code::no_match_for_tag_simple_on_buffer;
    }

    template <typename RawView>
        requires IsEncodedItemView<RawView>
    constexpr status_code decode_encoded_view(RawView &value, std::optional<major_type> expected_major, status_code major_mismatch) {
        if (reader_.empty(data_)) {
            return status_code::incomplete;
        }

        const auto                                             start = tell();
        detail::raw_encoded_item_bounds<iterator_t, size_type> bounds{};
        const auto                                             status =
            detail::read_raw_encoded_item_bounds<InputBuffer, size_type>(data_, start, expected_major, major_mismatch, bounds);
        if (status != status_code::success) {
            return status;
        }

        assign_encoded_view(value, bounds.start, bounds.cursor, bounds.size);
        if constexpr (IsContiguous<InputBuffer>) {
            reader_.position_ += bounds.size;
        } else {
            reader_.position_ = bounds.cursor;
            reader_.current_offset_ += bounds.size;
        }

        return status_code::success;
    }

    template <typename RawView>
        requires IsEncodedItemView<RawView>
    constexpr status_code decode(RawView &value) {
        if constexpr (IsEncodedArrayView<RawView>) {
            return decode_encoded_view(value, major_type::Array, status_code::no_match_for_array_on_buffer);
        } else if constexpr (IsEncodedMapView<RawView>) {
            return decode_encoded_view(value, major_type::Map, status_code::no_match_for_map_on_buffer);
        } else {
            // No expected major: the mismatch status is never used.
            return decode_encoded_view(value, std::nullopt, status_code::error);
        }
    }

    template <typename RawView>
        requires IsEncodedItemView<RawView>
    constexpr status_code decode(RawView &value, major_type major, byte) {
        if constexpr (IsEncodedArrayView<RawView>) {
            if (major != major_type::Array) {
                return status_code::no_match_for_array_on_buffer;
            }
        } else if constexpr (IsEncodedMapView<RawView>) {
            if (major != major_type::Map) {
                return status_code::no_match_for_map_on_buffer;
            }
        }
        reader_.seek(-1);
        return decode(value);
    }

    constexpr status_code decode(simple &value, major_type major, byte additionalInfo) {
        if (major != major_type::Simple) {
            return status_code::no_match_for_simple_on_buffer;
        } else if (additionalInfo < static_cast<byte>(24)) {
            value = simple{static_cast<simple::value_type>(additionalInfo)};
        } else if (additionalInfo == static_cast<byte>(24)) {
            value = simple{static_cast<simple::value_type>(read_uint8())};
        } else {
            return status_code::no_match_for_tag_simple_on_buffer;
        }

        return status_code::success;
    }

    template <typename F> constexpr status_code decode(bstr_sink<F> &sink, major_type major, byte additionalInfo) {
        return decode_string_sink<major_type::ByteString>(sink, major, additionalInfo);
    }

    template <typename T>
        requires(IsAnyBoundedSizeWrapper<T> && detail::IsSink<typename T::value_type>)
    constexpr status_code decode(T &, major_type, byte) {
        static_assert(always_false<T>::value, "sinks take no size bounds, return a status_code from the callback instead");
        return status_code::error;
    }

    template <typename F> constexpr status_code decode(tstr_sink<F> &sink, major_type major, byte additionalInfo) {
        return decode_string_sink<major_type::TextString>(sink, major, additionalInfo);
    }

    template <typename T, typename F> constexpr status_code decode(array_sink<T, F> &sink, major_type major, byte additionalInfo) {
        static_assert(!detail::builtin_decode_consumes_zero_bytes<self_t, T>(),
                      "as_array_sink elements must consume input, or a large count never ends");
        if (major != major_type::Array) {
            return status_code::no_match_for_array_on_buffer;
        }

        const bool indefinite = additionalInfo == static_cast<byte>(31);
        const auto size       = indefinite ? std::uint64_t{} : decode_unsigned(additionalInfo);
        for (std::uint64_t index = 0; indefinite || index != size; ++index) {
            T           element{};
            status_code status{};
            if (indefinite) {
                const auto [element_major, element_info] = read_initial_byte();
                if (element_major == major_type::Simple && element_info == static_cast<byte>(31)) {
                    return status_code::success;
                }
                status = decode_after_header(element, element_major, element_info);
            } else {
                status = decode(element);
            }
            if (status != status_code::success) {
                return status;
            }

            status = sink.deliver(std::move(element));
            if (status != status_code::success) {
                return status;
            }
        }
        return status_code::success;
    }

    template <typename K, typename V, typename F>
    constexpr status_code decode(map_sink<K, V, F> &sink, major_type major, byte additionalInfo) {
        static_assert(!detail::builtin_decode_consumes_zero_bytes<self_t, K>() || !detail::builtin_decode_consumes_zero_bytes<self_t, V>(),
                      "as_map_sink entries must consume input, or a large count never ends");
        if (major != major_type::Map) {
            return status_code::no_match_for_map_on_buffer;
        }

        const bool indefinite = additionalInfo == static_cast<byte>(31);
        const auto size       = indefinite ? std::uint64_t{} : decode_unsigned(additionalInfo);
        for (std::uint64_t index = 0; indefinite || index != size; ++index) {
            K           key{};
            V           value{};
            status_code status{};
            if (indefinite) {
                const auto [key_major, key_info] = read_initial_byte();
                if (key_major == major_type::Simple && key_info == static_cast<byte>(31)) {
                    return status_code::success;
                }
                status = decode_after_header(key, key_major, key_info);
                if (status != status_code::success) {
                    return status;
                }

                // A break between a key and its value is malformed
                const auto [value_major, value_info] = read_initial_byte();
                if (value_major == major_type::Simple && value_info == static_cast<byte>(31)) {
                    return status_code::malformed_structure;
                }
                status = decode_after_header(value, value_major, value_info);
            } else {
                status = decode(key);
                if (status != status_code::success) {
                    return status;
                }
                status = decode(value);
            }
            if (status != status_code::success) {
                return status;
            }

            status = sink.deliver(std::move(key), std::move(value));
            if (status != status_code::success) {
                return status;
            }
        }
        return status_code::success;
    }

    template <typename C, bool DecodeTag = true>
        requires(IsClassWithDecodingOverload<self_t, C> && !HasIncompatibleDecodingCustomization<self_t, C>)
    constexpr status_code decode_class_impl(C &value) {
        constexpr bool has_transcode      = HasTranscodeMethod<self_t, C>;
        constexpr bool has_decode         = HasDecodeMethod<self_t, C>;
        constexpr bool has_free_decode    = HasDecodeFreeFunction<self_t, C>;
        constexpr bool has_free_transcode = HasTranscodeFreeFunction<self_t, C>;

        static_assert(has_transcode ^ has_decode ^ has_free_decode ^ has_free_transcode,
                      "Class must have either (non-const) transcode(T& transcoder, O&& obj) or decode method, also do not forget to return "
                      "value from the "
                      "transcoding operation! "
                      "Give friend access if members are private, i.e friend cbor::tags::Access (full namespace is required)");

        // Automatic tag decoding - only performed if NOT in a variant context
        // In a variant context the tag is already decoded. The reason is that
        // a variant can hold multiple tags, and the tag is decoded once, then we find a matching type among the variant
        // alternatives. If we are here, then we have already checked that this is the right tag.
        if constexpr (DecodeTag && IsClassWithTagOverload<C>) {
            auto        tag = detail::get_major_6_tag_from_class(value);
            status_code tag_status;

            // Numeric metadata must validate both the tag major type and its value.
            if constexpr (detail::is_customization_tag_wrapper_v<std::remove_cvref_t<decltype(tag)>>) {
                if constexpr (requires { this->decode(std::move(tag)); }) {
                    tag_status = this->decode(std::move(tag));
                } else {
                    // Core dynamic-tag decoding takes a mutable expected-tag wrapper.
                    tag_status = this->decode(tag);
                }
            } else {
                auto expected_tag = dynamic_tag<std::uint64_t>{static_cast<std::uint64_t>(std::move(tag))};
                tag_status        = this->decode(expected_tag);
            }

            if (tag_status != status_code::success) {
                return tag_status;
            }
        }

        if constexpr (has_transcode) {
            auto result = Access::transcode(*this, value);
            return result.has_value() ? status_code::success : result.error();
        } else if constexpr (has_decode) {
            auto result = Access::decode(*this, value);
            return result.has_value() ? status_code::success : result.error();
        } else if constexpr (has_free_decode) {
            /* This requires an indirect call in order for some compilers to find the overload. */
            auto result = detail::adl_indirect_decode(*this, std::forward<C>(value));
            return result.has_value() ? status_code::success : result.error();
        } else {
            static_assert(has_free_transcode);
            /* Transcode does not require an indirect call, because no other methods exist with the same name (decode) */
            auto result = transcode(*this, std::forward<C>(value));
            return result.has_value() ? status_code::success : result.error();
        }
    }

    template <typename C>
        requires(IsClassWithDecodingOverload<self_t, C> && !HasIncompatibleDecodingCustomization<self_t, C>)
    constexpr status_code decode(C &value) {
        return decode_class_impl<C, true>(value);
    }

    template <typename C>
        requires(IsClassWithDecodingOverload<self_t, C> && !HasIncompatibleDecodingCustomization<self_t, C>)
    constexpr status_code decode_without_tag(C &value) {
        return decode_class_impl<C, false>(value);
    }

    template <typename C>
        requires(IsClassWithDecodingOverload<self_t, C> && !HasIncompatibleDecodingCustomization<self_t, C>)
    constexpr status_code decode(C &value, major_type, byte) {
        reader_.seek(-1);
        return this->decode(value);
    }

    template <typename C>
        requires HasIncompatibleDecodingCustomization<self_t, C>
    constexpr status_code decode(C &) {
        static_assert(always_false<C>::value,
                      "custom decode/transcode must return a result with has_value() convertible to bool and error() convertible to "
                      "cbor::tags::status_code");
        return status_code::error;
    }

    template <typename C>
        requires HasIncompatibleDecodingCustomization<self_t, C>
    constexpr status_code decode(C &, major_type, byte) {
        static_assert(always_false<C>::value,
                      "custom decode/transcode must return a result with has_value() convertible to bool and error() convertible to "
                      "cbor::tags::status_code");
        return status_code::error;
    }

    template <typename C>
        requires HasIncompatibleDecodingCustomization<self_t, C>
    constexpr status_code decode(C &, std::uint64_t) {
        static_assert(always_false<C>::value,
                      "custom decode/transcode must return a result with has_value() convertible to bool and error() convertible to "
                      "cbor::tags::status_code");
        return status_code::error;
    }

    template <typename T> constexpr status_code decode(T &value) {
        if (reader_.empty(data_)) {
            return status_code::incomplete;
        }
        const auto [majorType, additionalInfo] = read_initial_byte();
        return decode(value, majorType, additionalInfo);
    }

    // The header of this value is read. A codec that only has decode(T &) for
    // the type reads the header itself, so step back the one byte and call
    // that, the same as for a type with its own decode
    template <typename T> constexpr status_code decode_after_header(T &value, major_type major, byte additionalInfo) {
        using customization = detail::codec_payload_mixin_customization<self_t>;
        if constexpr (customization::template wants_first_byte<std::remove_cvref_t<T>, detail::payload_decode_context::header>()) {
            reader_.seek(-1);
            return this->decode_from_first_byte(value);
        } else {
            return this->decode(value, major, additionalInfo);
        }
    }

    // The tag of this variant alternative is read. A codec with nothing that
    // takes the tag reads it itself, so go back to where the tag starts
    template <typename T> constexpr status_code decode_after_tag(T &value, std::uint64_t tag, byte additionalInfo) {
        using customization = detail::codec_payload_mixin_customization<self_t>;
        if constexpr (customization::template wants_first_byte<std::remove_cvref_t<T>, detail::payload_decode_context::tag>()) {
            const auto tag_bytes = static_cast<std::ptrdiff_t>(tag_number_bytes(additionalInfo));

            if constexpr (detail::HasDecodedCborTagObserver<self_t>) {
                // This tag was already observed. Suppress only its repeated read,
                // leaving nested payload tags and later items visible to observers.
                const tag_observed_once guard{reread_tag_end_, std::exchange(reread_tag_end_, current_offset())};

                reader_.seek(-1 - tag_bytes);
                return this->decode_from_first_byte(value);
            } else {
                reader_.seek(-1 - tag_bytes);
                return this->decode_from_first_byte(value);
            }
        } else {
            return this->decode(value, tag);
        }
    }

    template <typename Header>
        requires(IsTextHeader<Header> || IsBinaryHeader<Header> || IsArrayHeader<Header> || IsMapHeader<Header>)
    constexpr status_code decode_bounded_indefinite_header(Header &value, std::size_t min, std::size_t max) {
        // An indefinite header cannot prove any nontrivial size bound, even
        // when size_t's maximum is smaller than the CBOR argument range.
        if (min != 0 || std::cmp_less(max, std::numeric_limits<std::uint64_t>::max())) {
            return status_code::size_limit_exceeded;
        }
        value = {.size = 0, .indefinite = true};
        return status_code::success;
    }

    template <IsBinaryString T>
    constexpr status_code decode_bounded_bstr(T &wrapped, major_type major, byte additionalInfo, std::size_t min, std::size_t max) {
        if constexpr (IsConstView<T> && (!IsContiguous<InputBuffer> && IsContiguous<T>)) {
            return status_code::contiguous_view_on_non_contiguous_data;
        }
        if (major != major_type::ByteString) {
            return status_code::no_match_for_bstr_on_buffer;
        }

        if constexpr (IsIndefiniteWrapper<T>) {
            if (additionalInfo != static_cast<byte>(31)) {
                return status_code::no_match_for_bstr_on_buffer;
            }
            if constexpr (IsFixedArray<indefinite_value_t<T>>) {
                return status_code::unexpected_group_size;
            }
            return decode_indef_bstr<true>(wrapped.value_, {.min_size = min, .max_size = max});
        } else {
            if (additionalInfo == static_cast<byte>(31)) {
                if constexpr (IsBinaryHeader<T>) {
                    return decode_bounded_indefinite_header(wrapped, min, max);
                } else if constexpr (IsConstView<T>) {
                    return status_code::no_match_for_bstr_on_buffer;
                } else if constexpr (IsFixedArray<T>) {
                    return status_code::unexpected_group_size;
                } else if constexpr (std::ranges::range<T>) {
                    return decode_indef_bstr<true>(wrapped, {.min_size = min, .max_size = max});
                } else {
                    return decode(wrapped, major, additionalInfo);
                }
            }

            const auto size   = decode_unsigned(additionalInfo);
            const auto status = detail::bounded_size_status(size, min, max);
            if (status != status_code::success) {
                return status;
            }
            return decode_definite_bstr(wrapped, size);
        }
    }

    template <IsTextString T>
    constexpr status_code decode_bounded_tstr(T &wrapped, major_type major, byte additionalInfo, std::size_t min, std::size_t max) {
        static_assert(!IsView<T> || IsConstView<T>, "if T is a view, it must be const, e.g tstr_view<std::deque<char>>");
        if constexpr (IsConstView<T> && (!IsContiguous<InputBuffer> && IsContiguous<T>)) {
            return status_code::contiguous_view_on_non_contiguous_data;
        }
        if (major != major_type::TextString) {
            return status_code::no_match_for_tstr_on_buffer;
        }

        if constexpr (IsIndefiniteWrapper<T>) {
            if (additionalInfo != static_cast<byte>(31)) {
                return status_code::no_match_for_tstr_on_buffer;
            }
            if constexpr (IsFixedArray<indefinite_value_t<T>>) {
                return status_code::unexpected_group_size;
            }
            return decode_indef_tstr<true>(wrapped.value_, {.min_size = min, .max_size = max});
        } else {
            if (additionalInfo == static_cast<byte>(31)) {
                if constexpr (IsTextHeader<T>) {
                    return decode_bounded_indefinite_header(wrapped, min, max);
                } else if constexpr (IsConstView<T>) {
                    return status_code::no_match_for_tstr_on_buffer;
                } else if constexpr (IsFixedArray<T>) {
                    return status_code::unexpected_group_size;
                } else if constexpr (std::ranges::range<T>) {
                    return decode_indef_tstr<true>(wrapped, {.min_size = min, .max_size = max});
                } else {
                    return decode(wrapped, major, additionalInfo);
                }
            }

            const auto size   = decode_unsigned(additionalInfo);
            const auto status = detail::bounded_size_status(size, min, max);
            if (status != status_code::success) {
                return status;
            }
            return decode_definite_tstr(wrapped, size);
        }
    }

    template <IsArray T>
    constexpr status_code decode_bounded_array(T &wrapped, major_type major, byte additionalInfo, std::size_t min, std::size_t max) {
        if (major != major_type::Array) {
            return status_code::no_match_for_array_on_buffer;
        }

        if constexpr (IsIndefiniteWrapper<T>) {
            if (additionalInfo != static_cast<byte>(31)) {
                return status_code::no_match_for_array_on_buffer;
            }
            if constexpr (IsFixedArray<indefinite_value_t<T>>) {
                return status_code::unexpected_group_size;
            }
            return decode_indef_array<true>(wrapped.value_, {.min_size = min, .max_size = max});
        } else {
            if (additionalInfo == static_cast<byte>(31)) {
                if constexpr (IsArrayHeader<T>) {
                    return decode_bounded_indefinite_header(wrapped, min, max);
                } else if constexpr (IsFixedArray<T>) {
                    return status_code::unexpected_group_size;
                } else if constexpr (IsRangeOfCborValues<T>) {
                    return decode_indef_array<true>(wrapped, {.min_size = min, .max_size = max});
                } else {
                    return decode(wrapped, major, additionalInfo);
                }
            }

            const auto size   = decode_unsigned(additionalInfo);
            const auto status = detail::bounded_size_status(size, min, max);
            if (status != status_code::success) {
                return status;
            }
            if constexpr (IsArrayHeader<std::remove_cvref_t<T>>) {
                wrapped = {.size = size, .indefinite = false};
                return status_code::success;
            } else {
                return decode_definite_range(wrapped, size);
            }
        }
    }

    template <IsMap T>
    constexpr status_code decode_bounded_map(T &wrapped, major_type major, byte additionalInfo, std::size_t min, std::size_t max) {
        if (major != major_type::Map) {
            return status_code::no_match_for_map_on_buffer;
        }

        if constexpr (IsIndefiniteWrapper<T>) {
            if (additionalInfo != static_cast<byte>(31)) {
                return status_code::no_match_for_map_on_buffer;
            }
            return decode_indef_map<true>(wrapped.value_, {.min_size = min, .max_size = max});
        } else {
            if (additionalInfo == static_cast<byte>(31)) {
                if constexpr (IsMapHeader<T>) {
                    return decode_bounded_indefinite_header(wrapped, min, max);
                } else if constexpr (IsRangeOfCborValues<T>) {
                    return decode_indef_map<true>(wrapped, {.min_size = min, .max_size = max});
                } else {
                    return decode(wrapped, major, additionalInfo);
                }
            }

            const auto size   = decode_unsigned(additionalInfo);
            const auto status = detail::bounded_size_status(size, min, max);
            if (status != status_code::success) {
                return status;
            }
            if constexpr (IsMapHeader<std::remove_cvref_t<T>>) {
                wrapped = {.size = size, .indefinite = false};
                return status_code::success;
            } else {
                return decode_definite_range(wrapped, size);
            }
        }
    }

// Keep the scalar reader chain inline as more container codecs share it;
// an out-of-line adapter adds a call for every integer in synchronous loops.
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    constexpr uint64_t decode_unsigned(byte additionalInfo) {
        if (additionalInfo < static_cast<byte>(24)) {
            return static_cast<uint64_t>(additionalInfo);
        }
        return read_unsigned(additionalInfo);
    }

    constexpr status_code decode_tag_argument(byte additionalInfo, std::uint64_t &tag) {
        tag = decode_unsigned(additionalInfo);
        if constexpr (detail::HasDecodedCborTagObserver<self_t>) {
            if (reread_tag_end_ == current_offset()) {
                return status_code::success;
            }
            return static_cast<self_t &>(*this).observe_decoded_cbor_tag(tag);
        }
        return status_code::success;
    }

    constexpr int64_t decode_integer(byte additionalInfo) {
        uint64_t value = decode_unsigned(additionalInfo);
        return -1 - static_cast<int64_t>(value);
    }

    constexpr auto decode_bstring(byte additionalInfo) { return decode_bstring_payload(decode_unsigned(additionalInfo)); }

    constexpr auto decode_bstring_payload(std::uint64_t length) { return take_bstring_payload(require_bytes(length)); }

    constexpr auto decode_text(byte additionalInfo) { return decode_text_payload(decode_unsigned(additionalInfo)); }

    constexpr auto decode_text_payload(std::uint64_t length) { return take_text_payload(require_bytes(length)); }

    template <bool CheckBounds = false, typename T> constexpr status_code decode_indef_bstr(T &out, decode_size_bounds bounds = {}) {
        if (string_target_aliases_input(out)) {
            return status_code::input_output_aliasing;
        }

        detail::appender<T>            appender_;
        [[maybe_unused]] std::uint64_t size{};
        while (true) {
            auto [major, additionalInfo] = read_initial_byte();
            if (major == major_type::Simple && additionalInfo == static_cast<byte>(31)) {
                if constexpr (CheckBounds) {
                    return size >= bounds.min_size ? status_code::success : status_code::size_limit_exceeded;
                } else {
                    return status_code::success;
                }
            }
            if (major != major_type::ByteString || additionalInfo == static_cast<byte>(31)) {
                return status_code::malformed_structure;
            }

            const auto chunk_size = decode_unsigned(additionalInfo);
            if constexpr (CheckBounds) {
                if (chunk_size > bounds.max_size || size > bounds.max_size - chunk_size) {
                    return status_code::size_limit_exceeded;
                }
            }
            if constexpr (!IsContiguous<InputBuffer>) {
                const auto payload_size = require_bytes(chunk_size);
                for (auto remaining = payload_size; remaining != 0; --remaining) {
                    if constexpr (!std::ranges::sized_range<const InputBuffer>) {
                        if (reader_.empty(data_)) {
                            return status_code::incomplete;
                        }
                    }
                    appender_(out, static_cast<typename T::value_type>(reader_.read(data_)));
                }
            } else {
                auto chunk = decode_bstring_payload(chunk_size);
                appender_(out, chunk);
            }
            if constexpr (CheckBounds) {
                size += chunk_size;
            }
        }
    }

    template <bool CheckBounds = false, typename T> constexpr status_code decode_indef_tstr(T &out, decode_size_bounds bounds = {}) {
        if (string_target_aliases_input(out)) {
            return status_code::input_output_aliasing;
        }

        detail::appender<T>            appender_;
        [[maybe_unused]] std::uint64_t size{};
        while (true) {
            auto [major, additionalInfo] = read_initial_byte();
            if (major == major_type::Simple && additionalInfo == static_cast<byte>(31)) {
                if constexpr (CheckBounds) {
                    return size >= bounds.min_size ? status_code::success : status_code::size_limit_exceeded;
                } else {
                    return status_code::success;
                }
            }
            if (major != major_type::TextString || additionalInfo == static_cast<byte>(31)) {
                return status_code::malformed_structure;
            }

            const auto chunk_size = decode_unsigned(additionalInfo);
            if constexpr (CheckBounds) {
                if (chunk_size > bounds.max_size || size > bounds.max_size - chunk_size) {
                    return status_code::size_limit_exceeded;
                }
            }
            if constexpr (!IsContiguous<InputBuffer>) {
                const auto payload_size = require_bytes(chunk_size);
                for (auto remaining = payload_size; remaining != 0; --remaining) {
                    if constexpr (!std::ranges::sized_range<const InputBuffer>) {
                        if (reader_.empty(data_)) {
                            return status_code::incomplete;
                        }
                    }
                    const auto byte_value = std::to_integer<unsigned char>(reader_.read(data_));
                    appender_(out, static_cast<typename T::value_type>(byte_value));
                }
            } else {
                auto chunk = decode_text_payload(chunk_size);
                appender_(out, chunk);
            }
            if constexpr (CheckBounds) {
                size += chunk_size;
            }
        }
    }

    template <major_type Major, typename Sink> constexpr status_code decode_string_sink(Sink &sink, major_type major, byte additionalInfo) {
        if (major != Major) {
            return Major == major_type::TextString ? status_code::no_match_for_tstr_on_buffer : status_code::no_match_for_bstr_on_buffer;
        }
        if (additionalInfo != static_cast<byte>(31)) {
            return decode_sink_payload(sink, decode_unsigned(additionalInfo));
        }

        // Indefinite strings are definite chunks of the same type up to a break
        while (true) {
            const auto [chunk_major, chunk_info] = read_initial_byte();
            if (chunk_major == major_type::Simple && chunk_info == static_cast<byte>(31)) {
                return status_code::success;
            }
            if (chunk_major != Major || chunk_info == static_cast<byte>(31)) {
                return status_code::malformed_structure;
            }
            const auto status = decode_sink_payload(sink, decode_unsigned(chunk_info));
            if (status != status_code::success) {
                return status;
            }
        }
    }

    // Contiguous input hands over the payload in place, anything else in copied pieces
    template <typename Sink> constexpr status_code decode_sink_payload(Sink &sink, std::uint64_t length) {
        const auto payload_size = require_bytes(length);
        if (payload_size == 0) {
            return status_code::success;
        }
        if constexpr (IsContiguous<InputBuffer>) {
            return sink.deliver(take_bstring_payload(payload_size));
        } else {
            std::array<byte, 256> piece{};
            for (auto remaining = payload_size; remaining != 0;) {
                const auto count = static_cast<std::size_t>(std::min<size_type>(remaining, piece.size()));
                for (std::size_t index = 0; index != count; ++index) {
                    if constexpr (!std::ranges::sized_range<const InputBuffer>) {
                        if (reader_.empty(data_)) {
                            return status_code::incomplete;
                        }
                    }
                    piece[index] = static_cast<byte>(reader_.read(data_));
                }

                const auto status = sink.deliver(std::span<const byte>{piece}.first(count));
                if (status != status_code::success) {
                    return status;
                }
                remaining -= count;
            }
            return status_code::success;
        }
    }

    template <bool CheckBounds = false, typename T> constexpr status_code decode_indef_array(T &value, decode_size_bounds bounds = {}) {
        detail::appender<T> append;
        std::uint64_t       count{};
        bool                ended{};
        return detail::decode_indefinite_array_elements<CheckBounds>(*this, value, append, count, ended, bounds.min_size, bounds.max_size);
    }

    template <bool CheckBounds = false, typename T> constexpr status_code decode_indef_map(T &value, decode_size_bounds bounds = {}) {
        detail::appender<T>                        append;
        std::optional<detail::decoded_map_pair<T>> entry;
        bool                                       key_complete{};
        bool                                       ended{};
        std::uint64_t                              count{};
        return detail::decode_map_elements<true, CheckBounds>(*this, value, append, entry, key_complete, count, ended, bounds.min_size,
                                                              bounds.max_size);
    }

    constexpr size_type require_bytes(std::uint64_t length) {
        if constexpr (std::numeric_limits<size_type>::max() < std::numeric_limits<std::uint64_t>::max()) {
            if (length > static_cast<std::uint64_t>(std::numeric_limits<size_type>::max())) {
                throw detail::decode_status_exception{status_code::size_limit_exceeded};
            }
        }
        const auto needed = static_cast<size_type>(length);
        if (needed == 0) {
            return 0;
        }
        if constexpr (IsContiguous<InputBuffer> || std::ranges::sized_range<const InputBuffer>) {
            if (reader_.empty(data_, needed - 1)) {
                throw parse_incomplete_exception("Unexpected end of input");
            }
        }
        return needed;
    }

#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    constexpr uint64_t read_unsigned(byte additionalInfo) {
        const auto info = std::to_integer<std::uint8_t>(additionalInfo);
        if (!detail::is_valid_cbor_argument_info(info)) {
            throw detail::decode_status_exception{status_code::invalid_additional_info};
        }

        const auto payload_size = detail::cbor_argument_payload_size(info);
        if constexpr (IsContiguous<InputBuffer> || std::ranges::sized_range<const InputBuffer>) {
            if (payload_size > 0U && reader_.empty(data_, payload_size - 1U)) {
                throw parse_incomplete_exception("Unexpected end of input");
            }
        }

        if constexpr (IsContiguous<InputBuffer>) {
            if (payload_size == 0U) {
                return info;
            }
            const auto   *payload = std::ranges::data(data_) + reader_.position_;
            std::uint64_t value{};
            if (info < 26U) {
                if (info == 24U) {
                    value = detail::load_cbor_big_endian<std::uint8_t>(payload);
                } else {
                    value = detail::load_cbor_big_endian<std::uint16_t>(payload);
                }
            } else {
                if (info == 26U) {
                    value = detail::load_cbor_big_endian<std::uint32_t>(payload);
                } else {
                    value = detail::load_cbor_big_endian<std::uint64_t>(payload);
                }
            }
            reader_.position_ += payload_size;
            return value;
        }

        if constexpr (detail::HasBulkUnsignedRead<decltype(reader_.position_)>) {
            if (payload_size == 0U)
                return info;
            return reader_.read_unsigned(data_, payload_size);
        }

        std::uint64_t value{};
        auto          status = status_code::success;
        const auto    ok     = detail::read_cbor_argument(info, value, status, [this](std::uint8_t &byte_value) {
            if constexpr (!IsContiguous<InputBuffer> && !std::ranges::sized_range<const InputBuffer>) {
                if (reader_.empty(data_)) {
                    throw parse_incomplete_exception("Unexpected end of input");
                }
            }
            byte_value = static_cast<std::uint8_t>(reader_.read(data_));
            return true;
        });
        if (!ok) {
            throw detail::decode_status_exception{status};
        }
        return value;
    }

    constexpr uint8_t read_uint8() {
        if (reader_.empty(data_)) {
            throw parse_incomplete_exception("Unexpected end of input");
        }
        return static_cast<uint8_t>(reader_.read(data_));
    }

    // Keep fixed-width floating-point payload reads in the scalar loop, as with
    // integer arguments; an outlined read would add a call for every element.
    template <typename UInt>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    constexpr UInt read_fixed_uint() {
        constexpr auto byte_count = sizeof(UInt);
        if constexpr (IsContiguous<InputBuffer> || std::ranges::sized_range<const InputBuffer>) {
            if (reader_.empty(data_, byte_count - 1U)) {
                throw parse_incomplete_exception("Unexpected end of input");
            }
        }

        if constexpr (detail::HasBulkUnsignedRead<decltype(reader_.position_)>)
            return static_cast<UInt>(reader_.read_unsigned(data_, byte_count));

        UInt value{};
        for (std::size_t index = 0; index < byte_count; ++index) {
            if constexpr (!IsContiguous<InputBuffer> && !std::ranges::sized_range<const InputBuffer>) {
                if (reader_.empty(data_)) {
                    throw parse_incomplete_exception("Unexpected end of input");
                }
            }
            value = static_cast<UInt>((value << 8U) | static_cast<UInt>(reader_.read(data_)));
        }
        return value;
    }

    constexpr uint16_t read_uint16() { return read_fixed_uint<uint16_t>(); }

    constexpr uint32_t read_uint32() { return read_fixed_uint<uint32_t>(); }

    constexpr uint64_t read_uint64() { return read_fixed_uint<uint64_t>(); }

    constexpr simple read_simple() {
        if (reader_.empty(data_)) {
            throw parse_incomplete_exception("Unexpected end of input");
        }
        return simple{static_cast<simple::value_type>(reader_.read(data_))};
    }

    // CBOR Float16 decoding function
    constexpr float16_t read_float16() { return float16_t{read_uint16()}; }

    constexpr float read_float() {
        uint32_t bits = read_uint32();
        return std::bit_cast<float>(bits);
    }

    constexpr double read_double() {
        uint64_t bits = read_uint64();
        return std::bit_cast<double>(bits);
    }

#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    constexpr auto read_initial_byte() {
        if (reader_.empty(data_)) {
            throw parse_incomplete_exception("Unexpected end of input");
        }

        const auto initialByte    = reader_.read(data_);
        const auto majorType      = static_cast<major_type>(static_cast<byte>(initialByte) >> 5);
        const auto additionalInfo = initialByte & static_cast<byte>(0x1F);

        return std::make_pair(majorType, additionalInfo);
    }

    template <typename Dec> struct status_collector {
        Dec                         &dec_;
        [[maybe_unused]] size_t      index{0};
        [[maybe_unused]] status_code result{status_code::success};

        template <typename U> constexpr bool operator()(U &&arg) /* TODO: missing forward, or just by ref */ {
            if constexpr (std::is_same_v<void, decltype(dec_.decode(arg))>) {
                dec_.decode(arg);
            } else {
                result = dec_.decode(arg);
                index++; // TODO: Will be used later
                return result == status_code::success;
            }
            return false;
        }
    };

    template <typename T> constexpr auto decode_wrapped_group(T &&) {
        using tuple_type      = std::decay_t<T>;
        constexpr auto size_  = std::tuple_size_v<tuple_type>;
        auto           status = status_code::success;
        if constexpr (size_ > 1 && Options::wrap_groups) {
            status = this->decode(as_array{size_});
        }
        return status;
    }

    constexpr status_code decode_wrapped_group_header(major_type major, byte additional_info, std::uint64_t size) {
        if (major != major_type::Array)
            return status_code::no_match_for_array_on_buffer;
        return decode_unsigned(additional_info) == size ? status_code::success : status_code::unexpected_group_size;
    }

    template <typename Tuple> constexpr status_code decode_group_from_header(Tuple &&tuple, major_type major, byte additional_info) {
        constexpr auto size = std::tuple_size_v<std::remove_cvref_t<Tuple>>;
        if constexpr (size == 0U) {
            // An empty group cannot account for an already-consumed item header.
            return status_code::unexpected_group_size;
        } else if constexpr (size > 1U && Options::wrap_groups) {
            const auto status = decode_wrapped_group_header(major, additional_info, size);
            if (status != status_code::success)
                return status;
            return std::apply([this](auto &&...args) { return this->applier(args...); }, tuple);
        } else {
            // Single-field and unwrapped groups pass the header to their first
            // field, a codec that starts on the first byte gets it stepped back.
            const auto status = decode_after_header(std::get<0>(tuple), major, additional_info);
            if (status != status_code::success) {
                return status;
            }
            return std::apply([this](auto &&...args) { return this->applier(args...); }, detail::tuple_tail(tuple));
        }
    }

    template <typename... Args> constexpr status_code applier(Args &&...args) {
        status_collector<self_t> collect_status{*this};
        [[maybe_unused]] auto    success = (collect_status(std::forward<Args>(args)) && ...);
        return collect_status.result;
    }

    template <typename... T> constexpr expected_type decode_with_consumed_bytes(T &&...args) {
        const auto start        = tell();
        const auto start_offset = current_offset();

        status_collector<self_t> collect_status{*this};
        const auto               success = (collect_status(std::forward<T>(args)) && ...);
        if (!success) {
            return unexpected<decltype(collect_status.result)>(collect_status.result);
        }

        // A variadic call can consume a prefix, several items, or no bytes.
        // Return that range directly without asserting a complete-item shape.
        const auto cursor = tell();
        const auto size   = current_offset() - start_offset;
        using byte_range  = typename encoded_byte_view::range_type;
        return expected_type{encoded_byte_view{byte_range{start, cursor, size}}};
    }

    constexpr auto tell() const noexcept {
        if constexpr (IsContiguous<InputBuffer>) {
            return /* Iterator */ std::ranges::begin(data_) + static_cast<std::ptrdiff_t>(reader_.position_);
        } else {
            return /* Iterator */ reader_.position_; // TODO: actual Iterator
        }
    }

    // Internal reference, must be public, variadic friends only in c++26
    const InputBuffer &data_;
    reader_type        reader_;

  private:
    // Decoders without a tag observer need no replay state or storage.
    struct no_tag_observer {};
    [[no_unique_address]] std::conditional_t<(detail::HasDecodedCborTagObserver<Decoders<self_t>> || ...), std::optional<size_type>,
                                             no_tag_observer> reread_tag_end_{};

    // Lives while a tag number that was read and observed is read once more
    // from its first byte. The observers hear of that tag once
    struct [[nodiscard]] tag_observed_once {
        std::optional<size_type> &slot;
        std::optional<size_type>  previous;
        constexpr ~tag_observed_once() { slot = previous; }
    };

    // For the resumable decoder, which peeks at the tag of a variant to pick
    // the alternative and then reads the item from its first byte, again after
    // every wait. tag_end is where the peeked tag number ends, or nothing when
    // there was no tag to peek at
    friend struct detail::observed_tag_access;
    constexpr auto observe_tag_once(std::optional<size_type> tag_end) noexcept {
        if constexpr (detail::HasDecodedCborTagObserver<self_t>) {
            const auto previous = reread_tag_end_;
            if (tag_end) {
                reread_tag_end_ = tag_end;
            }
            return tag_observed_once{reread_tag_end_, previous};
        } else {
            static_cast<void>(tag_end);
            return no_tag_observer{};
        }
    }

    // One item as it is on the wire, for walk_item and validate_item. A codec
    // that only has decode(T &) says what a value means, the wire stays as it is
    friend struct detail::walk_token_access;
    template <IsVariant Variant> constexpr status_code decode_wire_token(Variant &value, major_type major, byte additionalInfo) {
        std::optional<std::uint64_t> tag;
        return decode_variant<false>(value, major, additionalInfo, tag);
    }

    // A decode(T &) codec the decoder stepped back for and that is still running
    struct first_byte_call {
        const void            *type;
        size_type              offset;
        const first_byte_call *outer;
    };
    const first_byte_call *first_byte_calls_{};

    // The reader stands on the value's first byte again. A codec that asks for
    // its own type at the byte it started on, through an optional or a variant
    // say, would be called from here without end
    template <typename T> constexpr status_code decode_from_first_byte(T &value) {
        const first_byte_call call{&detail::decoded_type_token<std::remove_cvref_t<T>>, current_offset(), first_byte_calls_};
        for (const auto *outer = call.outer; outer != nullptr; outer = outer->outer) {
            if (outer->offset == call.offset && outer->type == call.type) {
                return status_code::error;
            }
        }

        struct restore_calls {
            const first_byte_call *&slot;
            const first_byte_call  *previous;
            constexpr ~restore_calls() { slot = previous; }
        } guard{first_byte_calls_, std::exchange(first_byte_calls_, &call)};

        return this->decode(value);
    }

    // 24 to 27 say the tag number takes 1, 2, 4 or 8 more bytes
    [[nodiscard]] static constexpr size_type tag_number_bytes(byte additionalInfo) noexcept {
        const auto info = static_cast<unsigned>(additionalInfo);
        return info < 24U ? size_type{0} : size_type{1} << (info - 24U);
    }

    // Where the reader stood when a variant was entered, and whether one of
    // its alternatives has given up since
    struct variant_start {
        size_type offset;
        bool      has_tag;
        bool      gave_up;
    };

    // Whether a variant has to know where its alternatives start. Only a codec
    // that has decode(T &) alone looks at bytes again, and it can sit anywhere
    // below an alternative: inside an optional, behind another codec. So with
    // codecs installed every variant keeps track, and without any none does
    static constexpr bool variant_alternatives_step_back = detail::codec_payload_mixin_customization<self_t>::has_codecs;

    // Back to where the alternatives of a variant start: after the first byte,
    // or after the tag number once that is read. An alternative that gave up
    // partway left the reader inside its payload
    constexpr void rewind_variant(const variant_start &start, byte additionalInfo, const std::optional<std::uint64_t> &tag) {
        // The tag number may have been read since the variant was entered
        const auto offset = !start.has_tag && tag ? start.offset + tag_number_bytes(additionalInfo) : start.offset;
        if (const auto now = current_offset(); now != offset) {
            reader_.seek(static_cast<std::ptrdiff_t>(offset) - static_cast<std::ptrdiff_t>(now));
        }
    }

    constexpr auto take_bstring_payload(size_type span_length) {
        if constexpr (IsContiguous<InputBuffer>) {
            auto *begin  = std::ranges::data(data_) + reader_.position_;
            auto  result = std::span<const byte>(reinterpret_cast<const byte *>(begin), span_length);
            reader_.position_ += span_length;
            return result;
        } else {
            auto start = reader_.position_;
            if constexpr (std::ranges::sized_range<const InputBuffer>) {
                auto it = start;
                for (size_type i = 0; i < span_length; ++i) {
                    ++it;
                }
                reader_.position_ = it;
                reader_.current_offset_ += span_length;
            } else {
                const auto end = std::ranges::end(data_);
                for (auto remaining = span_length; remaining != 0; --remaining) {
                    if (reader_.position_ == end) {
                        throw parse_incomplete_exception("Unexpected end of input");
                    }
                    ++reader_.position_;
                    ++reader_.current_offset_;
                }
            }
            return bstr_view_t{subrange(start, reader_.position_)};
        }
    }

    constexpr auto take_text_payload(size_type span_length) {
        if constexpr (IsContiguous<InputBuffer>) {
            auto *begin  = std::ranges::data(data_) + reader_.position_;
            auto  result = std::string_view(reinterpret_cast<const char *>(begin), span_length);
            reader_.position_ += span_length;
            return result;
        } else {
            auto start = reader_.position_;
            if constexpr (std::ranges::sized_range<const InputBuffer>) {
                auto it = start;
                for (size_type i = 0; i < span_length; ++i) {
                    ++it;
                }
                reader_.position_ = it;
                reader_.current_offset_ += span_length;
            } else {
                const auto end = std::ranges::end(data_);
                for (auto remaining = span_length; remaining != 0; --remaining) {
                    if (reader_.position_ == end) {
                        throw parse_incomplete_exception("Unexpected end of input");
                    }
                    ++reader_.position_;
                    ++reader_.current_offset_;
                }
            }
            return tstr_view_t{subrange(start, reader_.position_)};
        }
    }

    template <typename T> constexpr bool string_target_aliases_input(const T &target) const {
        if constexpr (detail::input_output_alias_check_option_v<Options>) {
            if constexpr (std::same_as<std::remove_cvref_t<T>, std::remove_cvref_t<InputBuffer>>) {
                if (std::addressof(target) == std::addressof(data_)) {
                    return true;
                }
            }

            if constexpr (std::ranges::contiguous_range<const T> && std::ranges::sized_range<const T> &&
                          std::ranges::contiguous_range<const InputBuffer> && std::ranges::sized_range<const InputBuffer>) {
                if (std::ranges::empty(target) || std::ranges::empty(data_) || std::is_constant_evaluated()) {
                    return false;
                }

                const auto *target_data = std::ranges::data(target);
                const auto *input_data  = std::ranges::data(data_);
                const auto *target_end  = target_data + std::ranges::size(target);
                const auto *input_end   = input_data + std::ranges::size(data_);

                const auto before = std::less<const void *>{};
                return before(input_data, target_end) && before(target_data, input_end);
            }
        } else {
            static_cast<void>(target);
        }

        return false;
    }

    [[nodiscard]] constexpr size_type current_offset() const noexcept {
        if constexpr (IsContiguous<InputBuffer>) {
            return reader_.position_;
        } else {
            return reader_.current_offset_;
        }
    }

    // A mixin that only observes tags can still use the shared tag path.
    // Preserve header dispatch when a codec handles the optional or its child.
    template <typename T> static consteval bool variant_codec_applies() {
        using customization = detail::codec_payload_mixin_customization<self_t>;
        using detail::payload_decode_context;
        return customization::template starts_on_first_byte<T>() ||
               (customization::template codec_overload_selected<T, payload_decode_context::header, Decoders<self_t>>() || ...) ||
               (customization::template codec_overload_selected<T, payload_decode_context::tag, Decoders<self_t>>() || ...);
    }

    // The tag belongs to the whole variant, including alternatives inside an
    // optional. Keep the same argument when trying the next alternative.
    template <bool FirstByteCodecs, typename T>
    constexpr status_code decode_variant_alternative(T &value, major_type major, byte info, std::optional<std::uint64_t> &tag,
                                                     status_code &hard_error) {
        if constexpr (IsVariant<T>) {
            return decode_variant<FirstByteCodecs>(value, major, info, tag);
        } else if constexpr (IsTag<T>) {
            if (!tag) {
                std::uint64_t number{};
                hard_error = decode_tag_argument(info, number);
                if (hard_error != status_code::success)
                    return hard_error;
                tag = number;
            }

            if constexpr (FirstByteCodecs)
                return decode_after_tag(value, *tag, info);
            else
                return decode(value, *tag);
        } else if constexpr (!FirstByteCodecs) {
            return decode(value, major, info);
        } else {
            if constexpr (IsOptional<T> && detail::matches_major_dispatch<T>(major_type::Tag)) {
                if (major == major_type::Tag) {
                    if constexpr (detail::is_optional_v<T> && !variant_codec_applies<T>() &&
                                  !variant_codec_applies<typename T::value_type>()) {
                        auto       child  = detail::make_decode_value_for_optional<typename T::value_type>(value);
                        const auto status = decode_variant_alternative<FirstByteCodecs>(child, major, info, tag, hard_error);
                        if (status == status_code::success)
                            value = std::move(child);
                        return status;
                    } else if (tag) {
                        // A codec can own the optional or its child. Give it
                        // the original header position and observe this tag only once.
                        [[maybe_unused]] const auto observed = observe_tag_once(current_offset());
                        reader_.seek(-static_cast<std::ptrdiff_t>(tag_number_bytes(info)));
                        return decode_after_header(value, major, info);
                    }
                }
            }

            return decode_after_header(value, major, info);
        }
    }

    // Keep std::variant on the original pack-based fast path; generic trait-backed variant dispatch is slower here.
    // FirstByteCodecs is off for walk_item and validate_item, see decode_wire_token
    template <bool FirstByteCodecs = true, typename... T>
    constexpr status_code decode_variant(std::variant<T...> &value, major_type major, byte additionalInfo,
                                         std::optional<std::uint64_t> &tag) {
        using namespace detail;
        static_assert(
            (!IsDynamicBoundedSizeWrapper<T> && ...),
            "dynamic_bounded_size cannot be decoded as a variant alternative because variant decoding creates a new unconfigured value");
        static_assert((IsCborMajor<T> && ...),
                      "All types must be CBOR major types, most likely you have a struct or class without a \"cbor_tag\" in the variant.");

        // TODO: Remove this requirement
        static_assert((std::is_default_constructible_v<T> && ...), "All types must be default constructible. Because in order to "
                                                                   "decode into the type, it must be default constructed first.");

        // Check ambiguous types in the variant.
        using Variant = std::variant<T...>;
        require_unambiguous_variant_dispatch<Variant>();
        // TODO: Revisit variant validity as a separate check from dispatch ambiguity.
        // Do not restore this as an unmatched-only guard; it misses invalid nested containers
        // and can drift from IsCborMajor/decoder overload truth.
        // static_assert(matching_major_types[MajorIndex::Unmatched] == 0, "Unmatched major types in variant");

        bool        saw_incomplete = false;
        status_code hard_error     = status_code::success;

        // Where the alternatives start, for when one gives up partway. A
        // variant inside a variant gets here with the tag number already read
        constexpr bool steps_back = FirstByteCodecs && variant_alternatives_step_back;
        variant_start  start{steps_back ? current_offset() : size_type{0}, steps_back && tag.has_value(), false};

        auto try_decode = [this, major, additionalInfo, &start, &value, &tag, &saw_incomplete,
                           &hard_error]<bool CatchAllPass, typename U>() -> bool {
            using raw_type = std::remove_cvref_t<U>;
            if (hard_error != status_code::success) {
                return false;
            }
            if (!matches_major_dispatch<raw_type>(major)) {
                return false;
            }

            if (major == major_type::Simple && !detail::matches_simple_dispatch<CatchAllPass, raw_type>(additionalInfo)) {
                return false;
            }

            // Every alternative reads the same bytes
            if constexpr (steps_back) {
                if (start.gave_up) {
                    rewind_variant(start, additionalInfo, tag);
                }
            } else {
                static_cast<void>(start);
            }

            raw_type   decoded_value;
            const auto result =
                this->template decode_variant_alternative<FirstByteCodecs>(decoded_value, major, additionalInfo, tag, hard_error);
            if (result == status_code::success) {
                value = std::move(decoded_value);
                return true;
            }
            if constexpr (steps_back) {
                start.gave_up = true;
            }
            if (result == status_code::incomplete) {
                saw_incomplete = true;
                return false;
            } else if (!detail::is_retriable_variant_mismatch(result)) {
                hard_error = result;
                return false;
            } else {
                return false;
            }
        };

        bool found = false;
        if (major == major_type::Simple) {
            found = (try_decode.template operator()<false, T>() || ...);
            if (!found) {
                found = (try_decode.template operator()<true, T>() || ...);
            }
        } else {
            found = (try_decode.template operator()<false, T>() || ...);
        }
        if (!found) {
            if (hard_error != status_code::success) {
                return hard_error;
            }
            if (saw_incomplete) {
                return status_code::incomplete;
            }
            return status_code::no_match_in_variant_on_buffer;
        }
        return status_code::success;
    }

    template <bool FirstByteCodecs = true, IsVariant Variant>
    constexpr status_code decode_variant(Variant &value, major_type major, byte additionalInfo, std::optional<std::uint64_t> &tag) {
        using namespace detail;
        using variant_type = std::remove_cvref_t<Variant>;

        static_assert(
            detail::with_variant_alternatives<variant_type>([]<typename... Alternatives>() { return (IsCborMajor<Alternatives> && ...); }),
            "All variant alternatives must be CBOR major types, most likely you have a struct or class without a \"cbor_tag\" in the "
            "variant.");

        // TODO: Remove this requirement
        static_assert(
            detail::with_variant_alternatives<variant_type>(
                []<typename... Alternatives>() { return (std::is_default_constructible_v<Alternatives> && ...); }),
            "All variant alternatives must be default constructible. Because in order to decode into the type, each alternative must be "
            "default constructed first.");

        // Check ambiguous types in the variant.
        require_unambiguous_variant_dispatch<variant_type>();
        // TODO: Revisit variant validity as a separate check from dispatch ambiguity.
        // Do not restore this as an unmatched-only guard; it misses invalid nested containers
        // and can drift from IsCborMajor/decoder overload truth.
        // static_assert(matching_major_types[MajorIndex::Unmatched] == 0, "Unmatched major types in variant");

        bool        saw_incomplete = false;
        status_code hard_error     = status_code::success;

        // Where the alternatives start, see the std::variant overload
        constexpr bool steps_back = FirstByteCodecs && variant_alternatives_step_back;
        variant_start  start{steps_back ? current_offset() : size_type{0}, steps_back && tag.has_value(), false};

        auto try_decode = [this, major, additionalInfo, &start, &value, &tag, &saw_incomplete,
                           &hard_error]<bool CatchAllPass, std::size_t I>() -> bool {
            using raw_type = detail::variant_alternative_t<I, variant_type>;
            if (hard_error != status_code::success) {
                return false;
            }
            if (!matches_major_dispatch<raw_type>(major)) {
                return false;
            }

            if (major == major_type::Simple && !detail::matches_simple_dispatch<CatchAllPass, raw_type>(additionalInfo)) {
                return false;
            }

            // Every alternative reads the same bytes
            if constexpr (steps_back) {
                if (start.gave_up) {
                    rewind_variant(start, additionalInfo, tag);
                }
            } else {
                static_cast<void>(start);
            }

            raw_type   decoded_value;
            const auto result =
                this->template decode_variant_alternative<FirstByteCodecs>(decoded_value, major, additionalInfo, tag, hard_error);
            if (result == status_code::success) {
                detail::variant_assign<I>(value, std::move(decoded_value));
                return true;
            }
            if constexpr (steps_back) {
                start.gave_up = true;
            }
            if (result == status_code::incomplete) {
                saw_incomplete = true;
                return false;
            } else if (!detail::is_retriable_variant_mismatch(result)) {
                hard_error = result;
                return false;
            } else {
                return false;
            }
        };

        auto try_decode_alternatives = [&]<bool CatchAllPass, std::size_t... Is>(std::index_sequence<Is...>) {
            return (try_decode.template operator()<CatchAllPass, Is>() || ...);
        };

        bool found = false;
        if (major == major_type::Simple) {
            found = try_decode_alternatives.template operator()<false>(std::make_index_sequence<detail::variant_size_v<variant_type>>{});
            if (!found) {
                found = try_decode_alternatives.template operator()<true>(std::make_index_sequence<detail::variant_size_v<variant_type>>{});
            }
        } else {
            found = try_decode_alternatives.template operator()<false>(std::make_index_sequence<detail::variant_size_v<variant_type>>{});
        }
        if (!found) {
            if (hard_error != status_code::success) {
                return hard_error;
            }
            if (saw_incomplete) {
                return status_code::incomplete;
            }
            return status_code::no_match_in_variant_on_buffer;
        }
        return status_code::success;
    }

    template <typename RawView, typename Iterator>
    constexpr void assign_encoded_view(RawView &value, Iterator start, Iterator cursor, size_type size) const {
        using raw_view_type       = std::remove_cvref_t<RawView>;
        using raw_range_type      = typename raw_view_type::range_type;
        using raw_byte_view_type  = typename raw_view_type::byte_view_type;
        using raw_range_size_type = std::ranges::range_size_t<raw_range_type>;

        if constexpr (std::constructible_from<raw_range_type, Iterator, Iterator, raw_range_size_type>) {
            value = RawView{raw_byte_view_type{raw_range_type{start, cursor, static_cast<raw_range_size_type>(size)}}};
        } else if constexpr (IsContiguous<InputBuffer> && std::constructible_from<raw_range_type, std::span<const std::byte>>) {
            const auto *begin = std::ranges::data(data_) + reader_.position_;
            value             = RawView{raw_byte_view_type{
                raw_range_type{std::span<const std::byte>{reinterpret_cast<const std::byte *>(begin), static_cast<std::size_t>(size)}}}};
        } else {
            static_assert(always_false<raw_range_type>::value,
                          "Decode contiguous encoded views only from contiguous buffers; use encoded_*_view_for<Buffer> or the decoder "
                          "encoded_*_view aliases for non-contiguous buffers.");
        }
    }
};

// Public construction supports composition of codec mixins.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename T> struct cbor_indefinite_decoder {
    using byte = std::byte;

    template <typename U>
    constexpr status_code decode_indefinite_with_major(as_indefinite<U> value, major_type major, byte additionalInfo) {
        auto &dec = detail::underlying<T>(this);
        if constexpr (IsBinaryString<U> && !IsBinaryHeader<U> && !IsConstView<U>) {
            if (major != major_type::ByteString || additionalInfo != static_cast<byte>(31)) {
                return status_code::no_match_for_bstr_on_buffer;
            }
            if constexpr (IsFixedArray<U>) {
                return status_code::unexpected_group_size;
            } else {
                return dec.decode_indef_bstr(value.value_);
            }
        } else if constexpr (IsTextString<U> && !IsTextHeader<U> && !IsConstView<U>) {
            if (major != major_type::TextString || additionalInfo != static_cast<byte>(31)) {
                return status_code::no_match_for_tstr_on_buffer;
            }
            if constexpr (IsFixedArray<U>) {
                return status_code::unexpected_group_size;
            } else {
                return dec.decode_indef_tstr(value.value_);
            }
        } else if constexpr (IsMap<U> && !IsMapHeader<U>) {
            if (major != major_type::Map || additionalInfo != static_cast<byte>(31)) {
                return status_code::no_match_for_map_on_buffer;
            }
            return dec.decode_indef_map(value.value_);
        } else if constexpr (IsArray<U> && !IsArrayHeader<U>) {
            if (major != major_type::Array || additionalInfo != static_cast<byte>(31)) {
                return status_code::no_match_for_array_on_buffer;
            }
            if constexpr (IsFixedArray<U>) {
                return status_code::unexpected_group_size;
            } else {
                return dec.decode_indef_array(value.value_);
            }
        } else {
            return status_code::unsupported_operation;
        }
    }

    template <typename U> constexpr status_code decode(as_indefinite<U> value) {
        auto &dec = detail::underlying<T>(this);
        if (dec.reader_.empty(dec.data_)) {
            return status_code::incomplete;
        }

        const auto [major, additionalInfo] = dec.read_initial_byte();
        return decode_indefinite_with_major(value, major, additionalInfo);
    }

    template <typename U> constexpr status_code decode(as_indefinite<U> value, major_type major, byte additionalInfo) {
        return decode_indefinite_with_major(value, major, additionalInfo);
    }
};

// Public construction supports composition of codec mixins.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename T> struct cbor_header_decoder {
    constexpr auto get_and_validate_header(major_type expectedMajorType) {
        auto [initialByte, additionalInfo] = detail::underlying<T>(this).read_initial_byte();
        if (initialByte != expectedMajorType) {
            throw detail::decode_status_exception{detail::major_type_mismatch_status(expectedMajorType)};
        }
        return additionalInfo;
    }

    constexpr auto validate_size(major_type expectedMajor, std::uint64_t expectedSize) {
        auto additionalInfo = get_and_validate_header(expectedMajor);
        if (additionalInfo == std::byte{31}) {
            return status_code::unexpected_group_size;
        }
        auto size = detail::underlying<T>(this).decode_unsigned(additionalInfo);
        return (size == expectedSize) ? status_code::success : status_code::unexpected_group_size;
    }

    constexpr status_code                           decode(as_array value) { return validate_size(major_type::Array, value.size_); }
    template <typename... Ts> constexpr status_code decode(wrap_as_array<Ts...> value) {
        static_assert(detail::wrap_as_array_has_destinations<Ts...>,
                      "decoding wrap_as_array requires lvalues or bounds adapters that borrow lvalues");

        auto result = validate_size(major_type::Array, value.size_);
        if (result != status_code::success) {
            return result;
        }
        return std::apply([this](auto &&...args) { return detail::underlying<T>(this).applier(std::forward<decltype(args)>(args)...); },
                          value.values_);
    }
    constexpr status_code decode(as_map value) { return validate_size(major_type::Map, value.size_); }
};

template <CborInputBuffer InputBuffer> inline auto make_decoder(InputBuffer &buffer) {
    return decoder<InputBuffer, default_options, cbor_header_decoder, cbor_indefinite_decoder>(buffer);
}

template <template <typename> typename... Extensions, CborInputBuffer InputBuffer>
    requires(sizeof...(Extensions) > 0)
inline auto make_decoder(InputBuffer &buffer) {
    return decoder<InputBuffer, default_options, cbor_header_decoder, cbor_indefinite_decoder, Extensions...>(buffer);
}

template <IsOptions DecoderOptions, template <typename> typename... Extensions, CborInputBuffer InputBuffer>
inline auto make_decoder_with_options(InputBuffer &buffer) {
    return decoder<InputBuffer, DecoderOptions, cbor_header_decoder, cbor_indefinite_decoder, Extensions...>(buffer);
}

} // namespace cbor::tags
