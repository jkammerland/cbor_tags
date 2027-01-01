#pragma once

#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"

#include <concepts>
#include <cstddef>
#include <new>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace cbor::tags {

/** Encode one value into fresh owned storage. Only a successful call publishes bytes. */
template <template <typename> typename... Codecs, typename T, IsOptions Options = default_options>
[[nodiscard]] expected<std::vector<std::byte>, status_code> encode_to_bytes(T &&value, const Options & = {}) noexcept {
    try {
        std::vector<std::byte> bytes;
        auto                   enc    = make_encoder_with_options<Options, Codecs...>(bytes);
        auto                   result = enc(std::forward<T>(value));
        if (!result.has_value()) {
            return unexpected<status_code>{result.error()};
        }

        return bytes;
    } catch (const std::bad_alloc &) { return unexpected<status_code>{status_code::out_of_memory}; } catch (...) {
        return unexpected<status_code>{status_code::error};
    }
}

/** Successful typed decode and the length of the consumed prefix, in bytes. */
template <typename T> struct decoded_prefix {
    T           value;
    std::size_t bytes_consumed;
};

namespace detail {

template <typename T>
concept FreshDecodeValue = std::same_as<T, std::remove_cvref_t<T>> && std::default_initializable<T> && std::move_constructible<T>;

template <bool Exact, FreshDecodeValue T, IsOptions Options, template <typename> typename... Codecs, CborInputBuffer Input>
expected<std::conditional_t<Exact, T, decoded_prefix<T>>, decode_error> decode_message(Input &input) noexcept {
    // Construction can fail before reading, and moving the result can fail after reading.
    std::size_t offset{};
    try {
        using value_type = std::conditional_t<Exact, T, decoded_prefix<T>>;
        expected<value_type, decode_error> output;

        auto dec    = tags::make_decoder_with_options<Options, Codecs...>(input);
        auto result = [&] {
            if constexpr (Exact) {
                return dec(*output);
            } else {
                return dec(output->value);
            }
        }();

        offset = dec.byte_offset();
        if (!result.has_value()) {
            return unexpected<decode_error>{decode_error{.code = result.error(), .byte_offset = offset}};
        }

        // Check the cursor directly. The suffix can contain arbitrary bytes.
        if constexpr (Exact) {
            if (dec.tell() != std::ranges::end(std::as_const(input))) {
                return unexpected<decode_error>{decode_error{.code = status_code::trailing_input, .byte_offset = offset}};
            }
        } else {
            output->bytes_consumed = offset;
        }
        return output;
    } catch (const std::bad_alloc &) {
        return unexpected<decode_error>{decode_error{.code = status_code::out_of_memory, .byte_offset = offset}};
    } catch (const std::length_error &) {
        return unexpected<decode_error>{decode_error{.code = status_code::out_of_memory, .byte_offset = offset}};
    } catch (...) { return unexpected<decode_error>{decode_error{.code = status_code::error, .byte_offset = offset}}; }
}

} // namespace detail

/** Decode a fresh value and require full input consumption. Keep input alive for any borrowed fields. */
template <detail::FreshDecodeValue T, template <typename> typename... Codecs, CborInputBuffer Input, IsOptions Options = default_options>
[[nodiscard]] expected<T, decode_error> decode_exact(Input &input, const Options & = {}) noexcept {
    return detail::decode_message<true, T, Options, Codecs...>(input);
}

/** Decode a fresh value and report the consumed prefix. Keep input alive for any borrowed fields. */
template <detail::FreshDecodeValue T, template <typename> typename... Codecs, CborInputBuffer Input, IsOptions Options = default_options>
[[nodiscard]] expected<decoded_prefix<T>, decode_error> decode_prefix(Input &input, const Options & = {}) noexcept {
    return detail::decode_message<false, T, Options, Codecs...>(input);
}

} // namespace cbor::tags
