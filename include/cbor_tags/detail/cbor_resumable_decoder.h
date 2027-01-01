#pragma once

#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/detail/cbor_attributes.h"
#include "cbor_tags/detail/cbor_extension_decode.h"
#include "cbor_tags/detail/cbor_resumable_concepts.h"
#include "cbor_tags/detail/cbor_resumable_control.h"
#include "cbor_tags/detail/cbor_resumable_leaf.h"
#include "cbor_tags/detail/cbor_resumable_retry.h"
#include "cbor_tags/detail/cbor_resumable_source.h"

#include <algorithm>
#include <limits>
#include <tuple>
#include <utility>

namespace cbor::tags::detail {

// Suppress duplicate notifications when a selected alternative reads a tag seen during lookahead.
struct observed_tag_access {
    template <typename Decoder> static std::size_t offset(const Decoder &decoder) noexcept { return decoder.current_offset(); }

    template <typename Decoder> static auto once(Decoder &decoder, const std::optional<std::size_t> &tag_end) noexcept {
        return decoder.observe_tag_once(tag_end);
    }

    template <typename Decoder> static auto raw_view(Decoder &decoder) { return decoder.raw_view_tag_observer(); }

    // Keep the no-observer path free of replay state.
    template <typename Decoder> static constexpr bool has_observer = Decoder::has_tag_observer;

    template <typename Decoder, bool = has_observer<Decoder>> struct candidate {
        explicit candidate(Decoder &) noexcept {}

        template <typename Action> void run(Action action) const { action(); }
    };

    // A suspended nested variant keeps a guard referring to the decoder's
    // replay marker. Install its candidate's marker only while that branch runs.
    template <typename Decoder> struct candidate<Decoder, true> {
        Decoder                           &decoder;
        decltype(Decoder::reread_tag_end_) saved{decoder.reread_tag_end_};

        template <typename Action> void run(Action action) {
            auto                                     &active = decoder.reread_tag_end_;
            const typename Decoder::tag_observed_once restore{active, std::exchange(active, saved)};
            action();
            saved = active;
        }
    };
};

template <typename T> inline constexpr bool resumable_wrap_array_has_destinations = false;

template <typename... T>
inline constexpr bool resumable_wrap_array_has_destinations<wrap_as_array<T...>> = wrap_as_array_has_destinations<T...>;

template <typename Appender, typename T>
concept HasAppendReservation = requires(Appender &append, T &value, std::uint64_t size) { append.reserve_for_append(value, size); };

template <typename Appender, typename T>
concept HasGeometricAppendReservation =
    requires(Appender &append, T &value, std::uint64_t size) { append.template reserve_for_append<true>(value, size); };

template <typename Tag, typename Codec>
concept TagObserverRetryAllowed = !RetryDecodeObserver<Codec> || resumable_retry_declared<Tag, Codec, false>();

// Preserve the normal entrypoint selected by optional/variant/indefinite dispatch.
// The enclosing ordinary call still owns the complete retry boundary.
template <typename T, payload_decode_context Context> struct resume_context_value {
    T &value;

    template <typename Decoder> expected<void, status_code> decode(Decoder &decoder) {
        // Match decode_after_header's mutable local copies.
        auto [major, info] = decoder.read_initial_byte();
        status_code status;
        if constexpr (Context == payload_decode_context::tag) {
            std::uint64_t tag{};
            status = decoder.decode_tag_argument(info, tag);
            if (status == status_code::success)
                status = decoder.decode(value, tag);
        } else
            status = decoder.decode(value, major, info);
        if (status != status_code::success)
            return unexpected<status_code>{status};
        return {};
    }
};

#if CBOR_TAGS_HAS_NAMED_REFLECTION
// Without an extension field, a key longer than every field name can't match.
template <typename Object> consteval std::size_t named_longest_fixed_key() {
    std::size_t longest = 0;
    for (const auto key : named_fixed_member_keys<Object>())
        longest = std::max(longest, key.size());
    return longest;
}
#endif

template <typename T> struct resume_tag_wrapper {
    T &tag;

    template <typename Decoder> expected<void, status_code> decode(Decoder &decoder) {
        const auto status = [&] {
            if constexpr (CanDecodeRvalue<Decoder, T>)
                return decoder.decode(std::move(tag));
            else
                return decoder.decode(tag);
        }();
        if (status != status_code::success)
            return unexpected<status_code>{status};
        return {};
    }
};

template <typename Source, typename ContextOptions, template <typename> typename... Codecs>
class resumable_decode_context : public resumable_codec_mixin<Codecs<resumable_decode_context<Source, ContextOptions, Codecs...>>>... {
    using Options        = typename context_options<ContextOptions>::type;
    using self_type      = resumable_decode_context;
    using decoder_type   = tags::decoder<Source, Options, cbor_header_decoder, cbor_indefinite_decoder, Codecs...>;
    using mixins         = std::tuple<Codecs<self_type>...>;
    using codec_dispatch = codec_payload_mixin_customization<decoder_type>;
    Source         &source_;
    resume_control &control_;
    decoder_type    decoder_;
    std::size_t     committed_offset_;

    friend struct resumable_context_access;

  public:
    using resumable_codec_mixin<Codecs<self_type>>::resumable_decode...;
    using resumable_codec_mixin<Codecs<self_type>>::resumable_transcode...;

    using source_type                           = Source;
    using options                               = Options;
    static constexpr bool         has_resource  = context_options<ContextOptions>::has_resource;
    static constexpr resume_state waiting_state = resume_state::need_input;

    // Borrowed views point into the source, same aliases as the ordinary decoder
    using bstr_view_t        = typename decoder_type::bstr_view_t;
    using tstr_view_t        = typename decoder_type::tstr_view_t;
    using encoded_item_view  = typename decoder_type::encoded_item_view;
    using encoded_array_view = typename decoder_type::encoded_array_view;
    using encoded_map_view   = typename decoder_type::encoded_map_view;

    resumable_decode_context(Source &source, resume_control &control) : source_(source), control_(control), decoder_(source) {
        decoder_.reader_.position_       = source.committed_position();
        decoder_.reader_.current_offset_ = decoder_.reader_.position_.offset();
        committed_offset_                = decoder_.reader_.current_offset_;
    }

    /** Composes complete items in order. Await the result before continuing the hook. */
    template <typename... T> resumable<status_code> operator()(T &&...value) {
        return arguments(std::tuple<T...>{std::forward<T>(value)...});
    }

    /**
     * Retries an ordinary decode call when more input arrives.
     * Only the cursor rolls back. The destination and external effects must tolerate repeated calls.
     */
    template <typename T> resumable<status_code> retry(T &value) {
        // Replaying a structural decode could append the same elements twice.
        using U = std::remove_cvref_t<T>;
        static_assert(ordinary_route<U, payload_decode_context::direct>() == decode_route::whole,
                      "retry(value) only takes values the decoder reads in one piece, decode strings, containers, "
                      "optionals, variants, tuples and structs with decoder(value)");
        require_retry<T>();
        if constexpr (std::same_as<U, encoded_item_view> || std::same_as<U, encoded_array_view> || std::same_as<U, encoded_map_view>) {
            if constexpr (!codec_dispatch::template selects_codec<U, payload_decode_context::direct>() &&
                          !IsClassWithDecodingOverload<decoder_type, U>)
                return encoded_view(value);
        }

        return attempt(value);
    }

  protected:
    // The validator derives from this, other library code uses resumable_context_access
    Source &source() noexcept { return source_; }

    std::size_t offset() const noexcept { return committed_offset_; }

    auto remaining_input() const { return source_.remaining(source_.committed_position()); }

    decoder_type &decoder() noexcept { return decoder_; }

    auto wait() noexcept { return control_.wait(); }

    // Coroutines that take this context get their frames from here.
    tags::detail::frame_resource *frame_resource() const noexcept
        requires has_resource
    {
        return static_cast<const resource_control &>(control_).resource;
    }

    bool empty() const { return decoder_.reader_.empty(source_); }

    void commit() {
        // The source owns the checkpoint; retain only its scalar progress here.
        source_.commit(decoder_.reader_.position_);
        committed_offset_ = decoder_.reader_.current_offset_;
    }

    void rollback() {
        decoder_.reader_.position_       = source_.committed_position();
        decoder_.reader_.current_offset_ = committed_offset_;
    }

    // True while the next header or its argument is still arriving. A header the
    // caller cannot accept is not worth waiting for. Input of unknown size must
    // not be read ahead, so there only its end is known.
    template <typename Accepts> bool header_split(Accepts accepts) const {
        const auto &reader = decoder_.reader_;
        if constexpr (HasRemainingInputSize<Source, typename Source::position_type>) {
            constexpr auto longest_argument = 8U;
            if (!reader.empty(source_, longest_argument))
                return false;
            if (reader.empty(source_))
                return true;

            const auto initial = cbor_byte_to_u8(*reader.position_);
            const auto info    = static_cast<std::uint8_t>(initial & 0x1FU);
            return reader.empty(source_, cbor_argument_payload_size(info)) &&
                   accepts(static_cast<major_type>(initial >> 5U), static_cast<std::byte>(info));
        } else
            return reader.empty(source_);
    }

    // For library adapters that read one header themselves.
    template <typename T, typename Accepts> resumable<status_code> attempt_header(T &value, Accepts accepts) {
        return retry_incomplete([this, &value, accepts] {
            if (header_split(accepts))
                return finish_attempt(status_code::incomplete);
            return attempt_once(value);
        });
    }

  private:
    template <typename T, payload_decode_context Context> resumable<status_code> retry(resume_context_value<T, Context> &value) {
        require_retry<T, Context>();
        return attempt(value);
    }

    template <typename T> resumable<status_code> retry(resume_tag_wrapper<T> &value) {
        // Use the same argument category as resume_tag_wrapper::decode.
        constexpr auto context = CanDecodeRvalue<decoder_type, T> ? payload_decode_context::temporary : payload_decode_context::direct;
        require_retry<T, context>();

        if constexpr (has_builtin_header<T, context>())
            return attempt_header(value, [](major_type major, std::byte) { return major == major_type::Tag; });
        else
            return attempt(value);
    }

    template <typename T, payload_decode_context Context = payload_decode_context::direct> static consteval void require_retry() {
        static_assert(resumable_decode_retry_allowed<decoder_type, T, Context, Codecs<decoder_type>...>(),
                      "retrying a decode customization requires a resumable hook or resumable_retry_traits decode opt-in");
    }

    // An installed codec decides for itself what an item starts with, and may
    // turn a header down without waiting for its argument. A contiguous view
    // never fits this input, so it fails right away as well.
    template <typename T, payload_decode_context Context = payload_decode_context::direct> static consteval bool has_builtin_header() {
        if constexpr (codec_overrides_leaf<T, Context>() || codec_payload_has_customization<decoder_type, T, Context>() ||
                      codec_payload_has_customization<decoder_type, T, payload_decode_context::header>())
            return false;
        else if constexpr (IsEnum<T>)
            return has_builtin_header<std::underlying_type_t<T>>();
        else if constexpr (IsAnyBoundedSizeWrapper<T>)
            return has_builtin_header<std::remove_cvref_t<decltype(std::declval<T &>().value())>>();
        else
            return !(IsConstView<T> && std::ranges::contiguous_range<T>);
    }

    // Which headers can start a T, by the rules variants use. The fixed group
    // headers are never variant alternatives, so those rules leave them out.
    template <typename T> static constexpr bool accepts_header(major_type major, std::byte info) {
        if constexpr (std::same_as<T, as_array>)
            return major == major_type::Array;
        else if constexpr (std::same_as<T, as_map>)
            return major == major_type::Map;
        else if constexpr (IsAnyBoundedSizeWrapper<T>)
            return accepts_header<std::remove_cvref_t<decltype(std::declval<T &>().value())>>(major, info);
        else if (major == major_type::Simple)
            return matches_simple_dispatch<false, T>(info) || matches_simple_dispatch<true, T>(info);
        else
            return matches_major_dispatch<T>(major);
    }

    // A borrowed string is only read once all of it is there. The ordinary call
    // throws until then, so compare its length with what the source holds.
    // Everything the length itself can decide is left to the ordinary call.
    template <typename T> bool borrowed_payload_split(const T &value) {
        const auto start         = decoder_.reader_;
        const auto [major, info] = decoder_.read_initial_byte();
        std::uint64_t length{};
        bool split = accepts_header<T>(major, info) && decoder_.try_read_unsigned(info, length) == status_code::success && length != 0 &&
                     std::in_range<std::size_t>(length);
        if constexpr (IsBoundedSizeWrapper<T>)
            split = split && length >= T::min_size && length <= T::max_size;
        else if constexpr (IsAnyBoundedSizeWrapper<T>)
            split = split && length >= value.min_size() && length <= value.max_size();

        split            = split && decoder_.reader_.empty(source_, static_cast<std::size_t>(length) - 1U);
        decoder_.reader_ = start;
        return split;
    }

    template <typename T> static consteval bool borrows_string() {
        if constexpr (!HasRemainingInputSize<Source, typename Source::position_type>)
            return false;
        else if constexpr (IsAnyBoundedSizeWrapper<T>)
            return borrows_string<std::remove_cvref_t<decltype(std::declval<T &>().value())>>();
        else
            return IsConstView<T> && IsString<T>;
    }

    // Numbers are the common case and get read once, with a status for a cut
    // off argument. A deferred tag still needs the ordinary call around it.
    template <typename T> static consteval bool reads_arriving_number() {
        if constexpr (!has_builtin_header<T>() || decoder_type::has_deferred_tag)
            return false;
        else if constexpr (IsEnum<T>)
            return resumable_builtin_leaf<std::underlying_type_t<T>>;
        else
            return resumable_builtin_leaf<T> || IsFloat16<T>;
    }

    template <typename T> status_code attempt_once(T &value) {
        using U = std::remove_cvref_t<T>;
        if constexpr (reads_arriving_number<U>())
            return finish_attempt(attempt_decode([&] { return decoder_.decode_arriving_number(value); }));
        else {
            // The ordinary call throws when a header is cut off, so look at what has arrived first.
            if constexpr (has_builtin_header<U>()) {
                if (header_split(accepts_header<U>))
                    return finish_attempt(status_code::incomplete);
                if constexpr (borrows_string<U>()) {
                    if (borrowed_payload_split(value))
                        return finish_attempt(status_code::incomplete);
                }
            }

            const auto result = decoder_(value);
            return finish_attempt(result ? status_code::success : result.error());
        }
    }

    template <typename T> resumable<status_code> attempt(T &value) {
        return retry_incomplete([this, &value] { return attempt_once(value); });
    }

    // A view borrows the entire item. Only advance a private scan cursor
    // while incomplete so neither the source nor the destination sees a prefix.
    template <typename T> resumable<status_code> encoded_view(T &value) {
        return retry_incomplete([this, &value, scan = cbor_item_skipper<>{}, cursor = decoder_.reader_.position_]() mutable {
            return attempt_decode([&] {
                auto      &reader = decoder_.reader_;
                const auto end    = std::ranges::end(std::as_const(source_));
                if constexpr (IsEncodedArrayView<T> || IsEncodedMapView<T>) {
                    // A mismatched major type is final even with a split length.
                    if (cursor.offset() == reader.current_offset_ && cursor != end) {
                        constexpr auto expected = IsEncodedArrayView<T> ? major_type::Array : major_type::Map;
                        if (static_cast<major_type>(cbor_byte_to_u8(*cursor) >> 5U) != expected)
                            return major_type_mismatch_status(expected);
                    }
                }

                auto status = status_code::success;
                if (!scan.resume(cursor, end, status, 0, observed_tag_access::raw_view(decoder_)))
                    return status;

                using view_size = std::ranges::range_size_t<typename T::range_type>;
                const auto size = cursor.offset() - reader.current_offset_;
                if (!std::in_range<view_size>(size))
                    return status_code::size_limit_exceeded;

                value            = T{typename T::range_type{reader.position_, cursor, static_cast<view_size>(size)}};
                reader.position_ = cursor;
                reader.current_offset_ += size;
                commit();
                return status_code::success;
            });
        });
    }

    // Structural headers belong to the parser. Only explicit destinations
    // should call codecs for the corresponding public header tokens.
    template <typename Decode> status_code read_header(Decode decode) {
        return attempt_decode([&] {
            if (empty())
                return status_code::incomplete;

            const auto [major, info] = decoder_.read_initial_byte();
            return decode(major, info);
        });
    }

    template <typename Header> resumable<status_code> size_header(Header &header, bool require_indefinite = false) {
        return retry_incomplete([this, &header, require_indefinite] {
            return finish_attempt(read_header([&](major_type major, std::byte info) {
                // A definite length cannot match, even if its argument is split.
                constexpr auto expected = static_cast<major_type>(get_major_3_bit_tag<Header>() >> 5);
                if (major != expected || (require_indefinite && info != std::byte{31}))
                    return major_type_mismatch_status(expected);
                return decoder_.try_read_size_header(header, info);
            }));
        });
    }

    // Read each chunk's initial byte once. Only a definite chunk of the same
    // string type or the final break is valid here.
    template <typename Header> resumable<status_code> string_chunk_header(Header &chunk, bool &ended) {
        return retry_incomplete([this, &chunk, &ended] {
            return finish_attempt(read_header([&](major_type major, std::byte info) {
                if (major == major_type::Simple && info == std::byte{31}) {
                    ended = true;
                    return status_code::success;
                }

                constexpr auto expected = static_cast<major_type>(get_major_3_bit_tag<Header>() >> 5);
                if (major != expected || info == std::byte{31})
                    return status_code::malformed_structure;
                return decoder_.try_read_size_header(chunk, info);
            }));
        });
    }

    // The caller has already checked the complete one-byte null or break marker.
    void commit_marker() {
        ++decoder_.reader_.position_;
        ++decoder_.reader_.current_offset_;
        commit();
    }

    status_code finish_attempt(status_code status) {
        if (status == status_code::success)
            commit();
        else if (status == status_code::incomplete)
            rollback();
        return status;
    }

    // Keep complete reads inline. A suspended retry owns the callable while
    // its destination stays in the awaiting frame.
    template <typename Read> resumable<status_code> retry_incomplete(Read read) {
        const auto status = read();
        if (status != status_code::incomplete)
            return status;
        return await_retry(read);
    }

    template <typename Read> resumable<status_code> await_retry(Read read) {
        for (;;) {
            co_await wait();
            const auto status = read();
            if (status != status_code::incomplete)
                co_return status;
        }
    }

    // A string must not be appended to the bytes it is read from, they would
    // move under the reader. The same check as the ordinary decoder's
    template <typename T> static bool overlaps(const T &value, std::span<const std::byte> input) {
        if constexpr (input_output_alias_check_option_v<Options> && std::ranges::contiguous_range<const T> &&
                      std::ranges::sized_range<const T>) {
            if (std::ranges::empty(value) || input.empty())
                return false;

            const void *value_begin = std::ranges::data(value);
            const void *value_end   = std::ranges::data(value) + std::ranges::size(value);
            const void *input_begin = input.data();
            const void *input_end   = input.data() + input.size();

            const auto before = std::less<const void *>{};
            return before(input_begin, value_end) && before(value_begin, input_end);
        } else {
            static_cast<void>(value);
            static_cast<void>(input);
            return false;
        }
    }

    // Asked before anything is reserved or appended. Storage in pieces is only
    // known by the piece the reader is in, the rest is compared as it is read
    template <typename T> bool destination_is_input(const T &value) {
        if constexpr (input_output_alias_check_option_v<Options>) {
            if (resumable_source_access::storage_address(source_) == static_cast<const void *>(std::addressof(value)))
                return true;
            if (const auto extent = resumable_source_access::storage_extent(source_); extent && overlaps(value, *extent))
                return true;

            const auto window = resumable_source_access::borrow_window(source_, decoder_.reader_.position_);
            return window && overlaps(value, *window);
        } else {
            static_cast<void>(value);
            return false;
        }
    }

    // Bulk string transfer uses the same destination appender as ordinary decoding.
    template <typename T> resumable<status_code> payload(T &value, std::uint64_t length, appender<T> &append) {
        const auto status = drain_payload(value, length, append);
        if (status != status_code::success || length == 0)
            return status;
        return await_payload(value, length, append);
    }

    template <typename T> status_code drain_payload(T &value, std::uint64_t &length, appender<T> &append) {
        while (length != 0 && !empty()) {
            if (const auto span = resumable_source_access::borrow_window(source_, decoder_.reader_.position_); span && !span->empty()) {
                if (overlaps(value, *span))
                    return status_code::input_output_aliasing;
                const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(length, span->size()));
                append(value, span->first(count));
                resumable_source_access::consume_window(source_, decoder_.reader_.position_, count);
                decoder_.reader_.current_offset_ += count;
                length -= count;
            } else if constexpr (HasBulkByteRead<decltype(decoder_.reader_.position_)>) {
                // This scratch range and every native iterator die before a
                // suspension; only copied bytes reach the destination.
                std::array<std::byte, 256> bytes;
                const auto                 requested = static_cast<std::size_t>(std::min<std::uint64_t>(length, bytes.size()));
                const auto                 count     = decoder_.reader_.position_.read_bytes(std::span(bytes).first(requested));
                assert(count != 0);
                append(value, std::span<const std::byte>{bytes}.first(count));
                decoder_.reader_.current_offset_ += count;
                length -= count;
            } else {
                append(value, static_cast<typename T::value_type>(decoder_.reader_.read(source_)));
                --length;
            }

            commit();
        }

        return status_code::success;
    }

    // Allocate a frame only when the current payload actually needs more input.
    template <typename T> resumable<status_code> await_payload(T &value, std::uint64_t length, appender<T> &append) {
        while (length != 0) {
            co_await wait();
            const auto status = drain_payload(value, length, append);
            if (status != status_code::success)
                co_return status;
        }

        co_return status_code::success;
    }

    // Sinks get the payload in pieces as it arrives, so nothing waits for the whole string
    template <typename Sink> resumable<status_code> string_sink(Sink &sink) {
        using header_type = std::conditional_t<IsTstrSink<Sink>, as_text_any, as_bstr_any>;
        header_type header{};
        auto        status = co_await size_header(header);
        if (status != status_code::success)
            co_return status;
        if (!header.indefinite)
            co_return co_await sink_payload(sink, header.size);

        for (;;) {
            header_type chunk{};
            bool        ended{};
            status = co_await string_chunk_header(chunk, ended);
            if (status != status_code::success || ended)
                co_return status;

            status = co_await sink_payload(sink, chunk.size);
            if (status != status_code::success)
                co_return status;
        }
    }

    template <typename Sink> resumable<status_code> sink_payload(Sink &sink, std::uint64_t length) {
        const auto status = drain_sink(sink, length);
        if (status != status_code::success || length == 0)
            return status;
        return await_sink_payload(sink, length);
    }

    template <typename Sink> resumable<status_code> await_sink_payload(Sink &sink, std::uint64_t length) {
        while (length != 0) {
            co_await wait();
            const auto status = drain_sink(sink, length);
            if (status != status_code::success)
                co_return status;
        }

        co_return status_code::success;
    }

    // A piece points into the source when it lends windows, else into a local copy.
    // It's committed once the callback accepts it.
    template <typename Sink> status_code drain_sink(Sink &sink, std::uint64_t &length) {
        while (length != 0 && !empty()) {
            if (const auto window = resumable_source_access::borrow_window(source_, decoder_.reader_.position_);
                window && !window->empty()) {
                const auto count  = static_cast<std::size_t>(std::min<std::uint64_t>(length, window->size()));
                const auto status = sink.deliver(window->first(count));
                if (status != status_code::success)
                    return status;
                resumable_source_access::consume_window(source_, decoder_.reader_.position_, count);
                decoder_.reader_.current_offset_ += count;
                length -= count;
            } else {
                std::array<std::byte, 256> bytes;
                const auto                 requested = static_cast<std::size_t>(std::min<std::uint64_t>(length, bytes.size()));
                std::size_t                count{};
                if constexpr (HasBulkByteRead<decltype(decoder_.reader_.position_)>) {
                    count = decoder_.reader_.position_.read_bytes(std::span(bytes).first(requested));
                    decoder_.reader_.current_offset_ += count;
                } else {
                    while (count != requested && !empty())
                        bytes[count++] = static_cast<std::byte>(decoder_.reader_.read(source_));
                }

                assert(count != 0);
                const auto status = sink.deliver(std::span<const std::byte>{bytes}.first(count));
                if (status != status_code::success)
                    return status;
                length -= count;
            }

            commit();
        }

        return status_code::success;
    }

    // Elements and entries decode like container children, then go to the callback
    template <typename Sink> resumable<status_code> array_sink(Sink &sink) {
        using element_type = typename Sink::value_type;
        static_assert(!consumes_zero_bytes<element_type>(), "as_array_sink elements must consume input, or a large count never ends");

        as_array_any header{};
        auto         status = co_await size_header(header);
        if (status != status_code::success)
            co_return status;
        for (std::uint64_t index = 0; header.indefinite || index != header.size; ++index) {
            if (header.indefinite) {
                status = co_await available();
                if (status != status_code::success)
                    co_return status;
                if (static_cast<std::byte>(*decoder_.reader_.position_) == std::byte{0xff}) {
                    commit_marker();
                    co_return status_code::success;
                }
            }

            element_type element{};
            status = header.indefinite ? co_await header_item(element) : co_await item(element);
            if (status != status_code::success)
                co_return status;
            status = sink.deliver(std::move(element));
            if (status != status_code::success)
                co_return status;
        }

        co_return status_code::success;
    }

    template <typename Sink> resumable<status_code> map_sink(Sink &sink) {
        using key_type    = typename Sink::key_type;
        using mapped_type = typename Sink::mapped_type;
        static_assert(!consumes_zero_bytes<key_type>() || !consumes_zero_bytes<mapped_type>(),
                      "as_map_sink entries must consume input, or a large count never ends");

        as_map_any header{};
        auto       status = co_await size_header(header);
        if (status != status_code::success)
            co_return status;
        for (std::uint64_t index = 0; header.indefinite || index != header.size; ++index) {
            if (header.indefinite) {
                status = co_await available();
                if (status != status_code::success)
                    co_return status;
                if (static_cast<std::byte>(*decoder_.reader_.position_) == std::byte{0xff}) {
                    commit_marker();
                    co_return status_code::success;
                }
            }

            key_type key{};
            status = header.indefinite ? co_await header_item(key) : co_await item(key);
            if (status != status_code::success)
                co_return status;

            // A break between a key and its value is malformed
            if (header.indefinite) {
                status = co_await available();
                if (status != status_code::success)
                    co_return status;
                if (static_cast<std::byte>(*decoder_.reader_.position_) == std::byte{0xff})
                    co_return status_code::malformed_structure;
            }

            mapped_type mapped{};
            status = header.indefinite ? co_await header_item(mapped) : co_await item(mapped);
            if (status != status_code::success)
                co_return status;

            status = sink.deliver(std::move(key), std::move(mapped));
            if (status != status_code::success)
                co_return status;
        }

        co_return status_code::success;
    }

    template <typename Tuple> resumable<status_code> arguments(Tuple values) { co_return co_await arguments_at(values); }

    template <std::size_t I = 0, typename Tuple> resumable<status_code> arguments_at(Tuple &values) {
        if constexpr (I < std::tuple_size_v<Tuple>) {
            auto current = item(std::get<I>(values));
            if (!current.done())
                return await_arguments<I>(values, std::move(current));
            const auto status = current.result();
            if (status != status_code::success)
                return status;
            return arguments_at<I + 1>(values);
        } else
            return status_code::success;
    }

    // Already complete primitive fields do not allocate sequencing frames.
    template <std::size_t I, typename Tuple> resumable<status_code> await_arguments(Tuple &values, resumable<status_code> current) {
        const auto status = co_await std::move(current);
        if (status != status_code::success)
            co_return status;
        co_return co_await arguments_at<I + 1>(values);
    }

    template <typename T, std::size_t I = 0> static consteval bool has_mixin() {
        if constexpr (I == sizeof...(Codecs))
            return false;
        else if constexpr (HasDirectResumableDecodeMixin<std::tuple_element_t<I, mixins>, T> ||
                           HasDirectResumableTranscodeMixin<std::tuple_element_t<I, mixins>, T>)
            return true;
        else
            return has_mixin<T, I + 1>();
    }

    template <typename T> resumable<status_code> mixin(T &value) {
        // Resolve all installed overloads together, independently of pack order.
        if constexpr ((HasDirectResumableDecodeMixin<Codecs<self_type>, T> || ...))
            return this->resumable_decode(value);
        else
            return this->resumable_transcode(value);
    }

    template <typename T> static consteval bool has_explicit_hook() {
        return HasResumableDecodeMethod<self_type, T> || HasResumableTranscodeMethod<self_type, T> ||
               HasResumableDecodeFreeFunction<self_type, T> || HasResumableTranscodeFreeFunction<self_type, T>;
    }

    enum class decode_route { mixin, hook, contextual, whole, structural };

    // retry() deliberately bypasses resumable hooks. Decide separately whether
    // the ordinary call is safe to replay or needs retained structural progress.
    template <typename U, payload_decode_context Context> static consteval decode_route ordinary_route() {
        if constexpr (Context != payload_decode_context::direct) {
            // The ordinary decoder rewinds for a direct codec even if the
            // destination also supplies a class-level customization.
            constexpr bool from_start = codec_dispatch::template wants_first_byte<U, Context>();
            if constexpr (from_start && codec_dispatch::template accepts<U, payload_decode_context::direct>())
                return decode_route::whole;

            constexpr bool numeric_tag = Context == payload_decode_context::tag && is_static_tag_t<U>::value && !from_start;
            if constexpr (numeric_tag || codec_payload_has_customization<decoder_type, U, Context>())
                return decode_route::contextual;
        }

        if constexpr (codec_payload_has_customization<decoder_type, U, payload_decode_context::direct>() ||
                      is_customization_tag_wrapper_v<U>)
            return decode_route::whole;
        else if constexpr (IsAnyBoundedSizeWrapper<U> && !IsSink<U>) {
            using V = std::remove_cvref_t<decltype(std::declval<U &>().value())>;
            return IsAnyHeader<V> || IsConstView<V> ? decode_route::whole : decode_route::structural;
        } else {
            // Wrappers and sinks retain their own progress even when their
            // underlying type would normally use a single ordinary call.
            if constexpr (IsSink<U> || IsIndefiniteWrapper<U> || is_wrap_as_array<U> ||
                          (CBOR_TAGS_HAS_NAMED_REFLECTION && IsNamedMapWrapper<U>))
                return decode_route::structural;
            else if constexpr (IsAnyHeader<U> || (IsTag<U> && !IsAggregate<U> && !IsTaggedTuple<U>))
                return decode_route::whole;
            else {
                constexpr bool composite = (IsString<U> && !IsConstView<U>) || IsRangeOfCborValues<U> || IsOptional<U> || IsVariant<U> ||
                                           IsTaggedTuple<U> || IsUntaggedTuple<U> || IsAggregate<U>;
                return composite ? decode_route::structural : decode_route::whole;
            }
        }
    }

    // Only probe ordinary overloads when a hook does not already own this item.
    template <typename U, payload_decode_context Context> static consteval decode_route select_decode_route() {
        if constexpr (has_mixin<U>())
            return decode_route::mixin;
        else if constexpr (has_explicit_hook<U>())
            return decode_route::hook;
        else
            return ordinary_route<U, Context>();
    }

    // Reject a type hook that would bypass an ordinary codec. Check the hook
    // first so unused codec bodies with deduced return types remain uninstantiated.
    template <typename T, payload_decode_context... Forms> static consteval bool own_hook_beats_codec() {
        if constexpr (has_mixin<T>() || !has_explicit_hook<T>())
            return false;
        else
            return (codec_dispatch::template selects_codec<T, Forms>() || ...);
    }

    // Structural traversal must not bypass a plain mixin selected by ordinary dispatch.
    template <typename T, payload_decode_context Asked> static consteval bool plain_codec_skipped() {
        if constexpr (select_decode_route<T, Asked>() == decode_route::structural)
            return codec_dispatch::template selects_plain_codec<T, Asked>() ||
                   codec_dispatch::template selects_plain_codec<T, payload_decode_context::direct>();
        else
            return false;
    }

    template <typename T, payload_decode_context Asked = payload_decode_context::direct> resumable<status_code> item(T &value) {
        using U = std::remove_cvref_t<T>;
        static_assert(has_explicit_hook<U>() || has_mixin<U>() || !HasMismatchedResumableDecodeHook<self_type, U>,
                      "this type has a resumable decode hook that is never called, every hook takes the value as T & and "
                      "returns resumable<status_code>");

        // Both modes must agree on whether a mixin or the type owns this item.
        static_assert(!(own_hook_beats_codec<U, payload_decode_context::direct, payload_decode_context::header>()),
                      "an installed codec defines decode for this type and has no resumable hook, so the type's own hook "
                      "would run here and the codec in an ordinary decoder, give the codec a resumable_decode too");
        static_assert(!(plain_codec_skipped<U, Asked>()),
                      "an installed codec without the codec base defines decode for this type, an ordinary decoder would "
                      "call it and this one reads the value itself, derive the codec from cbor::tags::codec::decoder_base<Self>");

        constexpr auto route = select_decode_route<U, Asked>();
        if constexpr (route == decode_route::mixin)
            return mixin(value);
        else if constexpr (route == decode_route::hook)
            return customization<Asked>(value);
        else if constexpr (route == decode_route::contextual)
            return retry_contextual<Asked>(value);
        else if constexpr (route == decode_route::whole)
            return retry(value);
        else if constexpr (Asked == payload_decode_context::header && IsAggregate<U> && !IsTag<U>) {
            check_class_tag_sources<U>();
            return header_group(to_tuple(value));
        } else if constexpr (Asked == payload_decode_context::header && IsUntaggedTuple<U>)
            return header_group(detail::tuple_references(value));
        else if constexpr (IsStringSink<U>)
            return string_sink(value);
        else if constexpr (IsArraySink<U>)
            return array_sink(value);
        else if constexpr (IsMapSink<U>)
            return map_sink(value);
        else if constexpr (IsAnyBoundedSizeWrapper<U>) {
            static_assert(!IsSink<std::remove_cvref_t<decltype(value.value())>>,
                          "sinks take no size bounds, return a status_code from the callback instead");
            if constexpr (IsBoundedSizeWrapper<U>)
                return bounded_container(value.value(), U::min_size, U::max_size);
            else
                return bounded_container(value.value(), value.min_size(), value.max_size());
        } else if constexpr (IsIndefiniteWrapper<U>) {
            check_progress<indefinite_value_t<U>>();
            return bounded_container(value, 0, std::numeric_limits<std::uint64_t>::max());
        } else if constexpr (is_wrap_as_array<U>) {
            static_assert(resumable_wrap_array_has_destinations<U>,
                          "decoding wrap_as_array requires lvalues or bounds adapters that borrow lvalues");

            // Keep references to the original destinations across suspension.
            return group(detail::tuple_references(value.values_), true);
        }
#if CBOR_TAGS_HAS_NAMED_REFLECTION
        else if constexpr (IsNamedMapWrapper<U>)
            return named_map(value.value_);
#endif
        else if constexpr (IsString<U> && !IsConstView<U>)
            return container(value);
        else if constexpr (IsRangeOfCborValues<U>) {
            check_progress<U>();
            return container(value);
        } else if constexpr (IsOptional<U>)
            return optional(value);
        else if constexpr (IsVariant<U>)
            return variant(value);
        else if constexpr (IsTaggedTuple<U> || IsUntaggedTuple<U>)
            return tuple(value);
        else
            return aggregate<Asked>(value);
    }

    template <payload_decode_context Asked, typename T> resumable<status_code> customization(T &value) {
        check_class_tag_sources<T>();

        if constexpr (IsClassWithTagOverload<T>) {
            auto        tag = get_major_6_tag_from_class(value);
            status_code status;

            // Variant selection has already matched the tag number. Its payload hook
            // starts after that tag, without dispatching a separate wrapper.
            if constexpr (is_customization_tag_wrapper_v<std::remove_cvref_t<decltype(tag)>>) {
                if constexpr (Asked == payload_decode_context::tag)
                    status = co_await match_tag(tag);
                else {
                    resume_tag_wrapper wrapper{tag};
                    status = co_await retry(wrapper);
                }
            } else {
                auto normalized = dynamic_tag<std::uint64_t>{static_cast<std::uint64_t>(std::move(tag))};
                if constexpr (Asked == payload_decode_context::tag)
                    status = co_await match_tag(normalized);
                else
                    status = co_await retry(normalized);
            }

            if (status != status_code::success)
                co_return status;
        }

        if constexpr (HasResumableDecodeMethod<self_type, T>)
            co_return co_await Access::resumable_decode(*this, value);
        else if constexpr (HasResumableTranscodeMethod<self_type, T>)
            co_return co_await Access::resumable_transcode(*this, value);
        else if constexpr (HasResumableDecodeFreeFunction<self_type, T>) {
            using adl_call::resumable_decode;
            co_return co_await resumable_decode(*this, value);
        } else {
            using adl_call::resumable_transcode;
            co_return co_await resumable_transcode(*this, value);
        }
    }

    // Keep private hook lookups in class scope when the progress check instantiates this trait on Clang 17 and 18.
    template <typename T>
    struct has_decode_hook : std::bool_constant<has_explicit_hook<std::remove_cvref_t<T>>() || has_mixin<std::remove_cvref_t<T>>()> {};

    template <typename T> static consteval bool consumes_zero_bytes() {
        return builtin_decode_consumes_zero_bytes<decoder_type, T, has_decode_hook>();
    }

    template <typename T> static consteval void check_progress() {
        if constexpr (IsMap<T>) {
            static_assert(!consumes_zero_bytes<typename T::key_type>() || !consumes_zero_bytes<typename T::mapped_type>(),
                          "Zero-byte container entries require an explicit count bound");
        } else if constexpr (IsRangeOfCborValues<T> && !IsFixedArray<T>) {
            static_assert(!consumes_zero_bytes<typename T::value_type>(), "Zero-byte container entries require an explicit count bound");
        }
    }

    template <typename T> resumable<status_code> bounded_container(T &value, std::uint64_t minimum, std::uint64_t maximum) {
        if constexpr (IsIndefiniteWrapper<T>)
            return container(value.value_, minimum, maximum, true);
        else
            return container(value, minimum, maximum);
    }

    template <payload_decode_context Context, typename T> resumable<status_code> retry_contextual(T &value) {
        resume_context_value<T, Context> wrapper{value};
        co_return co_await retry(wrapper);
    }

    template <typename T> resumable<status_code> header_item(T &value) { return item<T, payload_decode_context::header>(value); }

    template <typename Tuple> resumable<status_code> header_group(Tuple values) {
        constexpr auto count = std::tuple_size_v<Tuple>;
        if constexpr (count == 0) {
            const auto status = co_await available();
            co_return status == status_code::success ? status_code::unexpected_group_size : status;
        } else if constexpr (group_has_array_header(count)) {
            const auto status = co_await retry_incomplete([this] {
                return finish_attempt(read_header([this](major_type major, std::byte info) {
                    return decoder_.template decode_wrapped_group_header<true>(major, info, std::tuple_size_v<Tuple>);
                }));
            });
            if (status != status_code::success)
                co_return status;
            co_return co_await arguments(std::move(values));
        } else {
            co_return co_await header_item(std::get<0>(values));
        }
    }

    template <typename Tuple> resumable<status_code> group(Tuple values, bool force = false) {
        constexpr auto count = std::tuple_size_v<std::remove_cvref_t<Tuple>>;
        if (force || group_has_array_header(count)) {
            auto       header = as_array{count};
            const auto status = co_await retry(header);
            if (status != status_code::success)
                co_return status;
        }

        co_return co_await arguments(std::move(values));
    }

    // Structural tag comparisons and variant lookahead use the numeric reader.
    // Only observers participate, regardless of codecs for explicit tokens.
    template <typename Tag> status_code read_tag(std::uint64_t &tag) {
        static_assert((TagObserverRetryAllowed<Tag, Codecs<decoder_type>> && ...),
                      "retrying a decode customization requires a resumable hook or resumable_retry_traits decode opt-in");

        return read_header([&](major_type major, std::byte info) { return read_tag_number(major, info, tag); });
    }

    status_code read_tag_number(major_type major, std::byte info, std::uint64_t &tag) {
        if (major != major_type::Tag)
            return major_type_mismatch_status(major_type::Tag);

        const auto status = decoder_.try_read_unsigned(info, tag);
        if (status != status_code::success)
            return status;
        return decoder_.template observe_tag_argument<true>(tag);
    }

    // A tag and the length of its byte string count as one header, nothing is
    // committed until check(size) accepts it.
    template <std::uint64_t Tag, typename Check>
    resumable<status_code> tagged_bytes_header(static_tag<Tag>, std::uint64_t &size, Check check) {
        // A tag observer runs again when only the length was cut off.
        static_assert((TagObserverRetryAllowed<static_tag<Tag>, Codecs<decoder_type>> && ...),
                      "retrying a decode customization requires a resumable hook or resumable_retry_traits decode opt-in");

        return retry_incomplete([this, &size, check] {
            return finish_attempt(read_header([&](major_type major, std::byte info) {
                std::uint64_t tag{};
                const auto    status = read_tag_number(major, info, tag);
                if (status != status_code::success)
                    return status;
                if (tag != Tag)
                    return status_code::no_match_for_tag;

                return read_header([&](major_type payload_major, std::byte payload_info) {
                    return decode_bstr_payload_header(payload_major, payload_info, [&](std::byte length_info) {
                        const auto length_status = decoder_.try_read_unsigned(length_info, size);
                        return length_status == status_code::success ? check(size) : length_status;
                    });
                });
            }));
        });
    }

    template <typename Tag> resumable<status_code> match_tag(Tag expected) {
        return retry_incomplete([this, number = static_cast<std::uint64_t>(expected)] {
            std::uint64_t tag{};
            const auto    status = read_tag<Tag>(tag);
            if (status == status_code::success && tag != number)
                return status_code::no_match_for_tag;

            return finish_attempt(status);
        });
    }

    template <typename T> resumable<status_code> tuple(T &value) {
        if constexpr (IsTaggedTuple<T>)
            return tagged_tuple(value);
        else
            return group(detail::tuple_references(value));
    }

    template <typename T> resumable<status_code> tagged_tuple(T &value) {
        const auto status = co_await match_tag(std::get<0>(value));
        if (status != status_code::success)
            co_return status;

        co_return co_await group(detail::tuple_tail(value));
    }

    template <payload_decode_context Asked, typename T> resumable<status_code> aggregate(T &value) {
        check_class_tag_sources<T>();

        if constexpr (IsTag<T>)
            return tagged_aggregate<Asked>(value);
        else
            return group(to_tuple(value));
    }

    template <payload_decode_context Asked, typename T> resumable<status_code> tagged_aggregate(T &value) {
        auto        values = to_tuple(value);
        status_code status;

        decltype(auto) tag = detail::aggregate_tag<decoder_type, payload_hooks<has_decode_hook>>(value, values);
        if constexpr (Asked != payload_decode_context::direct) {
            status = co_await match_tag(tag);
        } else if constexpr (aggregate_has_tag_field<T>) {
            status = co_await retry(tag);
        } else {
            resume_tag_wrapper wrapper{tag};
            status = co_await retry(wrapper);
        }

        if (status != status_code::success)
            co_return status;

        co_return co_await group(detail::aggregate_payload<T>(values));
    }

#if CBOR_TAGS_HAS_NAMED_REFLECTION
    // Named maps resume per entry, like positional records. Every complete
    // key/value pair stays committed, so a suspension never repeats a field.
    // The rules mirror the ordinary decode_named_map.
    template <typename Object> resumable<status_code> named_map(Object &object) {
        using object_type = std::remove_cvref_t<Object>;
        check_named_field_items<decoder_type, object_type, payload_hooks<has_decode_hook>>();
        static_assert(named_fixed_member_keys_are_unique<object_type>(),
                      "as_named_map fixed field names must be unique after flattening as_named_group members");
        static_assert(named_flattened_extension_count<object_type>() <= 1U,
                      "as_named_map may contain at most one as_named_extension field after flattening as_named_group members");

        as_map_any header{};
        auto       status = co_await size_header(header);
        if (status != status_code::success)
            co_return status;

        reset_named_optionals_and_extensions(object);
        named_decode_seen<object_type> seen;
        for (std::uint64_t index = 0; header.indefinite || index != header.size; ++index) {
            if (header.indefinite) {
                status = co_await available();
                if (status != status_code::success)
                    co_return status;
                if (static_cast<std::byte>(*decoder_.reader_.position_) == std::byte{0xff}) {
                    commit_marker();
                    break;
                }
            }

            // An indefinite map checks for a break before dispatching the key.
            status = header.indefinite ? co_await named_map_entry<payload_decode_context::header>(object, seen)
                                       : co_await named_map_entry<payload_decode_context::direct>(object, seen);
            if (status != status_code::success)
                co_return status;
        }

        co_return validate_required_named_members(object, seen) ? status_code::success : status_code::unexpected_group_size;
    }

    template <payload_decode_context Context, typename Object, typename Seen>
    resumable<status_code> named_map_entry(Object &object, Seen &seen) {
        using object_type = std::remove_cvref_t<Object>;

        // The key lives in this frame until its value has been decoded.
        std::string key;
        status_code status;
        if constexpr (named_flattened_extension_count<object_type>() == 0 &&
                      select_decode_route<std::string, Context>() == decode_route::structural &&
                      !plain_codec_skipped<std::string, Context>()) {
            // Only the built-in decoder guarantees that the key length is unchanged.
            status = co_await container(key, 0, named_longest_fixed_key<object_type>());
            if (status == status_code::size_limit_exceeded)
                co_return status_code::unexpected_group_size;
        } else
            status = co_await item<std::string, Context>(key);
        if (status != status_code::success)
            co_return status;

        co_return co_await named_map_value(object, std::string_view{key}, seen);
    }

    // Matching is synchronous; only the matched value's decode can suspend.
    template <typename Object, typename Seen> resumable<status_code> named_map_value(Object &object, std::string_view key, Seen &seen) {
        std::optional<resumable<status_code>> value;
        auto                                  status = status_code::success;
        if (!named_member_by_key(object, key, seen, status, value) && !named_extension_by_key(object, key, status, value))
            return status_code::unexpected_group_size;
        if (value)
            return std::move(*value);
        return status;
    }

    template <typename Object, typename Seen>
    bool named_member_by_key(Object &object, std::string_view key, Seen &seen, status_code &status,
                             std::optional<resumable<status_code>> &value) {
        return [&]<std::size_t... I>(std::index_sequence<I...>) {
            return (named_member<I>(object, key, seen, status, value) || ...);
        }(std::make_index_sequence<aggregate_member_count<std::remove_cvref_t<Object>>()>{});
    }

    template <std::size_t I, typename Object, typename Seen>
    bool named_member(Object &object, std::string_view key, Seen &seen, status_code &status, std::optional<resumable<status_code>> &value) {
        using object_type = std::remove_cvref_t<Object>;
        auto  fields      = to_tuple(object);
        auto &field       = std::get<I>(fields);
        using field_type  = std::remove_cvref_t<decltype(field)>;

        if constexpr (IsNamedGroupWrapper<field_type>)
            return named_member_by_key(field.value_, key, seen, status, value);
        else if constexpr (IsNamedExtensionWrapper<field_type>)
            return false;
        else {
            constexpr std::string_view name = aggregate_member_name<object_type, I>();
            if (key != name)
                return false;
            if (named_key_seen(seen, key)) {
                status = status_code::unexpected_group_size;
                return true;
            }

            seen.add(name);
            value.emplace(named_field(field));
            return true;
        }
    }

    // An optional field takes a value only once it has decoded completely.
    template <typename Field> resumable<status_code> named_field(Field &field) {
        if constexpr (IsOptional<Field>)
            return named_optional_field(field);
        else
            return item(field);
    }

    template <typename Field> resumable<status_code> named_optional_field(Field &field) {
        typename Field::value_type decoded{};
        const auto                 status = co_await item(decoded);
        if (status == status_code::success)
            field = std::move(decoded);
        co_return status;
    }

    template <typename Object>
    bool named_extension_by_key(Object &object, std::string_view key, status_code &status, std::optional<resumable<status_code>> &value) {
        return [&]<std::size_t... I>(std::index_sequence<I...>) {
            return (named_extension<I>(object, key, status, value) || ...);
        }(std::make_index_sequence<aggregate_member_count<std::remove_cvref_t<Object>>()>{});
    }

    template <std::size_t I, typename Object>
    bool named_extension(Object &object, std::string_view key, status_code &status, std::optional<resumable<status_code>> &value) {
        auto  fields     = to_tuple(object);
        auto &field      = std::get<I>(fields);
        using field_type = std::remove_cvref_t<decltype(field)>;

        if constexpr (IsNamedGroupWrapper<field_type>)
            return named_extension_by_key(field.value_, key, status, value);
        else if constexpr (IsNamedExtensionWrapper<field_type>) {
            using extension_type = named_extension_value_t<field_type>;
            static_assert(IsMap<extension_type> && IsTextString<typename extension_type::key_type>,
                          "as_named_extension requires a map with text-string keys");
            static_assert(std::constructible_from<typename extension_type::key_type, std::string_view>,
                          "as_named_extension key type must be constructible from std::string_view");
            using key_type = typename extension_type::key_type;

            // Resumable input is never contiguous, so a borrowed key can't point into it.
            if constexpr (IsConstTextView<key_type>) {
                status = status_code::contiguous_view_on_non_contiguous_data;
            } else {
                auto extension_key = make_extension_key(field.value_, key);
                if (field.value_.find(extension_key) != field.value_.end())
                    status = status_code::unexpected_group_size;
                else
                    value.emplace(named_extension_value(field.value_, std::move(extension_key)));
            }

            return true;
        } else
            return false;
    }

    template <typename Map> resumable<status_code> named_extension_value(Map &map, typename Map::key_type key) {
        auto       mapped = make_decode_value_for<typename Map::mapped_type>(map);
        const auto status = co_await item(mapped);
        if (status == status_code::success)
            map.emplace(std::move(key), std::move(mapped));
        co_return status;
    }
#endif

    resumable<status_code> available() {
        if (!empty())
            return status_code::success;
        return await_available();
    }

    resumable<status_code> await_available() {
        for (;;) {
            co_await wait();
            if (!empty())
                co_return status_code::success;
        }
    }

    template <bool VariantTag = false, typename T> resumable<status_code> optional(T &value) {
        auto status = co_await available();
        if (status != status_code::success)
            co_return status;

        if (static_cast<std::byte>(*decoder_.reader_.position_) == std::byte{0xf6}) {
            commit_marker();
            value.reset();
            co_return status_code::success;
        }

        auto result = make_decode_value_for_optional<typename T::value_type>(value);
        if constexpr (VariantTag)
            status = co_await alternative_item(result);
        else
            status = co_await header_item(result);

        if (status == status_code::success)
            value = std::move(result);

        co_return status;
    }

    // A variant needs the tag number before choosing a destination. Only tag
    // observers participate in this speculative read, never an as_tag_any codec.
    resumable<status_code> peek_tag(std::uint64_t &tag, std::optional<std::size_t> &end) {
        return retry_incomplete([this, &tag, &end] {
            const auto status = read_tag<as_tag_any>(tag);
            if (status == status_code::success)
                end = observed_tag_access::offset(decoder_);

            rollback();
            return status;
        });
    }

    // A mixin reads the complete item and may remap the tag. A member or ADL
    // hook reads only the payload after the library checks the metadata tag.
    template <typename T> static consteval bool codec_selects_tag() {
        if constexpr (!matches_major_dispatch<T>(major_type::Tag))
            return false;
        else if constexpr (has_mixin<T>() || has_explicit_hook<T>())
            return has_mixin<T>();
        else if constexpr (IsOptional<T>) {
            // An optional with a codec for itself or its child keeps the header.
            if constexpr (!codec_dispatch::template optional_uses_variant_tag<T>())
                return true;
            else
                return codec_selects_tag<typename T::value_type>();
        } else if constexpr (IsVariant<T>)
            return with_variant_alternatives<T>([]<typename... U>() { return (codec_selects_tag<U>() || ...); });
        else if constexpr (IsTag<T>)
            return codec_dispatch::template wants_first_byte<T, payload_decode_context::tag>() ||
                   codec_dispatch::template selects_codec<T, payload_decode_context::tag>();

        return false;
    }

    template <typename T> static bool matches_tag(std::uint64_t tag) {
        if constexpr (IsTagHeader<T> || codec_selects_tag<T>())
            return true;
        else if constexpr (IsOptional<T>)
            return matches_tag<typename T::value_type>(tag);
        else if constexpr (IsVariant<T>)
            return with_variant_alternatives<T>([tag]<typename... U>() { return (matches_tag<U>(tag) || ...); });
        else if constexpr (IsTag<T>)
            return tag == static_cast<std::uint64_t>(get_tag_from_any<T>());
        else
            return false;
    }

    template <typename T> resumable<status_code> variant(T &value) {
        require_unambiguous_variant_dispatch<T>();
        auto status = co_await available();
        if (status != status_code::success)
            co_return status;
        const auto [major, info] = decoder_.read_initial_byte();
        rollback();
        std::uint64_t              tag{};
        std::optional<std::size_t> tag_end;
        if (major == major_type::Tag) {
            // Like ordinary dispatch, reject an impossible major before
            // waiting for its argument or notifying tag observers.
            if constexpr (!matches_major_dispatch<T>(major_type::Tag)) {
                co_return status_code::no_match_in_variant_on_buffer;
            } else {
                status = co_await peek_tag(tag, tag_end);
                if (status != status_code::success)
                    co_return status;
            }
        }

        // Suppress repeated notifications while the selected alternative replays this tag.
        [[maybe_unused]] const auto observed = observed_tag_access::once(decoder_, tag_end);

        const auto start = offset();
        status           = co_await variant_alternative<false>(value, major, info, tag);

        if (status == status_code::no_match_in_variant_on_buffer && major == major_type::Simple && offset() == start) {
            // A rejected tentative candidate may leave its header consumed.
            // Explicitly committed progress is terminal and cannot be retried.
            rollback();
            status = co_await variant_alternative<true>(value, major, info, tag);
        }

        co_return status;
    }

    template <bool CatchAll, typename T, std::size_t I = 0>
    resumable<status_code> variant_alternative(T &value, major_type major, std::byte info, std::uint64_t tag) {
        if constexpr (I == variant_size_v<T>)
            return status_code::no_match_in_variant_on_buffer;
        else {
            using U            = variant_alternative_t<I, T>;
            const bool matches = major == major_type::Simple ? matches_simple_dispatch<CatchAll, U>(info)
                                 : major == major_type::Tag  ? matches_tag<U>(tag)
                                                             : matches_major_dispatch<U>(major);
            if (matches) {
                if constexpr (codec_selects_tag<U>()) {
                    if (major == major_type::Tag)
                        return try_tag_alternative<I>(value, info, tag);
                }

                return selected_alternative<I>(value);
            }

            return variant_alternative<CatchAll, T, I + 1>(value, major, info, tag);
        }
    }

    // A structural optional only holds the selected child. Keep the child's
    // tentative reads in the same pass as the surrounding variant.
    template <payload_decode_context Context, typename U>
    resumable<status_code> try_tag_optional(U &value, std::byte info, std::uint64_t tag) {
        auto       child  = make_decode_value_for_optional<typename U::value_type>(value);
        const auto status = co_await try_tag_candidate<Context>(child, info, tag);
        if (status == status_code::success)
            value = std::move(child);

        co_return status;
    }

    template <payload_decode_context Context, typename U>
    resumable<status_code> try_tag_candidate(U &decoded, std::byte info, std::uint64_t tag) {

        if constexpr (has_mixin<U>() || has_explicit_hook<U>()) {
            return item<U, Context>(decoded);
        } else if constexpr (Context == payload_decode_context::tag && IsVariant<U>) {
            // Nested alternatives share the same tag. Their own ordinary
            // variant codec only participates when called through a header.
            require_unambiguous_variant_dispatch<U>();
            return variant_alternative<false>(decoded, major_type::Tag, info, tag);
        } else {
            constexpr auto entry = IsOptional<U> ? payload_decode_context::header : Context;
            constexpr auto route = select_decode_route<U, entry>();

            if constexpr (route == decode_route::whole) {
                require_retry<U>();
                return attempt_once(decoded);
            } else if constexpr (route == decode_route::contextual) {
                require_retry<U, entry>();
                resume_context_value<U, entry> wrapper{decoded};
                return attempt_once(wrapper);
            } else if constexpr (IsOptional<U>) {
                constexpr auto child = Context == payload_decode_context::tag && codec_dispatch::template optional_uses_variant_tag<U>()
                                           ? payload_decode_context::tag
                                           : payload_decode_context::header;
                return try_tag_optional<child>(decoded, info, tag);
            } else if constexpr (IsVariant<U>) {
                require_unambiguous_variant_dispatch<U>();
                return variant_alternative<false>(decoded, major_type::Tag, info, tag);
            } else {
                return item<U, entry>(decoded);
            }
        }
    }

    // Keep a tentative hook and its suspended child alive while another
    // alternative sees the same tag. Only the enclosing choice waits for input.
    struct pending_tag_read {
        CBOR_TAGS_DETAIL_NO_UNIQUE_ADDRESS observed_tag_access::candidate<decoder_type> tags;
        resumable<status_code>                                                          work;
        std::coroutine_handle<>                                                         leaf;

        pending_tag_read(decoder_type &decoder, resumable<status_code> read)
            : tags{decoder}, work(std::move(read)), leaf(resumable_access::handle(work)) {}

        ~pending_tag_read() {
            // Destroy nested guards under the same marker as their last poll.
            if (!work.done())
                tags.run([this] { work = status_code::cancelled; });
        }

        std::optional<status_code> poll(resume_control &control) {
            if (leaf) {
                tags.run([this] { leaf.resume(); });
                leaf = std::exchange(control.leaf, {});
            }

            if (work.done())
                return work.result();
            return std::nullopt;
        }
    };

    template <std::size_t I, typename T> resumable<status_code> read_tag_alternative(T &value, std::byte info, std::uint64_t tag) {
        const auto start = offset();
        for (;;) {
            variant_alternative_t<I, T> decoded{};
            const auto                  status = co_await try_tag_candidate<payload_decode_context::tag>(decoded, info, tag);
            if (status == status_code::success) {
                variant_assign<I>(value, std::move(decoded));
                co_return status;
            }

            // Only a completed, tentative attempt can be restarted.
            // A suspended hook instead resumes inside the co_await above.
            if (status != status_code::incomplete || offset() != start)
                co_return is_retriable_variant_mismatch(status) ? status_code::no_match_in_variant_on_buffer : status;

            rollback();
            co_await wait();
        }
    }

    template <std::size_t I, typename T> resumable<status_code> try_tag_alternative(T &value, std::byte info, std::uint64_t tag) {
        const auto                      start = offset();
        std::optional<pending_tag_read> current{std::in_place, decoder_, read_tag_alternative<I>(value, info, tag)};
        std::optional<pending_tag_read> remaining;

        for (;;) {
            // Each delivery gives the earlier candidate the first chance to
            // finish. Once it commits bytes, it owns all further progress.
            if (current) {
                if (const auto status = current->poll(control_)) {
                    if (*status != status_code::no_match_in_variant_on_buffer || offset() != start)
                        co_return *status;
                    current.reset();
                } else if (offset() != start) {
                    remaining.reset();
                    co_await wait();
                    continue;
                }

                rollback();
            }

            if (!remaining)
                remaining.emplace(decoder_, variant_alternative<false, T, I + 1>(value, major_type::Tag, info, tag));

            const auto status = remaining->poll(control_);
            if (offset() != start)
                current.reset();

            // A mismatch leaves the tentative hook waiting. A completed
            // alternative or a hard failure ends the search immediately.
            if (status && (!current || *status != status_code::no_match_in_variant_on_buffer))
                co_return *status;

            if (current)
                rollback();
            co_await wait();
        }
    }

    // A selected alternative stays alive in its owning frame until decoding
    // finishes. Only metadata-only candidate selection can return eagerly.
    template <std::size_t I, typename T> resumable<status_code> selected_alternative(T &value) {
        variant_alternative_t<I, T> decoded{};
        const auto                  status = co_await alternative_item(decoded);
        if (status == status_code::success)
            variant_assign<I>(value, std::move(decoded));

        co_return is_retriable_variant_mismatch(status) ? status_code::no_match_in_variant_on_buffer : status;
    }

    template <typename U> resumable<status_code> alternative_item(U &decoded) {

        // The ordinary decoder has read the variant's tag by now and asks the codecs with it.
        static_assert(!IsTag<U> || !(own_hook_beats_codec<U, payload_decode_context::tag>()),
                      "an installed codec defines decode for this type and has no resumable hook, so the type's own hook "
                      "would run here and the codec in an ordinary decoder, give the codec a resumable_decode too");

        if constexpr (has_explicit_hook<U>() || has_mixin<U>()) {
            constexpr auto context = IsTag<U> ? payload_decode_context::tag : payload_decode_context::header;
            return item<U, context>(decoded);
        } else if constexpr (IsVariant<U>)
            // The ordinary decoder recurses directly into nested alternatives.
            return variant(decoded);
        else if constexpr (IsTag<U> && !IsOptional<U>)
            return item<U, payload_decode_context::tag>(decoded);
        else if constexpr (IsOptional<U> && matches_major_dispatch<U>(major_type::Tag) &&
                           codec_dispatch::template optional_uses_variant_tag<U>())
            return optional<true>(decoded);
        else
            return header_item(decoded);
    }

    // Keep each codec's requires expressions outside the pack expansion for MSVC.
    template <typename T, payload_decode_context Context = payload_decode_context::direct> static consteval bool codec_overrides_leaf() {
        return (CanDecodeFrom<Codecs<decoder_type>, T, Context> || ...);
    }

    template <typename T> static consteval bool builtin_leaf() {
        if constexpr (!resumable_builtin_leaf<T> || has_explicit_hook<T>() || has_mixin<T>()) {
            // Explicit hooks own dispatch without instantiating ordinary probes.
            return false;
        } else {
            return !codec_overrides_leaf<T>() && !codec_payload_has_customization<decoder_type, T, payload_decode_context::direct>() &&
                   !codec_payload_has_customization<decoder_type, T, payload_decode_context::header>();
        }
    }

    template <typename T> static consteval bool builtin_leaf_array() {
        if constexpr (IsArray<T> && !IsString<T>)
            return builtin_leaf<typename T::value_type>();
        else
            return false;
    }

    template <typename T> static consteval bool builtin_leaf_map() {
        if constexpr (IsMap<T>)
            return builtin_leaf<typename T::key_type>() && builtin_leaf<typename T::mapped_type>();
        else
            return false;
    }

    template <typename Decode> static status_code attempt_decode(Decode &&decode) {
        try {
            return decode();
        } catch (const decode_status_exception &error) { return error.status; } catch (const parse_incomplete_exception &) {
            return status_code::incomplete;
        } catch (...) { return resumable_exception_status(); }
    }

    // Stands in for the decoder in the shared element loops.
    struct number_reader {
        using reports_arriving_header = void;
        decoder_type &decoder;

        status_code read_header(major_type &major, std::byte &info) {
            if (decoder.reader_.empty(decoder.data_))
                return status_code::incomplete;
            std::tie(major, info) = decoder.read_initial_byte();
            return status_code::success;
        }

        template <typename T> status_code decode(T &value) { return decoder.decode_arriving_number(value); }

        template <typename T> status_code decode_after_header(T &value, major_type major, std::byte info) {
            return decoder.decode_arriving_number(value, major, info);
        }
    };

    // Drain leaf elements synchronously with the ordinary decoder. A failed child
    // leaves the logical count and destination at the last complete element, even
    // after an exception.
    template <typename T>
#if defined(__GNUC__) && !defined(__clang__)
    // The cursor and byte counter form a scalar dependency chain. Packing their
    // updates into SIMD registers adds transfers on every decoded byte.
    [[gnu::optimize("no-tree-slp-vectorize")]]
#endif
    status_code segmented_leaf_elements(T &value, appender<T> &append, std::uint64_t &remaining) {
        auto completed = decoder_.reader_;

        // Standard arithmetic vectors have identical copy/move semantics. A
        // const scalar keeps the simple push_back path in this segmented loop.
        auto append_element = [&append](T &output, typename T::value_type &&element) {
            if constexpr (std::is_arithmetic_v<typename T::value_type> && std::same_as<T, std::vector<typename T::value_type>>)
                append(output, std::as_const(element));
            else
                append(output, std::move(element));
        };

        number_reader reader{decoder_};
        const auto    status = attempt_decode(
            [&] { return decode_array_elements(reader, value, append_element, remaining, [&] { completed = decoder_.reader_; }); });

        decoder_.reader_ = completed;
        commit();
        return status;
    }

    struct window_decode_result {
        status_code status;
        std::size_t completed;
    };

    // Keep the bounded scalar loop independent of source rebinding and retry
    // state. Only complete children contribute to the published byte count.
    template <std::size_t MinimumSize, typename Decode>
    static window_decode_result decode_leaf_window(std::span<const std::byte> window, Decode &&decode) {
        tags::decoder<std::span<const std::byte>, Options> contiguous(window);
        window_decode_result                               result{status_code::success, 0};
        result.status = attempt_decode([&] {
            return decode(
                contiguous, [&] { result.completed = contiguous.reader_.position_; },
                [&] { return window.size() - contiguous.reader_.position_ >= MinimumSize; });
        });
        return result;
    }

    template <typename T>
    status_code leaf_window(T &value, appender<T> &append, std::uint64_t &remaining, std::span<const std::byte> window) {
        const auto result = decode_leaf_window<resumable_leaf_decode_size<typename T::value_type>()>(
            window, [&](auto &contiguous, auto completed, auto available) {
                // Keep conversion and strictness policy in the core scalar codec.
                return decode_array_elements(contiguous, value, append, remaining, completed, available);
            });

        resumable_source_access::consume_window(source_, decoder_.reader_.position_, result.completed);
        decoder_.reader_.current_offset_ += result.completed;
        commit();
        return result.status;
    }

    // Borrow through the working cursor and publish the source position only
    // after the shared scalar loop has finished.
    template <typename T> status_code leaf_elements(T &value, appender<T> &append, std::uint64_t &remaining) {
        while (remaining != 0) {
            const auto window = resumable_source_access::borrow_window(source_, decoder_.reader_.position_);
            if (!window)
                return segmented_leaf_elements(value, append, remaining);

            if (window->size() >= resumable_leaf_decode_size<typename T::value_type>()) {
                const auto status = leaf_window(value, append, remaining, *window);
                if (status != status_code::success)
                    return status;
            } else {
                // Only the boundary child needs the chunk-aware reader. It can
                // cross already admitted chunks without suspending the container.
                std::uint64_t one    = 1;
                const auto    status = segmented_leaf_elements(value, append, one);
                remaining -= 1 - one;
                if (status != status_code::success)
                    return status;
            }
        }

        return status_code::success;
    }

    template <typename T>
    status_code indefinite_leaf_elements(T &value, appender<T> &append, std::uint64_t &count, bool &ended, std::uint64_t minimum,
                                         std::uint64_t maximum) {
        while (!ended) {
            const auto  window = resumable_source_access::borrow_window(source_, decoder_.reader_.position_);
            status_code status;
            if (window && window->size() >= resumable_leaf_decode_size<typename T::value_type>()) {
                const auto result = decode_leaf_window<resumable_leaf_decode_size<typename T::value_type>()>(
                    *window, [&](auto &contiguous, auto completed, auto available) {
                        return decode_indefinite_array_elements<true>(contiguous, value, append, count, ended, minimum, maximum, completed,
                                                                      available);
                    });
                resumable_source_access::consume_window(source_, decoder_.reader_.position_, result.completed);
                decoder_.reader_.current_offset_ += result.completed;
                status = result.status;
            } else {
                auto          completed = decoder_.reader_;
                const auto    start     = count;
                number_reader reader{decoder_};
                status           = attempt_decode([&] {
                    return decode_indefinite_array_elements<true>(
                        reader, value, append, count, ended, minimum, maximum, [&] { completed = decoder_.reader_; },
                        [&] { return !window || count == start; });
                });
                decoder_.reader_ = completed;
            }

            commit();
            if (status != status_code::success)
                return status;
        }

        return status_code::success;
    }

    template <bool Indefinite, typename T>
    status_code leaf_map_elements(T &value, appender<T> &append, std::optional<decoded_map_pair<T>> &entry, bool &key_complete,
                                  std::uint64_t &count, bool &ended, std::uint64_t minimum, std::uint64_t maximum) {
        constexpr auto maximum_size =
            resumable_leaf_decode_size<typename T::key_type>() + resumable_leaf_decode_size<typename T::mapped_type>();
        while (!ended && (Indefinite || count != maximum)) {
            const auto  window = resumable_source_access::borrow_window(source_, decoder_.reader_.position_);
            status_code status;
            if (window && window->size() >= maximum_size) {
                const auto result = decode_leaf_window<maximum_size>(*window, [&](auto &contiguous, auto completed, auto available) {
                    return decode_map_elements<Indefinite, true>(contiguous, value, append, entry, key_complete, count, ended, minimum,
                                                                 maximum, completed, available);
                });
                resumable_source_access::consume_window(source_, decoder_.reader_.position_, result.completed);
                decoder_.reader_.current_offset_ += result.completed;
                status = result.status;
            } else {
                auto          completed = decoder_.reader_;
                const auto    start     = count;
                number_reader reader{decoder_};
                status           = attempt_decode([&] {
                    return decode_map_elements<Indefinite, true>(
                        reader, value, append, entry, key_complete, count, ended, minimum, maximum, [&] { completed = decoder_.reader_; },
                        [&] { return !window || count == start; });
                });
                decoder_.reader_ = completed;
            }

            commit();
            if (status != status_code::success)
                return status;
        }

        return status_code::success;
    }

    template <bool Indefinite, typename T>
    resumable<status_code> leaf_map(T &value, appender<T> &append, std::uint64_t minimum, std::uint64_t maximum) {
        std::optional<decoded_map_pair<T>> entry;
        bool                               key_complete{};
        bool                               ended{};
        std::uint64_t                      count{};
        while (!ended && (Indefinite || count != maximum)) {
            const auto status = leaf_map_elements<Indefinite>(value, append, entry, key_complete, count, ended, minimum, maximum);
            if (status != status_code::incomplete)
                co_return status;
            co_await wait();
        }

        co_return status_code::success;
    }

    template <typename T>
    resumable<status_code> container(T &value, std::uint64_t minimum = 0, std::uint64_t maximum = std::numeric_limits<std::uint64_t>::max(),
                                     bool require_indefinite = false) {
        using header_type =
            std::conditional_t<IsTextString<T>, as_text_any,
                               std::conditional_t<IsBinaryString<T>, as_bstr_any, std::conditional_t<IsMap<T>, as_map_any, as_array_any>>>;
        header_type header{};
        auto        status = co_await size_header(header, require_indefinite);
        if (status != status_code::success)
            co_return status;

        if (!header.indefinite && (header.size < minimum || header.size > maximum))
            co_return status_code::size_limit_exceeded;
        if constexpr (IsFixedArray<T>) {
            if (header.indefinite || header.size != value.size())
                co_return status_code::unexpected_group_size;
        }

        if constexpr (IsString<T>) {
            if (destination_is_input(value))
                co_return status_code::input_output_aliasing;
        }

        appender<T> append;

        // The caller owns allocation limits. Appenders opt into element-count
        // reservation; some containers reserve descriptors rather than elements.
        if constexpr (AppendReservable<T> && HasAppendReservation<appender<T>, T>) {
            if (!header.indefinite && header.size != 0)
                append.reserve_for_append(value, header.size);
        }

        if constexpr (IsString<T>) {
            if (!header.indefinite)
                co_return co_await payload(value, header.size, append);
        }

        if constexpr (builtin_leaf_map<T>()) {
            if (header.indefinite)
                co_return co_await leaf_map<true>(value, append, minimum, maximum);
            else
                co_return co_await leaf_map<false>(value, append, 0, header.size);
        }

        if constexpr (builtin_leaf_array<T>()) {
            if (!header.indefinite) {
                auto remaining = header.size;
                while (remaining != 0) {
                    status = leaf_elements(value, append, remaining);
                    if (status != status_code::incomplete)
                        co_return status;
                    co_await wait();
                }

                co_return status_code::success;
            } else {
                std::uint64_t count{};
                bool          ended{};
                while (!ended) {
                    status = indefinite_leaf_elements(value, append, count, ended, minimum, maximum);
                    if (status != status_code::incomplete)
                        co_return status;
                    co_await wait();
                }

                co_return status_code::success;
            }
        }

        std::uint64_t count{};
        while (header.indefinite || count < header.size) {
            if constexpr (IsString<T>) {
                header_type chunk{};
                bool        ended{};
                status = co_await string_chunk_header(chunk, ended);
                if (status != status_code::success)
                    co_return status;
                if (ended)
                    co_return count < minimum ? status_code::size_limit_exceeded : status_code::success;

                if (chunk.size > maximum - count)
                    co_return status_code::size_limit_exceeded;
                if constexpr (AppendReservable<T> && HasGeometricAppendReservation<appender<T>, T>) {
                    if (chunk.size != 0) {
                        if (destination_is_input(value))
                            co_return status_code::input_output_aliasing;
                        append.template reserve_for_append<true>(value, chunk.size);
                    }
                }

                status = co_await payload(value, chunk.size, append);
                count += chunk.size;
            } else {
                if (header.indefinite) {
                    status = co_await available();
                    if (status != status_code::success)
                        co_return status;
                }

                if (header.indefinite && static_cast<std::byte>(*decoder_.reader_.position_) == std::byte{0xff}) {
                    commit_marker();
                    co_return count < minimum ? status_code::size_limit_exceeded : status_code::success;
                }

                if (count == maximum)
                    co_return status_code::size_limit_exceeded;
                if constexpr (IsMap<T>) {
                    auto key    = make_decode_value_for<typename T::key_type>(value);
                    auto mapped = make_decode_value_for<typename T::mapped_type>(value);
                    status      = header.indefinite ? co_await header_item(key) : co_await item(key);
                    if (status != status_code::success)
                        co_return status;
                    if (header.indefinite) {
                        status = co_await available();
                        if (status != status_code::success)
                            co_return status;
                        if (static_cast<std::byte>(*decoder_.reader_.position_) == std::byte{0xff})
                            co_return status_code::malformed_structure;
                    }

                    status = header.indefinite ? co_await header_item(mapped) : co_await item(mapped);
                    if (status == status_code::success)
                        append(value, std::pair{std::move(key), std::move(mapped)});
                } else {
                    auto decoded = make_decode_value_for<typename T::value_type>(value);
                    status       = header.indefinite ? co_await header_item(decoded) : co_await item(decoded);
                    if (status == status_code::success)
                        append(value, std::move(decoded));
                }

                ++count;
            }

            if (status != status_code::success)
                co_return status;
        }

        co_return status_code::success;
    }
};
} // namespace cbor::tags::detail
