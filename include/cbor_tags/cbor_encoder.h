#pragma once

#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_detail.h"
#include "cbor_tags/cbor_integer.h"
#include "cbor_tags/cbor_range_encoder.h"
#include "cbor_tags/cbor_reflection.h"
#include "cbor_tags/cbor_simple.h"
#include "cbor_tags/detail/cbor_argument.h"
#include "cbor_tags/detail/cbor_encode_elements.h"
#include "cbor_tags/detail/cbor_encode_error.h"
#include "cbor_tags/detail/cbor_item_shape.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <ranges>
#include <type_traits>
#include <utility>
#include <variant>

namespace cbor::tags {

// Public constructors let the encoder compose these mixins.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename T> struct cbor_header_encoder;

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename T> struct cbor_indefinite_encoder;

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename T> struct cbor_optional_encoder;

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename T> struct cbor_variant_encoder;

namespace detail {

// An append-only output can accept writes without exposing its contents.
template <typename Buffer> struct encoder_range_types {
    using iterator_type = void;
    using subrange      = void;
};

template <typename Buffer>
    requires requires { typename std::ranges::subrange<std::ranges::iterator_t<const Buffer>>; }
struct encoder_range_types<Buffer> {
    using iterator_type = std::ranges::iterator_t<const Buffer>;
    using subrange      = std::ranges::subrange<iterator_type>;
};

struct message_encoder_access;

} // namespace detail

/**
 * Writes CBOR values to a caller-owned buffer. Keep the buffer alive for the lifetime of the encoder.
 * Fixed buffers start at offset zero. Growable buffers retain their contents and receive new bytes at the end.
 * Synchronize concurrent access to the encoder and its output.
 *
 * Use `operator()` to encode values. Codec implementations can call `encode()` directly and let exceptions
 * propagate to `operator()`.
 */
template <typename OutputBuffer, IsOptions Options, template <typename> typename... Encoders>
    requires CborOutputBuffer<OutputBuffer>
struct encoder : Encoders<encoder<OutputBuffer, Options, Encoders...>>... {
    using self_t = encoder<OutputBuffer, Options, Encoders...>;
    using Encoders<self_t>::encode...;

  private:
    using customization_target = typename detail::customization_target<self_t, Options>::type;

  public:
    using byte_type     = typename OutputBuffer::value_type;
    using size_type     = typename OutputBuffer::size_type;
    using iterator_type = typename detail::encoder_range_types<OutputBuffer>::iterator_type;
    using subrange      = typename detail::encoder_range_types<OutputBuffer>::subrange;
    using expected_type = typename Options::return_type;
    using options       = Options;

    constexpr explicit encoder(OutputBuffer &data) : data_(data) {}

    /**
     * Encodes each argument in order. Returns `expected<void, status_code>` by default. Options can request
     * the number of bytes written on success.
     *
     * Keep source values separate from appendable output and clear of the bytes written to fixed output.
     * Segmented output can borrow payloads. Keep those bytes valid while the segments are in use.
     *
     * Reports `std::bad_alloc` as `status_code::out_of_memory` and other unclassified exceptions as
     * `status_code::error`. Discard the encoder after a failure. The buffer may hold a partially written value.
     */
    template <typename... T> [[nodiscard]] expected_type operator()(T &&...args) noexcept {
        return encode_values<expected_type>(std::forward<T>(args)...);
    }

  private:
    friend struct detail::message_encoder_access;

    // Only the outer call changes its result. Customizations keep the configured
    // encoder type and can grant access to this encoder alone.
    template <typename Result, typename... T> [[nodiscard]] Result encode_values(T &&...args) noexcept {
        try {
            [[maybe_unused]] const auto start_offset = [&] {
                if constexpr (detail::returns_byte_count_v<Result>) {
                    return current_offset();
                } else {
                    return std::size_t{};
                }
            }();

            (encode(std::forward<T>(args)), ...);

            if constexpr (detail::returns_byte_count_v<Result>) {
                return detail::make_byte_count_result<Result>(current_offset() - start_offset);
            } else {
                return Result{};
            }
        } catch (const detail::encode_status_exception &e) { return unexpected<status_code>(e.status); } catch (const std::bad_alloc &) {
            return unexpected<status_code>(status_code::out_of_memory);
        } catch (...) { return unexpected<status_code>(status_code::error); }
    }

  public:
    /** Writes a CBOR argument. Pass the major type in the high three bits of `majorType` with the remaining bits clear. */
#if defined(__GNUC__) || defined(__clang__)
    // Inlining preserves the constant major type inside element loops.
    [[gnu::always_inline]]
#endif
    constexpr void encode_major_and_size(std::uint64_t value, byte_type majorType) {
        detail::append_cbor_major_argument(appender_, data_, value, majorType);
    }

  private:
    friend struct detail::tag_observer_access;

    template <typename Owner = void> constexpr void notify_tag_observers(std::uint64_t tag) {
        auto notify = [tag]<typename Codec>(Codec &codec) {
            if constexpr (detail::HasEncodedCborTagObserver<Codec, Owner>) {
                auto number = tag;
                codec.observe_encoded_cbor_tag(number);
            }
        };
        (notify(static_cast<Encoders<self_t> &>(*this)), ...);
    }

  public:
    // Each observer gets its own cursor so a scan cannot consume another observer's input.
    template <typename Iterator>
        requires CBOR_TAGS_DETAIL_CODEC_CONSTRAINT
    ((detail::HasEncodedCborItemObserver<Encoders<self_t>, Iterator> || ...)) constexpr void observe_encoded_cbor_item(Iterator first,
                                                                                                                       Iterator last) {
        auto notify = [&]<typename Codec>(Codec &codec) {
            if constexpr (detail::HasEncodedCborItemObserver<Codec, Iterator>)
                codec.observe_encoded_cbor_item(Iterator{first}, Iterator{last});
        };
        (notify(static_cast<Encoders<self_t> &>(*this)), ...);
    }

    /** Writes a tag header after notifying any tag observers. The caller supplies the tagged value separately. */
    constexpr void encode_tag_argument(std::uint64_t value) {
        if constexpr ((detail::HasEncodedCborTagObserver<Encoders<self_t>> || ...))
            notify_tag_observers(value);

        encode_major_and_size(value, static_cast<byte_type>(0xC0));
    }

    template <IsUnsigned T> constexpr void encode(T value) { encode_major_and_size(value, static_cast<byte_type>(0x00)); }

    template <IsSigned T> constexpr void encode(T value) {
        if (value >= 0) {
            encode_major_and_size(static_cast<std::uint64_t>(value), static_cast<byte_type>(0x00));
        } else {
            encode_major_and_size(static_cast<std::uint64_t>(-1 - value), static_cast<byte_type>(0x20));
        }
    }

    constexpr void encode(negative value) {
        encode_major_and_size(static_cast<std::uint64_t>(value.value - 1), static_cast<byte_type>(0x20));
    }

    constexpr void encode(integer value) {
        if (value.is_negative) {
            encode(negative{value.value});
        } else {
            encode(value.value);
        }
    }

    template <std::uint64_t N> constexpr void encode(static_tag<N>) { encode_tag_argument(N); }

    template <IsUnsigned T> constexpr void encode(dynamic_tag<T> value) { encode_tag_argument(value.cbor_tag); }

    template <IsString T, std::size_t Min, std::size_t Max> constexpr void encode(const bounded_size<T, Min, Max> &value) {
        encode_bounded_size(value);
    }

    template <IsArray T, std::size_t Min, std::size_t Max> constexpr void encode(const bounded_size<T, Min, Max> &value) {
        encode_bounded_size(value);
    }

    template <IsMap T, std::size_t Min, std::size_t Max> constexpr void encode(const bounded_size<T, Min, Max> &value) {
        encode_bounded_size(value);
    }

    template <IsString T> constexpr void encode(const dynamic_bounded_size<T> &value) {
        encode_bounded_size(value.value(), value.min_size(), value.max_size());
    }

    template <IsArray T> constexpr void encode(const dynamic_bounded_size<T> &value) {
        encode_bounded_size(value.value(), value.min_size(), value.max_size());
    }

    template <IsMap T> constexpr void encode(const dynamic_bounded_size<T> &value) {
        encode_bounded_size(value.value(), value.min_size(), value.max_size());
    }

    template <IsString T> constexpr void encode(const T &value) {
        encode_major_and_size(value.size(), static_cast<byte_type>(get_major_3_bit_tag<T>()));

        if constexpr (IsBinaryString<T> && std::ranges::borrowed_range<std::remove_cvref_t<T>> &&
                      std::ranges::contiguous_range<const std::remove_cvref_t<T>> &&
                      std::ranges::sized_range<const std::remove_cvref_t<T>> && detail::CanBorrowByteRange<self_t, decltype(value)>) {
            appender_.append_borrowed(data_, detail::as_byte_span(value));
        } else {
            detail::append_byte_range(appender_, data_, value);
        }
    }

    template <IsArray T> constexpr void encode(const T &value) {
        encode_major_and_size(value.size(), static_cast<byte_type>(0x80));

        // An installed codec can change how each element is encoded.
        if constexpr (detail::is_owning_float_array<T>::value &&
                      std::same_as<self_t, encoder<OutputBuffer, Options, cbor_header_encoder, cbor_indefinite_encoder,
                                                   cbor_optional_encoder, cbor_variant_encoder>>) {
            if (try_encode_float_array(value)) {
                return;
            }
        }

        auto       current = std::ranges::begin(value);
        const auto last    = std::ranges::end(value);
        detail::encode_array_elements(*this, current, last);
    }

    template <IsMap T> constexpr void encode(const T &value) {
        encode_major_and_size(value.size(), static_cast<byte_type>(0xA0));

        auto       current = std::ranges::begin(value);
        const auto last    = std::ranges::end(value);
        bool       key_complete{};
        detail::encode_map_elements(*this, current, last, key_complete);
    }

    template <typename U> constexpr void encode([[maybe_unused]] const as_named_map<U> &value) {
#if CBOR_TAGS_HAS_NAMED_REFLECTION
        detail::check_named_field_items<self_t, U>();
        detail::encode_named_map(*this, value.value_);
#else
        static_assert(always_false<std::remove_cvref_t<U>>::value,
                      "as_named_map requires named reflection (C++26 std::meta or Boost.PFR field names)");
#endif
    }

    template <IsTaggedTuple T> constexpr void encode(const T &value) {
        encode(std::get<0>(value));
        aggregate_encode(detail::tuple_tail(value));
    }

    template <typename T>
        requires(IsAggregate<T> && !IsClassWithEncodingOverload<customization_target, T> &&
                 !HasIncompatibleEncodingCustomization<customization_target, T>)
    constexpr void encode(const T &value) {
        const auto fields = to_tuple(value);

        if constexpr (IsTag<T>) {
            encode_tag_argument(detail::aggregate_tag<self_t>(value, fields));
        }

        aggregate_encode(detail::aggregate_payload<T>(fields));
    }

    template <IsUntaggedTuple T> constexpr void encode(const T &value) { aggregate_encode(value); }

    template <typename C>
        requires(CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(IsClassWithEncodingOverload<customization_target, C>) &&
                 !HasIncompatibleEncodingCustomization<customization_target, C>)
    constexpr void encode(const C &value) {
        constexpr bool has_transcode      = HasTranscodeMethod<self_t, C>;
        constexpr bool has_encode         = HasEncodeMethod<self_t, C>;
        constexpr bool has_free_encode    = HasEncodeFreeFunction<self_t, C>;
        constexpr bool has_free_transcode = HasTranscodeFreeFunction<self_t, C>;

        static_assert(has_transcode + has_encode + has_free_encode + has_free_transcode == 1,
                      "provide exactly one encode or transcode customization, either a member or a free function");

        detail::check_class_tag_sources<C>();
        if constexpr (IsClassWithTagOverload<C>) {
            auto tag = detail::get_major_6_tag_from_class(value);

            // Preserve codec dispatch for tag wrappers. Other metadata supplies a numeric tag.
            if constexpr (detail::is_customization_tag_wrapper_v<std::remove_cvref_t<decltype(tag)>>) {
                this->encode(std::move(tag));
            } else {
                this->encode_tag_argument(static_cast<std::uint64_t>(std::move(tag)));
            }
        }

        if constexpr (has_transcode) {
            detail::throw_on_encode_error(Access::transcode(*this, value));
        } else if constexpr (has_encode) {
            detail::throw_on_encode_error(Access::encode(*this, value));
        } else if constexpr (has_free_encode) {
            // Call outside the class so the member overloads do not suppress argument-dependent lookup.
            detail::throw_on_encode_error(detail::adl_indirect_encode(*this, value));
        } else if constexpr (has_free_transcode) {
            detail::throw_on_encode_error(transcode(*this, value));
        }
    }

    template <typename C>
        requires(CBOR_TAGS_DETAIL_CODEC_CONSTRAINT(HasIncompatibleEncodingCustomization<customization_target, C>))
    constexpr void encode(const C &) {
        static_assert(always_false<C>::value,
                      "custom encode/transcode must return a result with has_value() convertible to bool and error() convertible to "
                      "cbor::tags::status_code");
    }

    template <IsEnum T> constexpr void encode(T value) { this->encode(static_cast<std::underlying_type_t<T>>(value)); }

    constexpr void encode(float16_t value) {
        appender_.multi_append(data_, static_cast<byte_type>(0xF9), static_cast<byte_type>(value.value >> 8),
                               static_cast<byte_type>(value.value & 0xFF));
    }

    constexpr void encode(float value) {
        const auto bits = std::bit_cast<std::uint32_t>(value);
        appender_.multi_append(data_, static_cast<byte_type>(0xFA), static_cast<byte_type>(bits >> 24), static_cast<byte_type>(bits >> 16),
                               static_cast<byte_type>(bits >> 8), static_cast<byte_type>(bits));
    }

    constexpr void encode(double value) {
        const auto bits = std::bit_cast<std::uint64_t>(value);
        appender_.multi_append(data_, static_cast<byte_type>(0xFB), static_cast<byte_type>(bits >> 56), static_cast<byte_type>(bits >> 48),
                               static_cast<byte_type>(bits >> 40), static_cast<byte_type>(bits >> 32), static_cast<byte_type>(bits >> 24),
                               static_cast<byte_type>(bits >> 16), static_cast<byte_type>(bits >> 8), static_cast<byte_type>(bits));
    }

    constexpr void encode(bool value) { appender_(data_, value ? static_cast<byte_type>(0xF5) : static_cast<byte_type>(0xF4)); }

    constexpr void encode(std::nullptr_t) { appender_(data_, static_cast<byte_type>(0xF6)); }

    constexpr void encode(simple value) { encode_major_and_size(value.value, static_cast<byte_type>(0xE0)); }

    // Codec mixins need access to the output state. C++20 cannot befriend a pack of mixins.
    detail::appender<OutputBuffer> appender_;
    OutputBuffer                  &data_;

  private:
    [[nodiscard]] constexpr auto current_offset() const {
        if constexpr (IsFixedArray<OutputBuffer>) {
            return appender_.head_;
        } else if constexpr (CborSegmentOutputBuffer<OutputBuffer> && detail::HasOutputPositionOffset<OutputBuffer>) {
            return std::as_const(data_).position().offset();
        } else if constexpr (CborSegmentOutputBuffer<OutputBuffer>) {
            if constexpr (detail::OutputByteSegmentRange<OutputBuffer>) {
                // Borrowed segments can represent more bytes than native size_t.
                // Measure their payload extents before narrowing the call's delta.
                std::uintmax_t total{};
                for (auto &&segment : std::as_const(data_)) {
                    const auto size = static_cast<std::uintmax_t>(segment.bytes().size());
                    if (size > (std::numeric_limits<std::uintmax_t>::max)() - total) {
                        throw detail::encode_status_exception{status_code::size_limit_exceeded};
                    }
                    total += size;
                }
                return total;
            } else if constexpr (detail::HasOutputTotalSize<OutputBuffer>) {
                return std::as_const(data_).total_size();
            } else {
                static_assert(always_false<OutputBuffer>::value,
                              "byte-count encoder results require segment output buffers with an integral total_size()");
                return size_type{};
            }
        } else if constexpr (std::ranges::sized_range<const OutputBuffer>) {
            return std::ranges::size(std::as_const(data_));
        } else {
            static_assert(always_false<OutputBuffer>::value,
                          "byte-count encoder results require sized byte output buffers; unsized output is supported with status-only "
                          "results");
            return size_type{};
        }
    }

    template <typename T> constexpr bool try_encode_float_array(const T &value) {
        if constexpr (IsFixedArray<OutputBuffer> || std::same_as<OutputBuffer, std::vector<byte_type>>) {
            using float_type     = typename T::value_type;
            using bits_type      = std::conditional_t<std::same_as<float_type, float>, std::uint32_t, std::uint64_t>;
            constexpr auto width = sizeof(bits_type) + 1;
            const auto     count = value.size();
            if (count == 0) {
                return true;
            }

            const auto position = [&]() {
                if constexpr (IsFixedArray<OutputBuffer>) {
                    return appender_.head_;
                } else {
                    return data_.size();
                }
            }();
            const auto available = [&]() {
                if constexpr (IsFixedArray<OutputBuffer>) {
                    return position <= data_.size() ? data_.size() - position : size_type{};
                } else {
                    return data_.capacity() - position;
                }
            }();
            if (count > available / width) {
                return false;
            }

            const auto bytes = count * width;
            if constexpr (!IsFixedArray<OutputBuffer>) {
                // Restrict resizing to owning sources and the default allocator to avoid
                // overwriting borrowed input or invoking custom allocator hooks.
                data_.resize(position + bytes);
            }

            auto *output = data_.data() + position;
            for (const auto &item : value) {
                const auto bits = std::bit_cast<bits_type>(item);

                // Copy the complete payload so byte packing can become a single wide store.
                const auto encoded = [&]() {
                    if constexpr (std::same_as<float_type, float>) {
                        return std::array<byte_type, sizeof(bits_type)>{static_cast<byte_type>(bits >> 24),
                                                                        static_cast<byte_type>(bits >> 16),
                                                                        static_cast<byte_type>(bits >> 8), static_cast<byte_type>(bits)};
                    } else {
                        return std::array<byte_type, sizeof(bits_type)>{
                            static_cast<byte_type>(bits >> 56), static_cast<byte_type>(bits >> 48), static_cast<byte_type>(bits >> 40),
                            static_cast<byte_type>(bits >> 32), static_cast<byte_type>(bits >> 24), static_cast<byte_type>(bits >> 16),
                            static_cast<byte_type>(bits >> 8),  static_cast<byte_type>(bits)};
                    }
                }();
                *output++ = static_cast<byte_type>(std::same_as<float_type, float> ? 0xFA : 0xFB);
                output    = std::copy(encoded.begin(), encoded.end(), output);
            }

            if constexpr (IsFixedArray<OutputBuffer>) {
                appender_.head_ += bytes;
            }
            return true;
        } else {
            return false;
        }
    }

    template <std::size_t Min, std::size_t Max, typename T> constexpr void encode_bounded_size(const bounded_size<T, Min, Max> &value) {
        encode_bounded_size(value.value(), Min, Max);
    }

    template <typename T> constexpr void encode_bounded_size(const T &wrapped, std::size_t min, std::size_t max) {
        const auto &sized_value = [&]() -> decltype(auto) {
            if constexpr (IsIndefiniteWrapper<std::remove_cvref_t<T>>) {
                return (wrapped.value_);
            } else {
                return (wrapped);
            }
        }();

        static_assert(std::ranges::sized_range<decltype(sized_value)>,
                      "bounded_size<T, Min, Max> requires a sized range; materialize non-sized input before encoding it");

        const auto range_size = std::ranges::size(sized_value);
        if (std::cmp_greater(range_size, std::numeric_limits<std::uint64_t>::max())) {
            throw detail::encode_status_exception{status_code::size_limit_exceeded};
        }
        if (detail::bounded_size_status(static_cast<std::uint64_t>(range_size), min, max) != status_code::success) {
            throw detail::encode_status_exception{status_code::size_limit_exceeded};
        }

        encode(wrapped);
    }

    template <typename Tuple> constexpr void aggregate_encode(Tuple &&tuple) {
        std::apply(
            [this](const auto &...args) {
                constexpr auto size_ = sizeof...(args);
                if constexpr (detail::group_has_array_header(size_)) {
                    this->encode(as_array{size_});
                }

                (this->encode(args), ...);
            },
            std::forward<Tuple>(tuple));
    }
};

/** Encodes an indefinite-length string, array or map through its closing break. */
template <typename T> struct cbor_indefinite_encoder {
    template <typename U> constexpr void encode(as_indefinite<U> value) {
        auto &enc = detail::underlying<T>(this);

        if constexpr (IsBinaryString<U> && !IsBinaryHeader<U>) {
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(get_indefinite_start<as_indefinite_byte_string>()));
            enc.encode(value.value_);
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(0xFF));
        } else if constexpr (IsTextString<U> && !IsTextHeader<U>) {
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(get_indefinite_start<as_indefinite_text_string>()));
            enc.encode(value.value_);
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(0xFF));
        } else if constexpr (IsMap<U> && !IsMapHeader<U>) {
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(get_indefinite_start<as_indefinite_map>()));

            auto       current = std::ranges::begin(value.value_);
            const auto last    = std::ranges::end(value.value_);
            bool       key_complete{};
            detail::encode_map_elements(enc, current, last, key_complete);

            enc.appender_(enc.data_, static_cast<typename T::byte_type>(0xFF));
        } else if constexpr (IsArray<U> && !IsArrayHeader<U>) {
            enc.appender_(enc.data_, static_cast<typename T::byte_type>(get_indefinite_start<as_indefinite_array>()));

            for (const auto &item : value.value_) {
                enc.encode(item);
            }

            enc.appender_(enc.data_, static_cast<typename T::byte_type>(0xFF));
        } else {
            throw detail::encode_status_exception{status_code::unsupported_operation};
        }
    }
};

/** Encodes the active alternative without storing its variant index. */
template <typename T> struct cbor_variant_encoder {
    template <IsVariant Variant> constexpr void encode(const Variant &value) {
        detail::variant_visit([this](const auto &v) { detail::underlying<T>(this).encode(v); }, value);
    }
};

/** Encodes the contained value or CBOR null for an empty optional. */
template <typename T> struct cbor_optional_encoder {
    template <typename U> constexpr void encode(const std::optional<U> &value) {
        if (value.has_value()) {
            detail::underlying<T>(this).encode(*value);
        } else {
            detail::underlying<T>(this).appender_(detail::underlying<T>(this).data_, static_cast<typename T::byte_type>(0xF6));
        }
    }
};

/** Writes container headers and the fields of explicit array groups. */
template <typename T> struct cbor_header_encoder : cbor_range_encoder<T> {
    using cbor_range_encoder<T>::encode;

    constexpr void encode(const as_array &value) {
        detail::underlying<T>(this).encode_major_and_size(value.size_, static_cast<typename T::byte_type>(0x80));
    }

    template <typename... Ts> constexpr void encode(const wrap_as_array<Ts...> &value) {
        detail::underlying<T>(this).encode_major_and_size(value.size_, static_cast<typename T::byte_type>(0x80));
        std::apply([this](const auto &...args) { (detail::underlying<T>(this).encode(args), ...); }, value.values_);
    }

    constexpr void encode(const as_map &value) {
        detail::underlying<T>(this).encode_major_and_size(value.size_, static_cast<typename T::byte_type>(0xA0));
    }
};

/** Returns an encoder that borrows the supplied buffer and uses the built-in codecs and default options. */
template <CborOutputBuffer OutputBuffer> inline auto make_encoder(OutputBuffer &buffer) {
    return encoder<OutputBuffer, default_options, cbor_header_encoder, cbor_indefinite_encoder, cbor_optional_encoder,
                   cbor_variant_encoder>(buffer);
}

/** Returns an encoder that borrows the supplied buffer and adds `Extensions` to the built-in codecs. */
template <template <typename> typename... Extensions, CborOutputBuffer OutputBuffer>
    requires(sizeof...(Extensions) > 0)
inline auto make_encoder(OutputBuffer &buffer) {
    return encoder<OutputBuffer, default_options, cbor_header_encoder, cbor_indefinite_encoder, cbor_optional_encoder, cbor_variant_encoder,
                   Extensions...>(buffer);
}

/** Returns an encoder that borrows the supplied buffer and uses `EncoderOptions` with any requested codec extensions. */
template <IsOptions EncoderOptions, template <typename> typename... Extensions, CborOutputBuffer OutputBuffer>
inline auto make_encoder_with_options(OutputBuffer &buffer) {
    return encoder<OutputBuffer, EncoderOptions, cbor_header_encoder, cbor_indefinite_encoder, cbor_optional_encoder, cbor_variant_encoder,
                   Extensions...>(buffer);
}

} // namespace cbor::tags
