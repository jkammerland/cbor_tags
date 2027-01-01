#pragma once

#include "cbor_concepts.h"
#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_detail.h"
#include "cbor_tags/cbor_integer.h"
#include "cbor_tags/cbor_reflection.h"
#include "cbor_tags/cbor_simple.h"
#include "cbor_tags/cbor_sinks.h"
#include "cbor_tags/detail/cbor_attributes.h"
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
#include <exception>
#include <functional>
#include <iterator>
#include <new>

// The generated configuration supplies debug::println.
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

/** A one-shot decode failure and the next unread byte offset when it was reported. */
struct decode_error {
    status_code code;
    std::size_t byte_offset;
};

namespace detail {
struct walk_token_access;
struct observed_tag_access;

// Each type has a distinct address for comparisons without RTTI.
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

    // Only an extent supplied by the range can establish availability up front.
    // Consume unsized non-contiguous input once and report a short payload at the end.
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

        reader.position_ = std::ranges::next(reader.position_, static_cast<std::ptrdiff_t>(needed));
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

/**
 * Reads successive CBOR values from a caller-owned range. Keep it alive and stable while decoding.
 * Keep the backing storage and iterators valid for the lifetime of any borrowed views.
 * Synchronize concurrent access to the decoder.
 *
 * Use `operator()` to read values. Codec implementations can call `decode()` directly and must propagate
 * its status. Reader exceptions propagate to `operator()` for conversion to a status code.
 */
template <typename InputBuffer, IsOptions Options, template <typename> typename... Decoders>
    requires CborInputBuffer<InputBuffer>
struct decoder : public Decoders<decoder<InputBuffer, Options, Decoders...>>... {
  private:
    using signature            = detail::decode_signature<decoder>;
    using customization_target = typename signature::target;
    using decode_result        = typename signature::result;
    using forwarding_result    = typename signature::forwarding_result;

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

    /**
     * Decodes arguments in order, leaving trailing input unread. Use separate storage for mutable destinations.
     * The built-in codecs append to growable sequences. Map decoding uses `insert_or_assign`
     * when available for the entry and `insert` otherwise.
     *
     * By default, returns `expected<void, status_code>`. Options can request the number of bytes consumed
     * or a borrowed view of those bytes on success. Discard the decoder after any failure, including
     * `status_code::incomplete`. The reader may have advanced and destinations may hold a decoded prefix.
     */
    template <typename... T> [[nodiscard]] expected_type operator()(T &&...args) noexcept {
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
                auto                     success = (collect_status(std::forward<T>(args)) && ...);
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

    constexpr decode_result decode(integer &value, major_type major, byte additionalInfo) {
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
    constexpr decode_result decode(T &value, major_type major, byte additionalInfo) {
        return decode_signed_value(value, major, additionalInfo);
    }

    template <IsEnum U> constexpr decode_result decode(U &value, major_type major, std::byte additionalInfo) {
        using underlying_type = std::underlying_type_t<U>;
        underlying_type result;

        // Apply the same codecs to the underlying integer as the encoder does.
        auto status = this->decode_after_header(result, major, additionalInfo);
        if (status != status_code::success)
            return enum_status(status);

        value = static_cast<U>(result);
        return status_code::success;
    }

    template <IsEnum U> constexpr forwarding_result decode(U &value) {
        auto [major, additionalInfo] = read_initial_byte();
        return decode(value, major, additionalInfo);
    }

    template <IsUnsigned T> constexpr decode_result decode(T &value, major_type major, byte additionalInfo) {
        return decode_unsigned_value(value, major, additionalInfo);
    }

    constexpr decode_result decode(negative &value, major_type major, byte additionalInfo) {
        if (major != major_type::NegativeInteger) {
            return status_code::no_match_for_nint_on_buffer;
        }

        const auto decoded = decode_unsigned(additionalInfo);
        value              = negative(decoded + 1);

        return status_code::success;
    }

    template <IsBinaryString T, std::size_t Min, std::size_t Max>
    constexpr decode_result decode(bounded_size<T, Min, Max> &value, major_type major, byte additionalInfo) {
        return decode_bounded_bstr(value.value(), major, additionalInfo, Min, Max);
    }

    template <IsTextString T, std::size_t Min, std::size_t Max>
    constexpr decode_result decode(bounded_size<T, Min, Max> &value, major_type major, byte additionalInfo) {
        return decode_bounded_tstr(value.value(), major, additionalInfo, Min, Max);
    }

    template <IsArray T, std::size_t Min, std::size_t Max>
    constexpr decode_result decode(bounded_size<T, Min, Max> &value, major_type major, byte additionalInfo) {
        return decode_bounded_array(value.value(), major, additionalInfo, Min, Max);
    }

    template <IsMap T, std::size_t Min, std::size_t Max>
    constexpr decode_result decode(bounded_size<T, Min, Max> &value, major_type major, byte additionalInfo) {
        return decode_bounded_map(value.value(), major, additionalInfo, Min, Max);
    }

    template <IsBinaryString T> constexpr decode_result decode(dynamic_bounded_size<T> &value, major_type major, byte additionalInfo) {
        return decode_bounded_bstr(value.value(), major, additionalInfo, value.min_size(), value.max_size());
    }

    template <IsTextString T> constexpr decode_result decode(dynamic_bounded_size<T> &value, major_type major, byte additionalInfo) {
        return decode_bounded_tstr(value.value(), major, additionalInfo, value.min_size(), value.max_size());
    }

    template <IsArray T> constexpr decode_result decode(dynamic_bounded_size<T> &value, major_type major, byte additionalInfo) {
        return decode_bounded_array(value.value(), major, additionalInfo, value.min_size(), value.max_size());
    }

    template <IsMap T> constexpr decode_result decode(dynamic_bounded_size<T> &value, major_type major, byte additionalInfo) {
        return decode_bounded_map(value.value(), major, additionalInfo, value.min_size(), value.max_size());
    }

    template <IsBinaryString T> constexpr decode_result decode(T &t, major_type major, byte additionalInfo) {
        static_assert(!IsView<T> || IsConstView<T>, "if T is a view, it must be const, e.g std::span<const std::byte>");

        if constexpr (IsConstView<T> && (!IsContiguous<InputBuffer> && IsContiguous<T>)) {
            return status_code::contiguous_view_on_non_contiguous_data;
        }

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

        // Only a range-provided extent can justify reservation. An unsized non-contiguous
        // range is consumed once and can leave an appended prefix on incomplete input.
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

        if constexpr (std::is_same_v<T, decltype(bstring)>) {
            t = std::move(bstring);
        } else if constexpr (IsConstView<T> && !IsContiguous<decltype(bstring)>) {
            // A borrowed view must refer to the original input storage.
            return status_code::contiguous_view_on_non_contiguous_data;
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

    template <IsTextString T> constexpr decode_result decode(T &t, major_type major, byte additionalInfo) {
        static_assert(!IsView<T> || IsConstView<T>, "if T is a view, it must be const, e.g tstr_view<std::deque<char>>");

        if constexpr (IsConstView<T> && (!IsContiguous<InputBuffer> && IsContiguous<T>)) {
            return status_code::contiguous_view_on_non_contiguous_data;
        }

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

        // Reserve only after verifying the payload against the input extent, as for byte strings.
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
            } else if constexpr (IsBasicStringView<T> && std::same_as<text_char, char>) {
                // The destination may use different traits from the input string_view.
                t = T{text.data(), text.size()};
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

    template <IsRangeOfCborValues T> constexpr decode_result decode(T &value, major_type major, byte additionalInfo) {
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
            // Zero-width children invalidate the lower bound. Decode them without reserving.
            if constexpr (std::ranges::sized_range<const InputBuffer> && has_minimum_entry_payload<T>()) {
                // This reservation guard counts at least one byte per element or two per map pair.
                // The element loop still needs to check each item.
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

        // Consume unsized input once, checking availability as each element is decoded.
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

    template <std::uint64_t N> constexpr decode_result decode(static_tag<N>, major_type major, byte additionalInfo) {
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

    template <std::uint64_t N> constexpr decode_result decode(static_tag<N>, std::uint64_t tag) {
        if (tag != N) {
            return status_code::no_match_for_tag;
        }
        return status_code::success;
    }

    template <std::uint64_t N> constexpr forwarding_result decode(static_tag<N> value) {
        auto [major, additionalInfo] = read_initial_byte();
        return decode(value, major, additionalInfo);
    }

    template <IsUnsigned T> constexpr decode_result decode(dynamic_tag<T> &value, major_type major, byte additionalInfo) {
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

    template <IsUnsigned T> constexpr forwarding_result decode(dynamic_tag<T> &value) {
        auto [major, additionalInfo] = read_initial_byte();
        return decode(value, major, additionalInfo);
    }

    template <IsTaggedTuple T> constexpr decode_result decode(T &t, major_type major, byte additionalInfo) {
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

        return decode_group_fields(detail::tuple_tail(t));
    }

    template <IsTaggedTuple T> constexpr decode_result decode(T &t, std::uint64_t tag) {
        if (tag != std::get<0>(t)) {
            return status_code::no_match_for_tag;
        }

        return decode_group_fields(detail::tuple_tail(t));
    }

    template <typename T>
        requires(IsAggregate<T> && !IsClassWithDecodingOverload<customization_target, T> &&
                 !HasIncompatibleDecodingCustomization<customization_target, T>)
    constexpr decode_result decode(T &value) {
        auto &&tuple = to_tuple(value);

        if constexpr (IsTag<T>) {
            decltype(auto) tag    = detail::aggregate_tag<self_t>(value, tuple);
            const auto     status = [&] {
                if constexpr (!detail::aggregate_has_tag_field<T> && detail::CanDecodeRvalue<self_t, decltype(tag)>)
                    return decode(std::move(tag));
                else
                    return decode(tag);
            }();
            if (status != status_code::success)
                return status;
        }

        return decode_group_fields(detail::aggregate_payload<T>(tuple));
    }

    template <typename T>
        requires(IsAggregate<T> && !IsClassWithDecodingOverload<customization_target, T> &&
                 !HasIncompatibleDecodingCustomization<customization_target, T>)
    constexpr decode_result decode(T &value, major_type major, byte additionalInfo) {
        detail::check_class_tag_sources<T>();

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
        requires(IsAggregate<T> && !IsClassWithDecodingOverload<customization_target, T> &&
                 !HasIncompatibleDecodingCustomization<customization_target, T>)
    constexpr decode_result decode(T &value, std::uint64_t tag) {
        auto &&tuple = to_tuple(value);
        return this->decode_tagged_aggregate(value, tag, tuple);
    }

    template <typename T>
        requires(detail::class_tag_source_count<T> != 0 &&
                 CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(IsClassWithDecodingOverload<customization_target, T>) &&
                 !HasIncompatibleDecodingCustomization<customization_target, T>)
    constexpr decode_result decode(T &value, std::uint64_t tag) {
        const auto class_tag = static_cast<std::uint64_t>(detail::get_major_6_tag_from_class(value));
        if (class_tag != tag) {
            return status_code::no_match_for_tag;
        }

        return this->decode_without_tag(value);
    }

    template <typename T> constexpr status_code decode_tagged_aggregate(T &value, const std::uint64_t tag, auto &&tuple) {
        static_assert(IsTag<T>, "Only tagged objects end up here. Otherwise they should have called the array overload because of tuple "
                                "cast. Are you calling this directly? Please don't.");

        if (tag != static_cast<std::uint64_t>(detail::aggregate_tag<self_t>(value, tuple))) {
            return status_code::no_match_for_tag;
        }

        return decode_group_fields(detail::aggregate_payload<T>(tuple));
    }

    template <IsUntaggedTuple T> constexpr decode_result decode(T &value) { return decode_group_fields(value); }

    template <IsUntaggedTuple T> constexpr decode_result decode(T &value, major_type major, byte additionalInfo) {
        return decode_group_from_header(value, major, additionalInfo);
    }

    constexpr decode_result decode(bool &value, major_type major, byte additionalInfo) {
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

    constexpr decode_result decode(std::nullptr_t &value, major_type major, byte additionalInfo) {
        if (major != major_type::Simple) {
            return status_code::no_match_for_simple_on_buffer;
        } else if (additionalInfo != static_cast<byte>(22)) {
            return status_code::no_match_for_tag_simple_on_buffer;
        }

        value = nullptr;
        return status_code::success;
    }

    constexpr decode_result decode(float16_t &value, major_type major, byte additionalInfo) {
        return decode_float_value(value, major, additionalInfo);
    }

    constexpr decode_result decode(float &value, major_type major, byte additionalInfo) {
        return decode_float_value(value, major, additionalInfo);
    }

    constexpr decode_result decode(double &value, major_type major, byte additionalInfo) {
        return decode_float_value(value, major, additionalInfo);
    }

    constexpr decode_result decode(std::string &value, major_type major, byte additionalInfo) {
        if (major != major_type::TextString) {
            return status_code::no_match_for_tstr_on_buffer;
        }
        if (additionalInfo == static_cast<byte>(31)) {
            return decode_indef_tstr(value);
        }

        return decode_definite_tstr(value, decode_unsigned(additionalInfo));
    }

    constexpr status_code decode_definite_tstr(std::string &value, std::uint64_t text_size) {
        // An unsized non-contiguous range can only establish availability during the append loop.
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
    constexpr decode_result decode(std::basic_string_view<std::byte, Traits> &value, major_type major, byte additionalInfo) {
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

    constexpr decode_result decode(std::string_view &value, major_type major, byte additionalInfo) {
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

    template <typename T> constexpr decode_result decode(std::optional<T> &value, major_type major, byte additionalInfo) {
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

    template <typename U> constexpr decode_result decode([[maybe_unused]] as_named_map<U> value) {
#if CBOR_TAGS_HAS_NAMED_REFLECTION
        detail::check_named_field_items<self_t, U>();
        return detail::decode_named_map(*this, value.value_);
#else
        static_assert(always_false<std::remove_cvref_t<U>>::value,
                      "as_named_map requires named reflection (C++26 std::meta or Boost.PFR field names)");
        return status_code::error;
#endif
    }

    template <IsVariant Variant> constexpr decode_result decode(Variant &value, major_type major, byte additionalInfo) {
        std::optional<std::uint64_t> tag;
        return decode_variant(value, major, additionalInfo, tag);
    }

    template <typename Header>
        requires(IsTextHeader<Header> || IsBinaryHeader<Header> || IsArrayHeader<Header> || IsMapHeader<Header>)
    constexpr status_code decode_size_header(Header &value, byte additionalInfo) {
        require_argument(try_read_size_header(value, additionalInfo));
        return status_code::success;
    }

    constexpr decode_result decode(as_text_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::TextString) {
            return status_code::no_match_for_tstr_on_buffer;
        }
        return decode_size_header(value, additionalInfo);
    }

    constexpr status_code decode_definite_tstr(as_text_any &value, std::uint64_t text_size) {
        value = {.size = text_size, .indefinite = false};
        return status_code::success;
    }

    constexpr decode_result decode(as_bstr_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::ByteString) {
            return status_code::no_match_for_bstr_on_buffer;
        }
        return decode_size_header(value, additionalInfo);
    }

    constexpr status_code decode_definite_bstr(as_bstr_any &value, std::uint64_t bstring_size) {
        value = {.size = bstring_size, .indefinite = false};
        return status_code::success;
    }

    constexpr decode_result decode(as_array_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::Array) {
            return status_code::no_match_for_array_on_buffer;
        }
        return decode_size_header(value, additionalInfo);
    }

    constexpr decode_result decode(as_map_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::Map) {
            return status_code::no_match_for_map_on_buffer;
        }
        return decode_size_header(value, additionalInfo);
    }

    constexpr decode_result decode(as_tag_any &value, major_type major, byte additionalInfo) {
        if (major != major_type::Tag) {
            return status_code::no_match_for_tag_on_buffer;
        }
        return decode_tag_argument(additionalInfo, value.tag);
    }

    constexpr decode_result decode(as_tag_any &value, std::uint64_t tag) {
        value.tag = tag;
        return status_code::success;
    }

    constexpr decode_result decode(indefinite_break &, major_type major, byte additionalInfo) {
        if (major != major_type::Simple) {
            return status_code::no_match_for_simple_on_buffer;
        }
        return additionalInfo == static_cast<byte>(31) ? status_code::success : status_code::no_match_for_tag_simple_on_buffer;
    }

    /** Borrows the bytes of one encoded item, including its header. Returns `major_mismatch` if the requested major type differs. */
    template <typename RawView>
        requires IsEncodedItemView<RawView>
    constexpr status_code decode_encoded_view(RawView &value, std::optional<major_type> expected_major, status_code major_mismatch) {
        // A raw scan owns the complete item even when replaying a tag.
        // Settle its index before publishing any borrowed bytes.
        if constexpr (has_deferred_tag) {
            const auto status = finish_decoded_tag();
            if (status != status_code::success)
                return status;
        }

        if (reader_.empty(data_)) {
            return status_code::incomplete;
        }

        const auto                                             start = tell();
        detail::raw_encoded_item_bounds<iterator_t, size_type> bounds{};
        const auto status = detail::read_raw_encoded_item_bounds<InputBuffer, size_type>(data_, start, expected_major, major_mismatch,
                                                                                         bounds, raw_view_tag_observer());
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
    constexpr decode_result decode(RawView &value) {
        if constexpr (IsEncodedArrayView<RawView>) {
            return decode_encoded_view(value, major_type::Array, status_code::no_match_for_array_on_buffer);
        } else if constexpr (IsEncodedMapView<RawView>) {
            return decode_encoded_view(value, major_type::Map, status_code::no_match_for_map_on_buffer);
        } else {
            // Any major type is allowed here, so the mismatch status is unused.
            return decode_encoded_view(value, std::nullopt, status_code::error);
        }
    }

    template <typename RawView>
        requires IsEncodedItemView<RawView>
    constexpr decode_result decode(RawView &value, major_type major, byte) {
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

    constexpr decode_result decode(simple &value, major_type major, byte additionalInfo) {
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

    template <typename F> constexpr decode_result decode(bstr_sink<F> &sink, major_type major, byte additionalInfo) {
        return decode_string_sink<major_type::ByteString>(sink, major, additionalInfo);
    }

    template <typename T>
        requires(IsAnyBoundedSizeWrapper<T> && detail::IsSink<typename T::value_type>)
    constexpr decode_result decode(T &, major_type, byte) {
        static_assert(always_false<T>::value, "sinks take no size bounds, return a status_code from the callback instead");
        return status_code::error;
    }

    template <typename F> constexpr decode_result decode(tstr_sink<F> &sink, major_type major, byte additionalInfo) {
        return decode_string_sink<major_type::TextString>(sink, major, additionalInfo);
    }

    template <typename T, typename F> constexpr decode_result decode(array_sink<T, F> &sink, major_type major, byte additionalInfo) {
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
    constexpr decode_result decode(map_sink<K, V, F> &sink, major_type major, byte additionalInfo) {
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

                // An indefinite map can end only between complete pairs.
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
        requires(CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(IsClassWithDecodingOverload<self_t, C>) &&
                 !HasIncompatibleDecodingCustomization<self_t, C>)
    constexpr status_code decode_class_impl(C &value) {
        constexpr bool has_transcode      = HasTranscodeMethod<self_t, C>;
        constexpr bool has_decode         = HasDecodeMethod<self_t, C>;
        constexpr bool has_free_decode    = HasDecodeFreeFunction<self_t, C>;
        constexpr bool has_free_transcode = HasTranscodeFreeFunction<self_t, C>;

        static_assert(has_transcode + has_decode + has_free_decode + has_free_transcode == 1,
                      "provide exactly one decode or transcode customization, either a member or a free function");

        detail::check_class_tag_sources<C>();

        // Variant dispatch sets DecodeTag to false after matching the tag.
        if constexpr (DecodeTag && IsClassWithTagOverload<C>) {
            auto        tag = detail::get_major_6_tag_from_class(value);
            status_code tag_status;

            // Numeric metadata must validate both the tag major type and its value.
            if constexpr (detail::is_customization_tag_wrapper_v<std::remove_cvref_t<decltype(tag)>>) {
                if constexpr (detail::CanDecodeRvalue<self_t, decltype(tag)>) {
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
            // Call outside the class so the member overloads do not suppress argument-dependent lookup.
            auto result = detail::adl_indirect_decode(*this, std::forward<C>(value));
            return result.has_value() ? status_code::success : result.error();
        } else {
            static_assert(has_free_transcode);
            auto result = transcode(*this, std::forward<C>(value));
            return result.has_value() ? status_code::success : result.error();
        }
    }

    template <typename C>
        requires(CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(IsClassWithDecodingOverload<customization_target, C>) &&
                 !HasIncompatibleDecodingCustomization<customization_target, C>)
    constexpr decode_result decode(C &value) {
        return decode_class_impl<C, true>(value);
    }

    template <typename C>
        requires(CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(IsClassWithDecodingOverload<self_t, C>) &&
                 !HasIncompatibleDecodingCustomization<self_t, C>)
    constexpr status_code decode_without_tag(C &value) {
        return decode_class_impl<C, false>(value);
    }

    template <typename C>
        requires(CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(IsClassWithDecodingOverload<customization_target, C>) &&
                 !HasIncompatibleDecodingCustomization<customization_target, C>)
    constexpr decode_result decode(C &value, major_type, byte) {
        reader_.seek(-1);
        return this->decode(value);
    }

    template <typename C>
        requires(CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(HasIncompatibleDecodingCustomization<customization_target, C>))
    constexpr decode_result decode(C &) {
        static_assert(always_false<C>::value,
                      "custom decode/transcode must return a result with has_value() convertible to bool and error() convertible to "
                      "cbor::tags::status_code");
        return status_code::error;
    }

    template <typename C>
        requires(CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(HasIncompatibleDecodingCustomization<customization_target, C>))
    constexpr decode_result decode(C &, major_type, byte) {
        static_assert(always_false<C>::value,
                      "custom decode/transcode must return a result with has_value() convertible to bool and error() convertible to "
                      "cbor::tags::status_code");
        return status_code::error;
    }

    template <typename C>
        requires(CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(HasIncompatibleDecodingCustomization<customization_target, C>))
    constexpr decode_result decode(C &, std::uint64_t) {
        static_assert(always_false<C>::value,
                      "custom decode/transcode must return a result with has_value() convertible to bool and error() convertible to "
                      "cbor::tags::status_code");
        return status_code::error;
    }

    template <typename T> constexpr typename signature::const_header_result decode(T &value) {
        if (reader_.empty(data_)) {
            return status_code::incomplete;
        }

        const auto [majorType, additionalInfo] = read_initial_byte();
        return decode(value, majorType, additionalInfo);
    }

    /**
     * Dispatches from immediately after the initial byte. Pass its major type and additional information unchanged.
     * If the codec reads its own initial byte, the decoder backs up one byte. Returns the codec status.
     */
    template <typename T> constexpr status_code decode_after_header(T &value, major_type major, byte additionalInfo) {
        using customization = detail::codec_payload_mixin_customization<self_t>;
        if constexpr (customization::template wants_first_byte<std::remove_cvref_t<T>, detail::payload_decode_context::header>()) {
            reader_.seek(-1);
            return this->decode_from_first_byte(value);
        } else {
            return this->decode(value, major, additionalInfo);
        }
    }

    /**
     * Dispatches from immediately after a tag number. Pass the original additional information to preserve the tag width.
     * A codec that reads its own tag gets the entire header without a second observer notification. Returns the codec status.
     */
    template <typename T> constexpr status_code decode_after_tag(T &value, std::uint64_t tag, byte additionalInfo) {
        using customization = detail::codec_payload_mixin_customization<self_t>;
        if constexpr (customization::template wants_first_byte<std::remove_cvref_t<T>, detail::payload_decode_context::tag>()) {
            const auto tag_bytes = static_cast<std::ptrdiff_t>(tag_number_bytes(additionalInfo));

            // Suppress only this repeated read. Nested tags are independent.
            [[maybe_unused]] const auto observed = observe_tag_once(current_offset());
            reader_.seek(-1 - tag_bytes);
            return this->decode_from_first_byte(value);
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

    /** Decodes an unsigned argument. Throws on invalid additional information or incomplete input. */
#if defined(__GNUC__) || defined(__clang__)
    // Inlining avoids a separate call for every integer in a container.
    [[gnu::always_inline]]
#endif
    constexpr uint64_t decode_unsigned(byte additionalInfo) {
        return read_unsigned(additionalInfo);
    }

    /** Reads a tag number after its initial byte. Returns the observer status or success. Throws on an invalid argument. */
    constexpr status_code decode_tag_argument(byte additionalInfo, std::uint64_t &tag) {
        return read_tag_argument<true>(additionalInfo, tag);
    }

    constexpr int64_t decode_integer(byte additionalInfo) {
        uint64_t value = decode_unsigned(additionalInfo);
        return -1 - static_cast<int64_t>(value);
    }

    /** Reads a definite byte string after its initial byte and returns a view into the input. */
    constexpr auto decode_bstring(byte additionalInfo) { return decode_bstring_payload(decode_unsigned(additionalInfo)); }

    /** Borrows `length` bytes at the current position and advances past them. Throws on incomplete input. */
    constexpr auto decode_bstring_payload(std::uint64_t length) { return take_bstring_payload(require_bytes(length)); }

    /** Reads a definite text string after its initial byte and returns a view into the input. */
    constexpr auto decode_text(byte additionalInfo) { return decode_text_payload(decode_unsigned(additionalInfo)); }

    /** Borrows `length` bytes of text at the current position and advances past them. Throws on incomplete input. */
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

        // Only definite chunks of the same major type may appear before the break.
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

    /** Delivers a string payload to a sink and stops on its first error. Callback views are valid only during the call. */
    template <typename Sink> constexpr status_code decode_sink_payload(Sink &sink, std::uint64_t length) {
        const auto payload_size = require_bytes(length);
        if (payload_size == 0) {
            return status_code::success;
        }

        if constexpr (IsContiguous<InputBuffer>) {
            return sink.deliver(take_bstring_payload(payload_size));
        } else {
            // Reuse a bounded scratch buffer across callbacks for non-contiguous input.
            std::array<byte, 256> piece{};
            for (auto remaining = payload_size; remaining != 0;) {
                // A short range may use an 8-bit extent. Keep the full scratch capacity.
                using count_type = std::common_type_t<size_type, std::size_t>;
                const auto count = static_cast<std::size_t>(std::min<count_type>(remaining, piece.size()));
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

    /**
     * Converts a payload length to `size_type` and throws if it does not fit. For contiguous or sized input,
     * also throws on a short payload. For unsized non-contiguous input, check for the end as each byte is read.
     */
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
        std::uint64_t value{};
        require_argument(try_read_unsigned(additionalInfo, value));
        return value;
    }

  private:
    template <typename, typename, template <typename> typename...> friend class detail::resumable_decode_context;

    // Bulk iterators require a checked extent. Other unsized input consumes
    // the available prefix byte by byte, preserving the one-shot failure offset.
    static constexpr bool has_range_extent       = IsContiguous<InputBuffer> || std::ranges::sized_range<const InputBuffer>;
    static constexpr bool can_read_bulk_unsigned = detail::HasBulkUnsignedRead<decltype(reader_type::position_)> &&
                                                   (has_range_extent || detail::HasRemainingInputSize<InputBuffer, iterator_t>);
    static constexpr bool precheck_scalar_extent = has_range_extent || detail::HasRemainingInputSize<InputBuffer, iterator_t>;

    // An unsized adapter can report an exact remaining extent without a
    // prewalk. If it is short, consume that prefix once before reporting failure.
    constexpr void consume_short_unsized_scalar() {
        if constexpr (!has_range_extent) {
            while (!reader_.empty(data_))
                static_cast<void>(reader_.read(data_));
        }
    }

    // Direct readers throw on malformed or incomplete arguments. Structural
    // retries use the same parser and suspend on an incomplete status.
    constexpr void require_argument(status_code status) {
        if (status == status_code::incomplete) {
            consume_short_unsized_scalar();
            throw parse_incomplete_exception("Unexpected end of input");
        }
        if (status != status_code::success)
            throw detail::decode_status_exception{status};
    }

    template <typename Header> constexpr status_code try_read_size_header(Header &header, byte info) {
        if (info == byte{31}) {
            header = {.indefinite = true};
            return status_code::success;
        }

        std::uint64_t size{};
        const auto    status = try_read_unsigned(info, size);
        if (status == status_code::success)
            header = {.size = size};
        return status;
    }

    // The ordinary calls throw for an argument that is cut off.
    template <bool Arriving>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    constexpr status_code read_argument(byte info, std::uint64_t &argument) {
        if constexpr (Arriving)
            return try_read_unsigned(info, argument);
        else {
            argument = decode_unsigned(info);
            return status_code::success;
        }
    }

#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    constexpr status_code try_read_unsigned(byte additionalInfo, std::uint64_t &value) {
        const auto info = std::to_integer<std::uint8_t>(additionalInfo);
        if (info < 24U) {
            value = info;
            return status_code::success;
        }
        if (!detail::is_valid_cbor_argument_info(info))
            return status_code::invalid_additional_info;

        const auto payload_size = detail::cbor_argument_payload_size(info);
        if constexpr (precheck_scalar_extent) {
            if (reader_.empty(data_, payload_size - 1U)) {
                return status_code::incomplete;
            }
        }

        if constexpr (IsContiguous<InputBuffer>) {
            const auto *payload = std::ranges::data(data_) + reader_.position_;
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
        } else if constexpr (can_read_bulk_unsigned) {
            value = reader_.read_unsigned(data_, payload_size);
        } else {
            // Unsized ranges consume a prefix once, without a lookahead walk.
            std::uint64_t argument{};
            for (std::uint8_t i = 0; i < payload_size; ++i) {
                if constexpr (!precheck_scalar_extent) {
                    if (reader_.empty(data_))
                        return status_code::incomplete;
                }
                argument = (argument << 8U) | static_cast<std::uint8_t>(reader_.read(data_));
            }
            value = argument;
        }

        return status_code::success;
    }

  public:
    constexpr uint8_t read_uint8() {
        if (reader_.empty(data_)) {
            throw parse_incomplete_exception("Unexpected end of input");
        }
        return static_cast<uint8_t>(reader_.read(data_));
    }

    // Inlining avoids a separate call for every floating-point element.
    template <typename UInt>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    constexpr UInt read_fixed_uint() {
        constexpr auto byte_count = sizeof(UInt);
        if constexpr (precheck_scalar_extent) {
            if (reader_.empty(data_, byte_count - 1U)) {
                consume_short_unsized_scalar();
                throw parse_incomplete_exception("Unexpected end of input");
            }
        }

        if constexpr (can_read_bulk_unsigned)
            return static_cast<UInt>(reader_.read_unsigned(data_, byte_count));

        UInt value{};
        for (std::size_t index = 0; index < byte_count; ++index) {
            if constexpr (!precheck_scalar_extent) {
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

    constexpr float16_t read_float16() { return float16_t{read_uint16()}; }

    constexpr float read_float() {
        uint32_t bits = read_uint32();
        return std::bit_cast<float>(bits);
    }

    constexpr double read_double() {
        uint64_t bits = read_uint64();
        return std::bit_cast<double>(bits);
    }

    /** Consumes the initial byte and returns its major type and additional information. Throws on empty input. */
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    constexpr auto read_initial_byte() {
        // Reading the payload commits the previous header. A codec stepping
        // back across the header can still claim its typed registration.
        if constexpr (has_deferred_tag) {
            if (!reread_tag_end_ || current_offset() >= *reread_tag_end_) {
                const auto status = finish_decoded_tag();
                if (status != status_code::success)
                    throw detail::decode_status_exception{status};
            }
        }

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

        // An inner call can read just the header for decode_after_tag().
        // Only the outer call finalizes a header left at the end of an argument.
        bool nested{};

        constexpr explicit status_collector(Dec &dec) : dec_(dec) {
            if constexpr (has_deferred_tag)
                nested = std::exchange(dec_.collecting_, true);
        }

        constexpr ~status_collector() {
            if constexpr (has_deferred_tag)
                dec_.collecting_ = nested;
        }

        template <typename U> constexpr bool operator()(U &&arg) {
            if constexpr (std::is_same_v<void, decltype(dec_.decode(arg))>) {
                dec_.decode(arg);
            } else {
                result = dec_.decode(arg);

                if constexpr (has_deferred_tag) {
                    if (!nested) {
                        const auto status = dec_.finish_decoded_tag();
                        if (status != status_code::success)
                            result = status;
                    }
                }

                index++;
                return result == status_code::success;
            }
            return false;
        }
    };

    template <typename T> constexpr auto decode_wrapped_group(T &&) {
        using tuple_type      = std::decay_t<T>;
        constexpr auto size_  = std::tuple_size_v<tuple_type>;
        auto           status = status_code::success;
        if constexpr (detail::group_has_array_header(size_)) {
            status = this->decode(as_array{size_});
        }
        return status;
    }

    template <bool Arriving = false>
    constexpr status_code decode_wrapped_group_header(major_type major, byte additional_info, std::uint64_t size) {
        if (major != major_type::Array)
            return status_code::no_match_for_array_on_buffer;
        if (additional_info == byte{31})
            return status_code::unexpected_group_size;

        std::uint64_t encoded_size{};
        const auto    status = read_argument<Arriving>(additional_info, encoded_size);
        if (status != status_code::success)
            return status;
        return encoded_size == size ? status_code::success : status_code::unexpected_group_size;
    }

    template <typename Tuple> constexpr status_code decode_group_from_header(Tuple &&tuple, major_type major, byte additional_info) {
        constexpr auto size = std::tuple_size_v<std::remove_cvref_t<Tuple>>;
        if constexpr (size == 0U) {
            // An empty group cannot account for an already-consumed item header.
            return status_code::unexpected_group_size;
        } else if constexpr (detail::group_has_array_header(size)) {
            const auto status = decode_wrapped_group_header(major, additional_info, size);
            if (status != status_code::success)
                return status;
            return std::apply([this](auto &&...args) { return this->applier(args...); }, tuple);
        } else {
            // The lone field owns the already-read header.
            return decode_after_header(std::get<0>(tuple), major, additional_info);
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
        using byte_range  = typename encoded_byte_view::range_type;
        using count_type  = std::ranges::range_size_t<byte_range>;
        const auto cursor = tell();
        const auto size   = static_cast<count_type>(current_offset() - start_offset);
        return expected_type{encoded_byte_view{byte_range{start, cursor, size}}};
    }

    /** Returns the next unread byte's offset from the input start in constant time, including after failure. */
    [[nodiscard]] constexpr std::size_t byte_offset() const noexcept { return current_offset(); }

    /** Returns an iterator to the next unread byte or the end of the input. */
    constexpr auto tell() const noexcept {
        if constexpr (IsContiguous<InputBuffer>) {
            return std::ranges::begin(data_) + static_cast<std::ptrdiff_t>(reader_.position_);
        } else {
            return reader_.position_;
        }
    }

    // Codec mixins need access to the reader. C++20 cannot befriend a pack of mixins.
    const InputBuffer &data_;
    reader_type        reader_;

  private:
    // Any tag has been consumed. The reader is at the start of the group payload.
    template <typename Tuple> constexpr status_code decode_group_fields(Tuple &&fields) {
        const auto status = decode_wrapped_group(fields);
        if (status != status_code::success)
            return status;

        return std::apply([this](auto &&...args) { return this->applier(std::forward<decltype(args)>(args)...); },
                          std::forward<Tuple>(fields));
    }

    // Decoders without a tag observer need no replay state or storage.
    struct no_tag_observer {};
    struct no_tag_count {};
    struct no_deferred_tag {};

    static constexpr bool has_tag_observer = (detail::HasDecodedCborTagObserver<Decoders<self_t>> || ...);
    static constexpr bool has_deferred_tag = (detail::DefersDecodedTag<Decoders<self_t>> || ...);
    using tag_replay_state                 = std::conditional_t<has_tag_observer, std::optional<size_type>, no_tag_observer>;
    using tag_count_state                  = std::conditional_t<has_tag_observer, std::size_t, no_tag_count>;
    using collection_state                 = std::conditional_t<has_deferred_tag, bool, no_deferred_tag>;

    CBOR_TAGS_DETAIL_NO_UNIQUE_ADDRESS tag_replay_state reread_tag_end_{};
    CBOR_TAGS_DETAIL_NO_UNIQUE_ADDRESS tag_count_state  observed_tags_{};
    CBOR_TAGS_DETAIL_NO_UNIQUE_ADDRESS collection_state collecting_{};

    friend struct detail::tag_observer_access;

    template <bool MayReplay> constexpr status_code read_tag_argument(byte info, std::uint64_t &tag) {
        tag = decode_unsigned(info);
        return observe_tag_argument<MayReplay>(tag);
    }

    template <bool MayReplay> constexpr status_code observe_tag_argument(std::uint64_t tag) {
        if constexpr (has_tag_observer) {
            if (reread_tag_end_ != current_offset())
                return notify_tag_observer<void, MayReplay>(tag);
        }
        return status_code::success;
    }

    template <typename Owner = void, bool MayReplay = false> constexpr status_code notify_tag_observer(std::uint64_t tag) {
        // Count one notification per wire tag, regardless of the number of observers.
        auto status = status_code::success;
        if constexpr ((detail::HasDecodedCborTagObserver<Decoders<self_t>, Owner> || ...)) {
            detail::tag_observer_access::record(*this);
            auto notify = [&]<typename Codec>(Codec &codec) {
                if constexpr (detail::HasDecodedCborTagObserver<Codec, Owner>) {
                    if (status != status_code::success)
                        return;

                    auto number = tag;
                    status      = codec.observe_decoded_cbor_tag(number);

                    // A scan or a wire token cannot hand the header to a typed codec.
                    if constexpr (!MayReplay && detail::DefersDecodedTag<Codec>) {
                        if (status == status_code::success)
                            status = codec.finish_decoded_cbor_tag();
                    }
                }
            };
            (notify(static_cast<Decoders<self_t> &>(*this)), ...);
        }
        return status;
    }

    constexpr status_code finish_decoded_tag() {
        auto status = status_code::success;
        auto finish = [&]<typename Codec>(Codec &codec) {
            if constexpr (detail::DefersDecodedTag<Codec>) {
                if (status == status_code::success)
                    status = codec.finish_decoded_cbor_tag();
            }
        };
        (finish(static_cast<Decoders<self_t> &>(*this)), ...);
        return status;
    }

    constexpr std::size_t tag_observation_count() const noexcept {
        if constexpr (has_tag_observer)
            return observed_tags_;
        else
            return 0;
    }

    // A first-byte codec can borrow an entire item after variant dispatch
    // observed its outer tag. Nested tags still need their own notifications.
    constexpr auto raw_view_tag_observer() {
        if constexpr (has_tag_observer) {
            return [this](std::size_t depth, const detail::cbor_item_header &header) {
                if (depth == 0 && reread_tag_end_ == current_offset() + 1U + detail::cbor_argument_payload_size(header.additional_info)) {
                    return status_code::success;
                }

                return notify_tag_observer(header.argument);
            };
        } else {
            return nullptr;
        }
    }

    // Restore the outer observer state when a codec finishes rereading a tag.
    struct [[nodiscard]] tag_observed_once {
        std::optional<size_type> &slot;
        std::optional<size_type>  previous;

        constexpr ~tag_observed_once() { slot = previous; }
    };

    friend struct detail::observed_tag_access;

    // A resumable decoder can peek at a variant tag and reread it after each wait.
    // When present, tag_end marks the end of the tag already reported to observers.
    constexpr auto observe_tag_once(std::optional<size_type> tag_end) noexcept {
        if constexpr (has_tag_observer) {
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

    // The wire walker also reads unsigned integers, bypassing installed value codecs.
    template <bool Arriving = false, IsUnsigned T>
    constexpr status_code decode_unsigned_value(T &value, major_type major, byte additionalInfo) {
        if (major != major_type::UnsignedInteger) {
            return status_code::no_match_for_uint_on_buffer;
        }

        // Narrowing is allowed by default.
        std::uint64_t decoded{};
        const auto    status = read_argument<Arriving>(additionalInfo, decoded);
        if (status != status_code::success)
            return status;
        if constexpr (detail::strict_integer_decode_option_v<Options>) {
            if (!detail::unsigned_value_fits<T>(decoded)) {
                return status_code::no_match_for_uint_on_buffer;
            }
        }

        value = static_cast<T>(decoded);
        return status_code::success;
    }

    template <bool Arriving = false, IsSigned T>
    constexpr status_code decode_signed_value(T &value, major_type major, byte additionalInfo) {
        if (major != major_type::UnsignedInteger && major != major_type::NegativeInteger)
            return status_code::no_match_for_int_on_buffer;

        std::uint64_t decoded{};
        const auto    status = read_argument<Arriving>(additionalInfo, decoded);
        if (status != status_code::success)
            return status;

        // Strict decoding checks representability before the default narrowing conversion.
        if (major == major_type::UnsignedInteger) {
            if constexpr (detail::strict_integer_decode_option_v<Options>) {
                if (!detail::unsigned_value_fits<T>(decoded)) {
                    return status_code::no_match_for_int_on_buffer;
                }
            }
            value = static_cast<T>(decoded);
        } else {
            if constexpr (detail::strict_integer_decode_option_v<Options>) {
                if (!detail::negative_argument_fits<T>(decoded)) {
                    return status_code::no_match_for_int_on_buffer;
                }
            }
            value = static_cast<T>(T{-1} - static_cast<T>(decoded));
        }

        return status_code::success;
    }

    template <bool Arriving = false, typename T> constexpr status_code decode_float_value(T &value, major_type major, byte additionalInfo) {
        constexpr auto expected_info = byte{sizeof(T) == 2U ? 25 : sizeof(T) == 4U ? 26 : 27};
        if (major != major_type::Simple)
            return status_code::no_match_for_simple_on_buffer;
        if (additionalInfo != expected_info)
            return status_code::no_match_for_tag_simple_on_buffer;

        if constexpr (Arriving) {
            std::uint64_t bits{};
            const auto    status = try_read_unsigned(additionalInfo, bits);
            if (status != status_code::success)
                return status;

            if constexpr (IsFloat16<T>)
                value = float16_t{static_cast<std::uint16_t>(bits)};
            else if constexpr (IsFloat32<T>)
                value = std::bit_cast<float>(static_cast<std::uint32_t>(bits));
            else
                value = std::bit_cast<double>(bits);
        } else if constexpr (IsFloat16<T>)
            value = read_float16();
        else if constexpr (IsFloat32<T>)
            value = read_float();
        else
            value = read_double();

        return status_code::success;
    }

    // Keep enum mismatch diagnostics, but let incomplete and codec failures propagate.
    static constexpr status_code enum_status(status_code status) {
        return status == status_code::no_match_for_int_on_buffer || status == status_code::no_match_for_uint_on_buffer
                   ? status_code::no_match_for_enum_on_buffer
                   : status;
    }

    // A resumable decoder reads its built-in numbers here. The checks are the
    // ones above, but a number that is still arriving returns incomplete.
    template <typename T> constexpr status_code decode_arriving_number(T &value, major_type major, byte additionalInfo) {
        if constexpr (IsEnum<T>) {
            std::underlying_type_t<T> number{};
            const auto                status = decode_arriving_number(number, major, additionalInfo);
            if (status != status_code::success)
                return enum_status(status);

            value = static_cast<T>(number);
            return status_code::success;
        } else if constexpr (IsBool<T>)
            return decode(value, major, additionalInfo);
        else if constexpr (IsFloat16<T> || IsFloat32<T> || IsFloat64<T>)
            return decode_float_value<true>(value, major, additionalInfo);
        else if constexpr (IsSigned<T>)
            return decode_signed_value<true>(value, major, additionalInfo);
        else
            return decode_unsigned_value<true>(value, major, additionalInfo);
    }

    template <typename T> constexpr status_code decode_arriving_number(T &value) {
        if (reader_.empty(data_))
            return status_code::incomplete;

        const auto [major, additionalInfo] = read_initial_byte();
        return decode_arriving_number(value, major, additionalInfo);
    }

    template <typename T> static consteval bool has_minimum_entry_payload() {
        if constexpr (IsMap<T>) {
            return !detail::builtin_decode_consumes_zero_bytes<self_t, typename T::key_type>() &&
                   !detail::builtin_decode_consumes_zero_bytes<self_t, typename T::mapped_type>();
        } else {
            return !detail::builtin_decode_consumes_zero_bytes<self_t, typename T::value_type>();
        }
    }

    friend struct detail::walk_token_access;

    // walk_item and validate_item inspect the original wire type. Skip codecs that read their own initial byte.
    template <IsVariant Variant> constexpr status_code decode_wire_token(Variant &value, major_type major, byte additionalInfo) {
        std::optional<std::uint64_t> tag;
        return decode_variant<false>(value, major, additionalInfo, tag);
    }

    // Track active decode(T &) calls that started by rereading the initial byte.
    struct first_byte_call {
        const void            *type;
        size_type              offset;
        const first_byte_call *outer;
    };

    const first_byte_call *first_byte_calls_{};

    // Requesting the same type at the same offset through an optional or variant
    // would otherwise reenter the codec indefinitely.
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

    // Additional information values 24 through 27 encode tag numbers in 1, 2, 4 or 8 extra bytes.
    [[nodiscard]] static constexpr size_type tag_number_bytes(byte additionalInfo) noexcept {
        const auto info = static_cast<unsigned>(additionalInfo);
        return info < 24U ? size_type{0} : size_type{1} << (info - 24U);
    }

    // Record the position at variant entry and whether a previous alternative failed to match.
    struct variant_start {
        size_type offset;
        bool      has_tag;
        bool      gave_up;
    };

    // A codec nested inside an alternative can reread its initial byte. Track the
    // starting position only when an extension could require that dispatch.
    static constexpr bool variant_alternatives_step_back = detail::codec_payload_mixin_customization<self_t>::has_codecs;

    // A failed alternative may have consumed part of its payload. The next one
    // starts after the initial byte or after the tag number if already read.
    constexpr void rewind_variant(const variant_start &start, byte additionalInfo, const std::optional<std::uint64_t> &tag) {
        // Account for tags read since entering this variant.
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

    // The tag belongs to the whole variant, including alternatives inside an
    // optional. Keep the same argument when trying the next alternative.
    template <bool FirstByteCodecs> constexpr status_code read_variant_tag(byte info, std::optional<std::uint64_t> &tag) {
        if (tag)
            return status_code::success;

        std::uint64_t number{};
        const auto    status = read_tag_argument<FirstByteCodecs>(info, number);
        if (status == status_code::success)
            tag = number;
        return status;
    }

    template <bool FirstByteCodecs, typename T>
    constexpr status_code decode_variant_alternative(T &value, major_type major, byte info, std::optional<std::uint64_t> &tag,
                                                     status_code &hard_error) {
        if constexpr (IsVariant<T>) {
            return decode_variant<FirstByteCodecs>(value, major, info, tag);
        } else if constexpr (IsTag<T>) {
            hard_error = read_variant_tag<FirstByteCodecs>(info, tag);
            if (!tag)
                return hard_error;

            if constexpr (FirstByteCodecs)
                return decode_after_tag(value, *tag, info);
            else
                return decode(value, *tag);
        } else if constexpr (!FirstByteCodecs && IsUnsigned<T>) {
            // Unsigned integers use a templated decode overload that a mixin can outrank.
            return decode_unsigned_value(value, major, info);
        } else if constexpr (!FirstByteCodecs) {
            return decode(value, major, info);
        } else {
            if constexpr (IsOptional<T> && detail::matches_major_dispatch<T>(major_type::Tag)) {
                if (major == major_type::Tag) {
                    using customization = detail::codec_payload_mixin_customization<self_t>;
                    if constexpr (customization::template optional_uses_variant_tag<T>()) {
                        auto       child  = detail::make_decode_value_for_optional<typename T::value_type>(value);
                        const auto status = decode_variant_alternative<FirstByteCodecs>(child, major, info, tag, hard_error);
                        if (status == status_code::success)
                            value = std::move(child);
                        return status;
                    } else {
                        hard_error = read_variant_tag<FirstByteCodecs>(info, tag);
                        if (!tag)
                            return hard_error;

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

    // Keep the std::variant pack expansion and assignment fast path. Trait-backed
    // variants assign by index, but both use the same matching and error policy.
    template <bool FirstByteCodecs = true, typename... T>
    constexpr status_code decode_variant(std::variant<T...> &value, major_type major, byte info, std::optional<std::uint64_t> &tag) {
        return decode_variant_candidates<FirstByteCodecs, std::variant<T...>, T...>(value, major, info, tag);
    }

    template <bool FirstByteCodecs = true, IsVariant Variant>
    constexpr status_code decode_variant(Variant &value, major_type major, byte info, std::optional<std::uint64_t> &tag) {
        return detail::with_variant_alternatives<Variant>(
            [&]<typename... T> { return decode_variant_candidates<FirstByteCodecs, Variant, T...>(value, major, info, tag); });
    }

    template <bool FirstByteCodecs, typename Variant, typename... Alternatives>
    constexpr status_code decode_variant_candidates(Variant &value, major_type major, byte info, std::optional<std::uint64_t> &tag) {
        static_assert(
            (!IsDynamicBoundedSizeWrapper<Alternatives> && ...),
            "dynamic_bounded_size cannot be decoded as a variant alternative because variant decoding creates a new unconfigured value");
        static_assert((IsCborMajor<Alternatives> && ...), "All variant alternatives must be CBOR major types");
        static_assert((std::is_default_constructible_v<Alternatives> && ...),
                      "Variant decoding requires default-constructible alternatives");
        detail::require_unambiguous_variant_dispatch<Variant>();

        // An inner variant may inherit a tag already read by the outer variant.
        // Wire-token validation never invokes first-byte codecs.
        constexpr bool steps_back = FirstByteCodecs && variant_alternatives_step_back;
        variant_start  start{steps_back ? current_offset() : size_type{0}, steps_back && tag.has_value(), false};
        const auto     initial_observations = tag_observation_count();
        bool           saw_incomplete       = false;
        status_code    hard_error           = status_code::success;

        auto try_decode = [&]<bool CatchAllPass, typename T, std::size_t Index = 0>() {
            if (hard_error != status_code::success || !detail::matches_major_dispatch<T>(major))
                return false;

            if (major == major_type::Simple && !detail::matches_simple_dispatch<CatchAllPass, T>(info))
                return false;

            // Every viable candidate must start from the same input position.
            if constexpr (steps_back) {
                if (start.gave_up) {
                    // The variant retains its own tag. A rewind cannot undo
                    // notifications made while decoding a rejected payload.
                    if constexpr (has_tag_observer) {
                        // A first-byte codec can enter a nested variant on
                        // the same tag, whose notification was suppressed.
                        const bool notified = !start.has_tag && tag && reread_tag_end_ != start.offset + tag_number_bytes(info);
                        const auto retained = notified ? 1U : 0U;
                        if (tag_observation_count() - initial_observations > retained) {
                            hard_error = saw_incomplete ? status_code::incomplete : status_code::unsupported_operation;
                            return false;
                        }
                    }
                    rewind_variant(start, info, tag);
                }
            }

            T          decoded;
            const auto result = decode_variant_alternative<FirstByteCodecs>(decoded, major, info, tag, hard_error);
            if (result == status_code::success) {
                if constexpr (detail::is_std_variant<Variant>::value)
                    value = std::move(decoded);
                else
                    detail::variant_assign<Index>(value, std::move(decoded));

                return true;
            }

            if constexpr (steps_back)
                start.gave_up = true;

            if (result == status_code::incomplete)
                saw_incomplete = true;
            else if (!detail::is_retriable_variant_mismatch(result))
                hard_error = result;

            return false;
        };

        auto try_pass = [&]<bool CatchAllPass> {
            if constexpr (detail::is_std_variant<Variant>::value) {
                return (try_decode.template operator()<CatchAllPass, std::remove_cvref_t<Alternatives>>() || ...);
            } else {
                return detail::with_variant_alternative_indices<Variant>(
                    [&]<std::size_t... Indices> { return (try_decode.template operator()<CatchAllPass, Alternatives, Indices>() || ...); });
            }
        };

        // Give exact simple values priority over catch-all alternatives.
        if (try_pass.template operator()<false>() || (major == major_type::Simple && try_pass.template operator()<true>()))
            return status_code::success;

        if (hard_error != status_code::success)
            return hard_error;

        return saw_incomplete ? status_code::incomplete : status_code::no_match_in_variant_on_buffer;
    }

    template <typename RawView, typename Iterator>
    constexpr void assign_encoded_view(RawView &value, const Iterator &start, const Iterator &cursor, size_type size) const {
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

/** Decodes `as_indefinite` only when the input uses the indefinite-length form. */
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

    template <typename U> constexpr typename detail::decode_signature<T>::result decode(as_indefinite<U> value) {
        auto &dec = detail::underlying<T>(this);
        if (dec.reader_.empty(dec.data_)) {
            return status_code::incomplete;
        }

        const auto [major, additionalInfo] = dec.read_initial_byte();
        return decode_indefinite_with_major(value, major, additionalInfo);
    }

    template <typename U>
    constexpr typename detail::decode_signature<T>::result decode(as_indefinite<U> value, major_type major, byte additionalInfo) {
        return decode_indefinite_with_major(value, major, additionalInfo);
    }
};

/** Checks definite array and map counts. For `wrap_as_array`, also decodes the fields in order. */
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

    constexpr typename detail::decode_signature<T>::result decode(as_array value) { return validate_size(major_type::Array, value.size_); }

    template <typename... Ts> constexpr typename detail::decode_signature<T>::result decode(wrap_as_array<Ts...> value) {
        static_assert(detail::wrap_as_array_has_destinations<Ts...>,
                      "decoding wrap_as_array requires lvalues or bounds adapters that borrow lvalues");

        auto result = validate_size(major_type::Array, value.size_);
        if (result != status_code::success) {
            return result;
        }

        return std::apply([this](auto &&...args) { return detail::underlying<T>(this).applier(std::forward<decltype(args)>(args)...); },
                          value.values_);
    }

    constexpr typename detail::decode_signature<T>::result decode(as_map value) { return validate_size(major_type::Map, value.size_); }
};

/** Returns a decoder that borrows the supplied buffer and uses the built-in codecs and default options. */
template <CborInputBuffer InputBuffer> inline auto make_decoder(InputBuffer &buffer) {
    return decoder<InputBuffer, default_options, cbor_header_decoder, cbor_indefinite_decoder>(buffer);
}

/** Returns a decoder that borrows the supplied buffer and adds `Extensions` to the built-in codecs. */
template <template <typename> typename... Extensions, CborInputBuffer InputBuffer>
    requires(sizeof...(Extensions) > 0)
inline auto make_decoder(InputBuffer &buffer) {
    return decoder<InputBuffer, default_options, cbor_header_decoder, cbor_indefinite_decoder, Extensions...>(buffer);
}

/** Returns a decoder that borrows the supplied buffer and uses `DecoderOptions` with any requested codec extensions. */
template <IsOptions DecoderOptions, template <typename> typename... Extensions, CborInputBuffer InputBuffer>
inline auto make_decoder_with_options(InputBuffer &buffer) {
    return decoder<InputBuffer, DecoderOptions, cbor_header_decoder, cbor_indefinite_decoder, Extensions...>(buffer);
}

} // namespace cbor::tags
