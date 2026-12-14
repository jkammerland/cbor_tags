#pragma once

#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/detail/cbor_item_shape.h"
#include "cbor_tags/detail/cbor_resumable_concepts.h"
#include "cbor_tags/detail/cbor_resumable_control.h"
#include "cbor_tags/detail/cbor_resumable_leaf.h"
#include "cbor_tags/detail/cbor_resumable_retry.h"
#include "cbor_tags/detail/cbor_resumable_source.h"

#include <algorithm>
#include <limits>
#include <tuple>
#include <vector>

namespace cbor::tags::detail {

#if defined(__clang__) && defined(_MSC_VER) && __clang_major__ <= 22
// Call only while handling an active exception. Keep exception-object access
// outside callers that affected Windows Clang versions inline into a coroutine.
__declspec(noinline) inline status_code resumable_encode_exception_status() noexcept {
    try {
        throw;
    } catch (const encode_status_exception &error) { return error.status; } catch (...) {
        return resumable_exception_status();
    }
}
#endif

template <typename T> inline constexpr bool    resumable_encode_wrap_array                      = false;
template <typename... T> inline constexpr bool resumable_encode_wrap_array<wrap_as_array<T...>> = true;

// Only exact bounded built-in adapters need the empty-header preflight.
template <typename Source> inline constexpr bool  resumable_bounded_output_buffer                         = false;
template <typename Storage> inline constexpr bool resumable_bounded_output_buffer<output_buffer<Storage>> = !GrowableOutputStorage<Storage>;

// The bounded leaf loop shares the ordinary encoder's cursor. Only its unsigned
// primitive path needs forced inlining and one completed-position publication.
template <typename Options> struct resumable_leaf_encoder : encoder<std::span<std::byte>, Options> {
    using base_type = encoder<std::span<std::byte>, Options>;
    using base_type::base_type;
    using base_type::encode;

  private:
    struct unsigned_appender {
        appender<std::span<std::byte>> &target;

        constexpr void operator()(std::span<std::byte> &output, std::byte value) { target(output, value); }

        template <typename... Bytes> constexpr void multi_append(std::span<std::byte> &output, Bytes... values) {
            static_assert(sizeof...(Bytes) > 1 && ((sizeof(Bytes) == 1) && ...));
            target.ensure_capacity(output, sizeof...(Bytes));

            auto *const destination = output.data() + target.head_;
            std::size_t index{};
            ((destination[index++] = values), ...);
            target.head_ += sizeof...(Bytes);
        }
    };

  public:
    template <IsUnsigned T>
#if defined(__GNUC__) || defined(__clang__)
    [[gnu::always_inline]]
#endif
    constexpr void encode(T value) {
        unsigned_appender output{this->appender_};
        append_cbor_major_argument(output, this->data_, value, std::byte{});
    }
};

template <typename Source, typename Options, template <typename> typename... Codecs>
class resumable_encode_context : public resumable_codec_mixin<Codecs<resumable_encode_context<Source, Options, Codecs...>>>... {
    using self_type    = resumable_encode_context;
    using encoder_type = cbor::tags::encoder<Source, Options, cbor_header_encoder, cbor_indefinite_encoder, cbor_optional_encoder,
                                             cbor_variant_encoder, Codecs...>;
    using mixins       = std::tuple<Codecs<self_type>...>;

    Source         &source_;
    resume_control &control_;
    encoder_type    encoder_;

    friend struct resumable_context_access;

  public:
    using resumable_codec_mixin<Codecs<self_type>>::resumable_encode...;
    using resumable_codec_mixin<Codecs<self_type>>::resumable_transcode...;

    using source_type                           = Source;
    using options                               = Options;
    static constexpr resume_state waiting_state = resume_state::need_output;

    resumable_encode_context(Source &source, resume_control &control) : source_(source), control_(control), encoder_(source) {
        // What is in the buffer by now is somebody else's, an ordinary
        // encoder's say. A retry of this operation goes back to here, not over it
        source_.commit();
    }

    // Hooks compose values through operator() or retry a complete codec call.
    template <typename... T> resumable<status_code> operator()(T &&...value) {
        return arguments(std::tuple<T...>{std::forward<T>(value)...});
    }

    // A complete normal call is the retry boundary, including nested customizations.
    // Its writes stay tentative until the whole call succeeds.
    template <typename T> resumable<status_code> retry(T &value) {
        static_assert(resumable_encode_retry_allowed<encoder_type, T, Codecs<encoder_type>...>(),
                      "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in");
        return attempt([this, &value] {
            const auto result = encoder_(value);
            return result ? status_code::success : result.error();
        });
    }

  private:
    // Other library code uses these through resumable_context_access
    Source     &source() noexcept { return source_; }
    std::size_t offset() const { return source_.committed_position().offset(); }
    auto        remaining_output() const { return source_.remaining_output(); }
    auto        wait() noexcept { return control_.wait(); }
    void        commit() { source_.commit(); }
    void        rollback() { source_.restore(source_.committed_position()); }

    // Payload chunks commit independently, so a long string never has to fit in
    // one output window. Contiguous ranges keep the source's bulk-write path.
    template <typename Range> resumable<status_code> payload(Range &value) {
        if constexpr (std::ranges::contiguous_range<Range> && std::ranges::sized_range<Range>) {
            auto       bytes  = as_byte_span(value);
            const auto status = drain_payload_bytes(bytes);
            if (status != status_code::incomplete)
                return status;
            return await_payload_bytes(bytes);
        } else {
            auto                     current = std::ranges::begin(value);
            auto                     last    = std::ranges::end(value);
            std::optional<std::byte> pending;
            const auto               status = drain_payload_range(current, last, pending);
            if (status != status_code::incomplete)
                return status;
            return await_payload_range(std::move(current), std::move(last), pending);
        }
    }

    status_code drain_payload_bytes(std::span<const std::byte> &bytes) {
        if (bytes.empty())
            return status_code::success;

        // The source owns traversal across its available chunks. A short
        // write commits that payload prefix and requests the next resumption.
        std::size_t count;
        try {
            count = source_.write(bytes);
#if defined(__clang__) && defined(_MSC_VER) && __clang_major__ <= 22
        } catch (...) {
            rollback();
            return resumable_encode_exception_status();
#else
        } catch (const encode_status_exception &error) {
            rollback();
            return error.status;
        } catch (...) {
            rollback();
            return resumable_exception_status();
#endif
        }
        assert(count <= bytes.size());
        if (count != 0) {
            commit();
            bytes = bytes.subspan(count);
        }
        return bytes.empty() ? status_code::success : status_code::incomplete;
    }

    // The continuation owns its remaining span or iterators. Their underlying
    // range and element lifetime requirements remain unchanged.
    resumable<status_code> await_payload_bytes(std::span<const std::byte> bytes) {
        for (;;) {
            co_await wait();
            const auto status = drain_payload_bytes(bytes);
            if (status != status_code::incomplete)
                co_return status;
        }
    }

    template <typename Iterator, typename Sentinel>
    status_code drain_payload_range(Iterator &current, const Sentinel &last, std::optional<std::byte> &pending) {
        while (current != last) {
            // A single-pass proxy is observed once, including when its output
            // byte needs another window before it can be committed.
            if (!pending)
                pending = static_cast<std::byte>(*current);
            auto write = [this, &pending] {
                encoder_.appender_(source_, *pending);
                return status_code::success;
            };
            const auto status = write_once(write);
            if (status != status_code::success)
                return status;
            pending.reset();
            ++current;
        }
        return status_code::success;
    }

    template <typename Iterator, typename Sentinel>
    resumable<status_code> await_payload_range(Iterator current, Sentinel last, std::optional<std::byte> pending) {
        for (;;) {
            co_await wait();
            const auto status = drain_payload_range(current, last, pending);
            if (status != status_code::incomplete)
                co_return status;
        }
    }

    template <typename Write> status_code write_once(Write &write) {
        status_code status;
        try {
            status = write();
#if defined(__clang__) && defined(_MSC_VER) && __clang_major__ <= 22
        } catch (...) {
            status = resumable_encode_exception_status();
#else
        } catch (const encode_status_exception &error) { status = error.status; } catch (...) {
            status = resumable_exception_status();
#endif
        }

        if (status == status_code::success)
            commit();
        else
            rollback();
        return status;
    }

    // Keep the common completed call inline; only an incomplete call needs a frame.
    template <typename Write> resumable<status_code> attempt(Write write) {
        const auto status = write_once(write);
        if (status != status_code::incomplete)
            return status;
        return await_retry(std::move(write));
    }

    template <typename Write> resumable<status_code> await_retry(Write write) {
        for (;;) {
            co_await wait();
            const auto status = write_once(write);
            if (status != status_code::incomplete)
                co_return status;
        }
    }

    resumable<status_code> header(std::uint64_t size, std::byte major) {
        return attempt([this, size, major] {
            // A bounded empty adapter cannot write even the first header byte.
            // Growable and custom output buffers retain their ordinary write path.
            if constexpr (resumable_bounded_output_buffer<Source>) {
                if (const auto window = source_.borrow_window(); window && window->empty())
                    return status_code::incomplete;
            }

            encoder_.encode_major_and_size(size, major);
            return status_code::success;
        });
    }

    resumable<status_code> byte(std::byte value) {
        return attempt([this, value] {
            encoder_.appender_(source_, value);
            return status_code::success;
        });
    }

    template <typename T> static consteval bool observers_declared() {
        return ((!RetryEncodeObserver<Codecs<encoder_type>> || resumable_retry_declared<T, Codecs<encoder_type>, true>()) && ...);
    }

    // Numeric metadata goes straight to the tag writer, including its observers.
    // Only explicit tag wrappers participate in ordinary overload resolution.
    template <typename Tag> resumable<status_code> metadata_tag(Tag tag) {
        static_assert(observers_declared<Tag>(),
                      "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in");
        return attempt([this, number = static_cast<std::uint64_t>(tag)] {
            encoder_.encode_tag_argument(number);
            return status_code::success;
        });
    }

    template <typename T> static consteval bool has_rvalue_codec() {
        return (resumable_codec_encodes_rvalue<encoder_type, T, Codecs<encoder_type>>() || ...);
    }

    // The calling frame owns this argument across each retry. A declared
    // rvalue overload is responsible for preserving it on incomplete output.
    template <typename T> resumable<status_code> retry_temporary(T &value) {
        static_assert(resumable_rvalue_encode_retry_allowed<encoder_type, T, Codecs<encoder_type>...>() && observers_declared<T>(),
                      "retrying an encode customization requires a resumable hook or resumable_retry_traits encode opt-in");
        return attempt([this, &value] {
            const auto result = encoder_(std::move(value));
            return result ? status_code::success : result.error();
        });
    }

    template <typename Tuple> resumable<status_code> arguments(Tuple values) { co_return co_await arguments_at(values); }

    template <std::size_t I = 0, typename Tuple> resumable<status_code> arguments_at(Tuple &values) {
        if constexpr (I < std::tuple_size_v<Tuple>) {
            // The tuple owns temporaries. Its lvalue access must not make
            // them eligible for an ordinary mutable-reference overload.
            constexpr bool temporary = !std::is_lvalue_reference_v<std::tuple_element_t<I, Tuple>>;
            auto           current   = item<temporary>(std::get<I>(values));
            if (!current.done())
                return await_arguments<I>(values, std::move(current));
            const auto status = current.result();
            if (status != status_code::success)
                return status;
            return arguments_at<I + 1>(values);
        } else
            return status_code::success;
    }

    // Ready primitive fields sequence without allocating their own coroutine frames.
    template <std::size_t I, typename Tuple> resumable<status_code> await_arguments(Tuple &values, resumable<status_code> current) {
        const auto status = co_await std::move(current);
        if (status != status_code::success)
            co_return status;
        co_return co_await arguments_at<I + 1>(values);
    }

    template <typename T, std::size_t I = 0> static consteval bool has_mixin() {
        if constexpr (I == sizeof...(Codecs))
            return false;
        else if constexpr (HasDirectResumableEncodeMixin<std::tuple_element_t<I, mixins>, T> ||
                           HasDirectResumableTranscodeMixin<std::tuple_element_t<I, mixins>, T>)
            return true;
        else
            return has_mixin<T, I + 1>();
    }

    template <typename T> resumable<status_code> mixin(T &value) {
        // Resolve all installed overloads together, independently of pack order.
        if constexpr ((HasDirectResumableEncodeMixin<Codecs<self_type>, T> || ...))
            return this->resumable_encode(value);
        else
            return this->resumable_transcode(value);
    }

    enum class explicit_hook_type { none, encode_method, transcode_method, encode_free_function, transcode_free_function };

    template <typename T> static consteval explicit_hook_type explicit_hook_kind() {
        if constexpr (HasResumableEncodeMethod<self_type, T>)
            return explicit_hook_type::encode_method;
        else if constexpr (HasResumableTranscodeMethod<self_type, T>)
            return explicit_hook_type::transcode_method;
        else if constexpr (HasResumableEncodeFreeFunction<self_type, T>)
            return explicit_hook_type::encode_free_function;
        else if constexpr (HasResumableTranscodeFreeFunction<self_type, T>)
            return explicit_hook_type::transcode_free_function;
        else
            return explicit_hook_type::none;
    }

    template <explicit_hook_type Kind, typename T> resumable<status_code> explicit_hook(T &value) {
        // Member and ADL hooks keep the ordinary class metadata tag convention.
        // Mixin hooks implement complete items and manage their own tags.
        if constexpr (IsClassWithTagOverload<std::remove_cvref_t<T>>) {
            auto        tag = get_major_6_tag_from_class(value);
            status_code status;
            if constexpr (is_customization_tag_wrapper_v<std::remove_cvref_t<decltype(tag)>>)
                status = co_await retry_temporary(tag);
            else
                status = co_await metadata_tag(dynamic_tag<std::uint64_t>{static_cast<std::uint64_t>(std::move(tag))});
            if (status != status_code::success)
                co_return status;
        }

        if constexpr (Kind == explicit_hook_type::encode_method)
            co_return co_await Access::resumable_encode(*this, value);
        else if constexpr (Kind == explicit_hook_type::transcode_method)
            co_return co_await Access::resumable_transcode(*this, value);
        else if constexpr (Kind == explicit_hook_type::encode_free_function) {
            using adl_call::resumable_encode;
            co_return co_await resumable_encode(*this, value);
        } else {
            using adl_call::resumable_transcode;
            co_return co_await resumable_transcode(*this, value);
        }
    }

    template <typename T> static consteval bool hooked() { return explicit_hook_kind<T>() != explicit_hook_type::none || has_mixin<T>(); }

    // A hook that only takes a mutable value is skipped for a const one, and
    // the bytes would then depend on how the caller passed it. Mixins go
    // first, so one of those must not leave a const value to the type's own hook.
    // Only a const value asks. A hook can take whatever it is given, and its
    // body need not compile for a const value it never gets.
    template <typename T> static consteval bool const_value_skips_hook() {
        using U = std::remove_cv_t<T>;
        if constexpr (!std::is_const_v<T>)
            return false;
        else
            return (has_mixin<U>() && !has_mixin<T>()) || (hooked<U>() && !hooked<T>());
    }

    // The type has a hook that nothing calls, however the value is passed.
    // One that runs for a mutable value answers that before a const one is tried.
    template <typename U> static consteval bool has_uncalled_hook() {
        if constexpr (hooked<U>())
            return false;
        else
            return !hooked<const U>() && HasMismatchedResumableEncodeHook<self_type, U>;
    }

    // The type's own hook would run, and an installed codec has an ordinary
    // encode for the type. Only looks at the codecs when it has to, a hook must
    // not make their ordinary overloads instantiate. A value that isn't const
    // also asks for an encode that only takes a mutable one.
    template <typename T, bool Temporary> static consteval bool own_hook_beats_codec() {
        using U = std::remove_cvref_t<T>;
        if constexpr (has_mixin<T>() || explicit_hook_kind<T>() == explicit_hook_type::none)
            return false;
        else if constexpr (Temporary)
            return has_rvalue_codec<T>();
        else if constexpr (std::is_const_v<T>)
            return codec_encodes<const U>();
        else
            return codec_encodes<const U>() || codec_encodes<U>();
    }

    // V is the value the way an encode would get it, const U or U
    template <typename V> static consteval bool codec_encodes() {
        return codec_payload_mixin_customization<encoder_type>::template accepts<V &>() || any_plain_codec_encodes<V>();
    }

    template <typename V> static consteval bool any_plain_codec_encodes() {
        return (plain_codec_encodes<V, Codecs<encoder_type>>() || ...);
    }

    // A mixin without the codec base. accepts() skips those, and an ordinary
    // encoder calls their encode all the same. One with the base isn't asked
    // anything here, asking it directly can be an error inside its encode.
    template <typename V, typename Codec> static consteval bool plain_codec_encodes() {
        if constexpr (std::is_base_of_v<cbor::tags::codec::encoder_base<encoder_type>, Codec>)
            return false;
        else
            return codec_encode_selected<V, Codec>();
    }

    // The probe pulls encode in by name, so first see that the mixin has one
    // for this value.
    template <typename V, typename Codec> static consteval bool codec_encode_selected() {
        if constexpr (RetryEncodeDirect<Codec, V>)
            return codec_payload_mixin_customization<encoder_type>::template codec_overload_selected<V &, Codec>();
        else
            return false;
    }

    // item() gives these to the ordinary encoder whole and writes everything
    // else piece by piece. Same order as item(), explicit ordinary
    // customizations come first
    template <typename T> static consteval bool written_in_one_piece() {
        using U = std::remove_cvref_t<T>;

        // retry() passes an lvalue. A mutable codec can override structural encoding.
        if constexpr (IsClassWithEncodingOverload<encoder_type, U> ||
                      codec_payload_mixin_customization<encoder_type>::template accepts<T &>())
            return true;
        else if constexpr (IsAnyBoundedSizeWrapper<U> || IsIndefiniteWrapper<U> || resumable_encode_wrap_array<U> ||
                           (CBOR_TAGS_HAS_NAMED_REFLECTION && IsNamedMapWrapper<U>))
            return false;
        else
            return is_static_tag_t<U>::value || is_dynamic_tag_t<U> || IsAnyHeader<U> ||
                   !(IsArrayRangeWrapper<U> || IsMapRangeWrapper<U> || IsStringRangeWrapper<U> || IsEncodedItemView<U> || IsString<U> ||
                     IsMap<U> || IsArray<U> || IsOptional<U> || IsVariant<U> || IsTaggedTuple<U> || IsUntaggedTuple<U> || IsAggregate<U>);
    }

    // The value is written piece by piece, and an ordinary encoder would give
    // it to a mixin without the codec base. Nobody asks that mixin here, so
    // the same value would get different bytes.
    template <typename T, bool Temporary> static consteval bool plain_codec_skipped() {
        using U = std::remove_cvref_t<T>;
        // A hook must not instantiate the ordinary overloads.
        if constexpr (hooked<T>()) {
            return false;
        } else {
            using ordinary_argument = std::conditional_t<Temporary, const T, T>;
            if constexpr (written_in_one_piece<ordinary_argument>())
                return false;
            else if constexpr (Temporary)
                return ((!std::is_base_of_v<codec::encoder_base<encoder_type>, Codecs<encoder_type>> &&
                         resumable_codec_encodes_rvalue<encoder_type, T, Codecs<encoder_type>>()) ||
                        ...);
            else if constexpr (std::is_const_v<T>)
                return any_plain_codec_encodes<const U>();
            else
                return any_plain_codec_encodes<const U>() || any_plain_codec_encodes<U>();
        }
    }

    template <bool Temporary = false, typename T> resumable<status_code> item(T &value) {
        using U                 = std::remove_cvref_t<T>;
        using ordinary_argument = std::conditional_t<Temporary, const T, T>;
        static_assert(!const_value_skips_hook<T>(),
                      "this type's resumable hook only takes a mutable value and would be skipped for a const one, "
                      "add a hook that takes it as const or pass it mutable");
        static_assert(!has_uncalled_hook<U>(),
                      "this type has a resumable encode hook that is never called, an encode member must be const, and every "
                      "hook takes the value as an lvalue and returns resumable<status_code>");

        // Installed codecs first, like the ordinary encoder. One that only has an
        // ordinary encode for the type would lose to the type's own hook here
        // and win there, so the same value would get different bytes.
        constexpr auto hook = explicit_hook_kind<T>();
        static_assert(!own_hook_beats_codec<T, Temporary>(),
                      "an installed codec defines encode for this type and has no resumable hook, so the type's own hook "
                      "would run here and the codec in an ordinary encoder, give the codec a resumable_encode too");
        static_assert(!plain_codec_skipped<T, Temporary>(),
                      "an installed codec without the codec base defines encode for this type, an ordinary encoder would "
                      "call it and this one writes the value itself, derive the codec from cbor::tags::codec::encoder_base<Self>");

        if constexpr (has_mixin<T>())
            return mixin(value);
        else if constexpr (hook != explicit_hook_type::none)
            return explicit_hook<hook>(value);
        else if constexpr (Temporary && has_rvalue_codec<T>())
            return retry_temporary(value);
        else if constexpr (written_in_one_piece<ordinary_argument>())
            return retry(static_cast<ordinary_argument &>(value));
        else if constexpr (IsAnyBoundedSizeWrapper<U>) {
            if constexpr (IsBoundedSizeWrapper<U>)
                return bounded(value.value(), U::min_size, U::max_size);
            else
                return bounded(value.value(), value.min_size(), value.max_size());
        } else if constexpr (IsIndefiniteWrapper<U>)
            return indefinite(value.value_);
        else if constexpr (resumable_encode_wrap_array<U>)
            return group<true>(tuple_references(value.values_));
#if CBOR_TAGS_HAS_NAMED_REFLECTION
        else if constexpr (IsNamedMapWrapper<U>)
            return named_map(value.value_);
#endif
        else if constexpr (IsArrayRangeWrapper<U>)
            return container<false, true>(value.range_);
        else if constexpr (IsMapRangeWrapper<U>)
            return container<true, true>(value.range_);
        else if constexpr (IsStringRangeWrapper<U>)
            return string_range(value.range_, value.chunk_size_, IsBstrRangeWrapper<U> ? std::byte{0x40} : std::byte{0x60});
        else if constexpr (IsEncodedItemView<U>)
            return raw_view(value);
        else if constexpr (IsString<U>)
            return string(value);
        else if constexpr (IsMap<U>)
            return container<true>(value);
        else if constexpr (IsArray<U>)
            return container<false>(value);
        else if constexpr (IsOptional<U>)
            return optional(value);
        else if constexpr (IsVariant<U>)
            return variant(value);
        else if constexpr (IsTaggedTuple<U> || IsUntaggedTuple<U>)
            return tuple(value);
        else
            return aggregate(value);
    }

    template <typename Tuple> static auto tuple_references(Tuple &value) {
        return std::apply([](auto &...field) { return std::tie(field...); }, value);
    }

    template <bool Force = false, typename Tuple> resumable<status_code> group(Tuple values) {
        constexpr auto count = std::tuple_size_v<Tuple>;
        if constexpr (Force || (count > 1 && Options::wrap_groups)) {
            // Implicit groups encode an as_array temporary. The explicit
            // wrap_as_array adapter writes the header directly.
            status_code status;
            if constexpr (!Force && has_rvalue_codec<as_array>()) {
                as_array opening{count};
                status = co_await retry_temporary(opening);
            } else {
                status = co_await header(count, std::byte{0x80});
            }
            if (status != status_code::success)
                co_return status;
        }

        // Ordinary groups bind each field as const, even for tuples of references.
        auto fields = std::apply([](const auto &...field) { return std::tie(field...); }, values);
        co_return co_await arguments_at(fields);
    }

    template <typename T> resumable<status_code> tuple(T &value) {
        if constexpr (IsTaggedTuple<std::remove_cvref_t<T>>)
            return tagged_tuple(value);
        else
            return group(tuple_references(value));
    }

    template <typename T> resumable<status_code> tagged_tuple(T &value) {
        const auto status = co_await retry(std::get<0>(std::as_const(value)));
        if (status != status_code::success)
            co_return status;
        co_return co_await group(tuple_tail(value));
    }

    template <typename T> resumable<status_code> aggregate(T &value) {
        using U = std::remove_cvref_t<T>;
        if constexpr (HasInlineTag<U> || IsTag<U>)
            return tagged_aggregate(value);
        else
            return group(to_tuple(value));
    }

    template <typename T> resumable<status_code> tagged_aggregate(T &value) {
        using U     = std::remove_cvref_t<T>;
        auto values = to_tuple(value);
        if constexpr (HasInlineTag<U>) {
            const auto status = co_await metadata_tag(static_tag<U::cbor_tag>{});
            if (status != status_code::success)
                co_return status;
        } else if constexpr (IsTag<U>) {
            const auto status = co_await metadata_tag(std::get<0>(values));
            if (status != status_code::success)
                co_return status;
        }
        if constexpr (!HasInlineTag<U> && IsTag<U>)
            co_return co_await group(tuple_tail(values));
        else
            co_return co_await group(std::move(values));
    }

#if CBOR_TAGS_HAS_NAMED_REFLECTION
    // Named maps resume per entry, like positional records. The rules mirror
    // the ordinary encode_named_map.
    template <typename Object> resumable<status_code> named_map(Object &object) {
        using object_type = std::remove_cvref_t<Object>;
        static_assert(named_fixed_member_keys_are_unique<object_type>(),
                      "as_named_map fixed field names must be unique after flattening as_named_group members");
        static_assert(named_flattened_extension_count<object_type>() <= 1U,
                      "as_named_map may contain at most one as_named_extension field after flattening as_named_group members");

        // The ordinary encoder finds a shadowing extension key midway through
        // the map. Check them all first, so a rejected map writes nothing.
        if (named_extension_shadows<object_type>(object))
            co_return status_code::error;

        const auto status = co_await header(named_map_pair_count(object), std::byte{0xa0});
        if (status != status_code::success)
            co_return status;
        co_return co_await named_entries<object_type>(object);
    }

    template <typename Root, std::size_t I = 0, typename Object> resumable<status_code> named_entries(Object &object) {
        if constexpr (I == aggregate_member_count<std::remove_cvref_t<Object>>())
            return status_code::success;
        else
            return named_entries_from<Root, I>(object);
    }

    template <typename Root, std::size_t I, typename Object> resumable<status_code> named_entries_from(Object &object) {
        const auto status = co_await named_entry<Root, I>(object);
        if (status != status_code::success)
            co_return status;
        co_return co_await named_entries<Root, I + 1>(object);
    }

    template <typename Root, std::size_t I, typename Object> resumable<status_code> named_entry(Object &object) {
        using object_type = std::remove_cvref_t<Object>;
        auto  fields      = to_tuple(object);
        auto &field       = std::get<I>(fields);
        using field_type  = std::remove_cvref_t<decltype(field)>;

        if constexpr (IsNamedGroupWrapper<field_type>)
            return named_entries<Root>(field.value_);
        else if constexpr (IsNamedExtensionWrapper<field_type>)
            return named_extension_entries(field.value_);
        else if constexpr (IsOptional<field_type>) {
            // An empty optional is left out of the map.
            if (!field.has_value())
                return status_code::success;
            return named_pair<object_type, I>(*field);
        } else
            return named_pair<object_type, I>(field);
    }

    template <typename Object, std::size_t I, typename Value> resumable<status_code> named_pair(const Value &value) {
        // The ordinary encoder passes each generated field name as a temporary.
        std::string_view key    = aggregate_member_name<Object, I>();
        const auto       status = co_await item<true>(key);
        if (status != status_code::success)
            co_return status;
        co_return co_await item(value);
    }

    template <typename Map> resumable<status_code> named_extension_entries(Map &map) {
        for (const auto &entry : map) {
            auto status = co_await item(pair_first(entry));
            if (status != status_code::success)
                co_return status;
            status = co_await item(pair_second(entry));
            if (status != status_code::success)
                co_return status;
        }
        co_return status_code::success;
    }

    template <typename Root, typename Object> static bool named_extension_shadows(const Object &object) {
        return [&]<std::size_t... I>(std::index_sequence<I...>) {
            return (named_member_shadows<Root, I>(object) || ...);
        }(std::make_index_sequence<aggregate_member_count<std::remove_cvref_t<Object>>()>{});
    }

    template <typename Root, std::size_t I, typename Object> static bool named_member_shadows(const Object &object) {
        const auto  fields = to_tuple(object);
        const auto &field  = std::get<I>(fields);
        using field_type   = std::remove_cvref_t<decltype(field)>;

        if constexpr (IsNamedGroupWrapper<field_type>)
            return named_extension_shadows<Root>(field.value_);
        else if constexpr (IsNamedExtensionWrapper<field_type>) {
            using extension_type = named_extension_value_t<field_type>;
            static_assert(IsMap<extension_type> && IsTextString<typename extension_type::key_type>,
                          "as_named_extension requires a map with text-string keys");
            static_assert(std::constructible_from<std::string_view, const typename extension_type::key_type &>,
                          "as_named_extension key type must be convertible to std::string_view");
            for (const auto &entry : field.value_) {
                if (named_key_matches_fixed_member<Root>(std::string_view{pair_first(entry)}))
                    return true;
            }
            return false;
        } else
            return false;
    }
#endif

    template <typename T> resumable<status_code> optional(const T &value) {
        if (value.has_value())
            return item(*value);
        // Like cbor_optional_encoder, write the null marker directly.
        return byte(std::byte{0xf6});
    }

    template <typename T> resumable<status_code> variant(const T &value) {
        return variant_visit([this](const auto &alternative) { return this->item(alternative); }, value);
    }

    template <typename T> resumable<status_code> bounded(T &value, std::size_t minimum, std::size_t maximum) {
        auto &&range = [&]() -> decltype(auto) {
            if constexpr (IsIndefiniteWrapper<T>)
                return (value.value_);
            else if constexpr (ExplicitRangeWrapperReference<T>)
                return (value.range_);
            else
                return (value);
        }();
        static_assert(std::ranges::sized_range<decltype(range)>, "bounded encoding requires a sized range");
        const auto size = std::ranges::size(range);
        if (std::cmp_greater(size, std::numeric_limits<std::uint64_t>::max()) ||
            bounded_size_status(static_cast<std::uint64_t>(size), minimum, maximum) != status_code::success)
            return status_code::size_limit_exceeded;

        // Only explicit range adapters forward the mutable range.
        if constexpr (ExplicitRangeWrapperReference<T>)
            return item(value);
        else
            return item(std::as_const(value));
    }

    template <typename T> resumable<status_code> string(T &value) {
        const auto status = co_await header(value.size(), get_major_3_bit_tag<std::remove_cvref_t<T>>());
        if (status != status_code::success)
            co_return status;
        co_return co_await payload(value);
    }

    template <typename T> resumable<status_code> raw_view(T &value) {
        auto bytes = value.bytes();
        co_return co_await payload(bytes);
    }

    // One codec at a time. With the pack expanded in the requires' own parameter
    // list MSVC makes an error of a codec that has no encode for the element
    template <typename Codec, typename Element> static consteval bool codec_encodes() {
        return requires(Codec &codec, Element &item) { codec.encode(item); };
    }

    template <typename Reference, typename Value> static consteval bool builtin_leaf_reference() {
        using reference = Reference;
        using element   = std::remove_reference_t<reference>;
        using value     = std::remove_cv_t<element>;
        if constexpr (!resumable_builtin_leaf<value> || !std::is_lvalue_reference_v<reference> || !std::same_as<value, Value>) {
            return false;
        } else {
            if constexpr (hooked<element>() || const_value_skips_hook<element>()) {
                // A bypassed ordinary overload may have a deduced return type whose
                // body is intentionally invalid for this context. Do not probe it.
                // A const element that would skip a hook goes to item() too, which refuses it.
                return false;
            } else {
                // Include mutable-only codec overloads, even though the ordinary
                // array loop itself binds every source element as const.
                constexpr bool codec_override = (codec_encodes<Codecs<encoder_type>, element>() || ...);
                return !codec_override && !codec_payload_has_customization<encoder_type, value, payload_decode_context::direct>();
            }
        }
    }

    template <typename Range> static consteval bool has_builtin_leaf_elements() {
        return builtin_leaf_reference<std::ranges::range_reference_t<Range>, std::ranges::range_value_t<Range>>();
    }

    template <typename Range> static consteval bool has_builtin_leaf_pairs() {
        using reference = std::ranges::range_reference_t<Range>;
        if constexpr (!std::is_lvalue_reference_v<reference> || !IsPairLike<reference> ||
                      !std::same_as<std::remove_cvref_t<reference>, std::ranges::range_value_t<Range>>) {
            return false;
        } else {
            using key    = decltype(pair_first(std::declval<reference>()));
            using mapped = decltype(pair_second(std::declval<reference>()));
            return builtin_leaf_reference<key, std::remove_cvref_t<key>>() && builtin_leaf_reference<mapped, std::remove_cvref_t<mapped>>();
        }
    }

    template <typename Iterator, typename Sentinel, typename Available = encode_elements_available>
    status_code segmented_leaf_elements(Iterator &current, const Sentinel &last, Available available = {}) {
        auto        completed = source_.position();
        status_code status;
        try {
            encode_array_elements(encoder_, current, last, [&] { completed = source_.position(); }, available);
            status = status_code::success;
#if defined(__clang__) && defined(_MSC_VER) && __clang_major__ <= 22
        } catch (...) {
            status = resumable_encode_exception_status();
#else
        } catch (const encode_status_exception &error) { status = error.status; } catch (...) {
            status = resumable_exception_status();
#endif
        }

        // Keep successfully encoded children, and retry only the unfinished
        // element. The shared loop leaves its iterator on that element.
        source_.restore(completed);
        commit();
        return status;
    }

    template <typename Iterator, typename Sentinel>
    status_code leaf_window(Iterator &current, const Sentinel &last, std::span<std::byte> window) {
        resumable_leaf_encoder<Options> contiguous(window);
        constexpr auto                  maximum_size = resumable_leaf_encode_size<std::iter_value_t<Iterator>>();
        // A local boundary cannot be changed by writes through the output span.
        const auto window_last = last;
        assert(window.size() >= maximum_size);
        const auto  last_start = window.size() - maximum_size;
        status_code status;
        auto        encode_window = [&](Iterator &position) {
            try {
                // Capacity for the native type's largest representation guarantees
                // that the ordinary primitive finishes without a partial write.
                encode_array_elements(contiguous, position, window_last, encoded_element_complete{},
                                      [&] { return contiguous.appender_.head_ <= last_start; });
                return status_code::success;
            } catch (const encode_status_exception &error) { return error.status; } catch (...) {
                return resumable_exception_status();
            }
        };

        // Keep the inner loop's iterator local so output stores cannot force
        // repeated reloads of a caller-owned cursor. Publish progress once.
        if constexpr (std::is_nothrow_copy_constructible_v<Iterator> && std::is_nothrow_copy_assignable_v<Iterator>) {
            auto position = current;
            status        = encode_window(position);
            current       = position;
        } else {
            status = encode_window(current);
        }

        resumable_source_access::consume_window(source_, contiguous.appender_.head_);
        commit();
        return status;
    }

    template <typename Iterator, typename Sentinel> status_code leaf_elements(Iterator &current, const Sentinel &last) {
        constexpr auto maximum_size = resumable_leaf_encode_size<std::iter_value_t<Iterator>>();
        while (current != last) {
            const auto window = resumable_source_access::borrow_window(source_);
            if (!window)
                return segmented_leaf_elements(current, last);

            status_code status;
            if (window->size() >= maximum_size) {
                status = leaf_window(current, last, *window);
            } else {
                // Only the boundary child needs the chunk-aware writer. It can
                // cross already supplied chunks before returning to the span loop.
                status = segmented_leaf_elements(current, last, [first = true]() mutable { return std::exchange(first, false); });
            }
            if (status != status_code::success)
                return status;
        }
        return status_code::success;
    }

    template <typename Iterator, typename Sentinel>
    status_code leaf_map_elements(Iterator &current, const Sentinel &last, bool &key_complete) {
        constexpr auto maximum_size = resumable_leaf_encode_size<std::remove_cvref_t<decltype(pair_first(*current))>>() +
                                      resumable_leaf_encode_size<std::remove_cvref_t<decltype(pair_second(*current))>>();
        while (current != last) {
            const auto  window = resumable_source_access::borrow_window(source_);
            status_code status = status_code::success;
            if (window && window->size() >= maximum_size) {
                auto                            bytes = *window;
                resumable_leaf_encoder<Options> contiguous(bytes);
                std::size_t                     completed{};
                try {
                    encode_map_elements(
                        contiguous, current, last, key_complete, [&] { completed = contiguous.appender_.head_; },
                        [&] { return window->size() - contiguous.appender_.head_ >= maximum_size; });
                } catch (const encode_status_exception &error) { status = error.status; } catch (...) {
                    status = resumable_exception_status();
                }
                resumable_source_access::consume_window(source_, completed);
            } else {
                auto completed = source_.position();
                try {
                    encode_map_elements(
                        encoder_, current, last, key_complete, [&] { completed = source_.position(); },
                        [&, first = true]() mutable { return !window || std::exchange(first, false); });
                } catch (const encode_status_exception &error) { status = error.status; } catch (...) {
                    status = resumable_exception_status();
                }
                source_.restore(completed);
            }
            commit();
            if (status != status_code::success)
                return status;
        }
        return status_code::success;
    }

    template <bool Map, bool ExplicitRange = false, typename Range>
    resumable<status_code> container(Range &range, bool force_indefinite = false) {
        constexpr auto major      = Map ? std::byte{0xa0} : std::byte{0x80};
        const bool     indefinite = force_indefinite || !std::ranges::sized_range<Range>;
        status_code    status;
        if constexpr (std::ranges::sized_range<Range>) {
#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ == 12
            // GCC 12 can destroy a conditional coroutine temporary twice after
            // suspension. Give the header operation a named owner before awaiting.
            auto opening = indefinite ? byte(major | std::byte{0x1f}) : header(std::ranges::size(range), major);
            status       = co_await std::move(opening);
#else
            status = co_await (indefinite ? byte(major | std::byte{0x1f}) : header(std::ranges::size(range), major));
#endif
        } else
            status = co_await byte(major | std::byte{0x1f});
        if (status != status_code::success)
            co_return status;

        if constexpr (Map && has_builtin_leaf_pairs<Range>()) {
            auto       current = std::ranges::begin(range);
            const auto last    = std::ranges::end(range);
            bool       key_complete{};
            while (current != last) {
                status = leaf_map_elements(current, last, key_complete);
                if (status != status_code::incomplete) {
                    if (status != status_code::success)
                        co_return status;
                    break;
                }
                co_await wait();
            }
        } else if constexpr (!Map && has_builtin_leaf_elements<Range>()) {
            auto       current = std::ranges::begin(range);
            const auto last    = std::ranges::end(range);
            while (current != last) {
                status = leaf_elements(current, last);
                if (status != status_code::incomplete) {
                    if (status != status_code::success)
                        co_return status;
                    break;
                }
                co_await wait();
            }
        } else {
            // Explicit map adapters name each pair before accessing it.
            // Explicit array adapters forward the iterator's value category.
            for (auto &&element : range) {
                if constexpr (Map) {
                    using entry_type                                                       = std::remove_reference_t<decltype(element)>;
                    std::conditional_t<ExplicitRange, entry_type, const entry_type> &entry = element;
                    status = co_await (*this)(pair_first(entry), pair_second(entry));
                } else if constexpr (CborRangeComponent<decltype(element)> ||
                                     std::same_as<std::remove_cvref_t<decltype(element)>, std::ranges::range_value_t<Range>>) {
                    if constexpr (ExplicitRange)
                        status = co_await item<!std::is_lvalue_reference_v<decltype(element)>>(element);
                    else
                        status = co_await item(std::as_const(element));
                } else {
                    // Input-range proxies must be materialized before suspension.
                    using value_type  = std::ranges::range_value_t<Range>;
                    auto materialized = static_cast<value_type>(std::forward<decltype(element)>(element));
                    status            = co_await item<true>(materialized);
                }
                if (status != status_code::success)
                    co_return status;
            }
        }
        if (indefinite)
            co_return co_await byte(std::byte{0xff});
        co_return status_code::success;
    }

    template <typename T> resumable<status_code> indefinite(T &value) {
        using U = std::remove_cvref_t<T>;
        if constexpr (IsString<U>) {
            auto status = co_await byte(get_major_3_bit_tag<U>() | std::byte{0x1f});
            if (status != status_code::success)
                co_return status;
            status = co_await item(value);
            if (status != status_code::success)
                co_return status;
            co_return co_await byte(std::byte{0xff});
        } else if constexpr (IsMap<U>)
            co_return co_await container<true>(value, true);
        else if constexpr (IsArray<U>)
            co_return co_await container<false>(value, true);
        else
            co_return status_code::unsupported_operation;
    }

    template <typename Range> resumable<status_code> string_range(Range &range, std::size_t chunk_size, std::byte major) {
        if (chunk_size == 0)
            co_return status_code::error;
        if constexpr (std::ranges::sized_range<Range>) {
            const auto status = co_await header(std::ranges::size(range), major);
            if (status != status_code::success)
                co_return status;
            co_return co_await payload(range);
        } else {
            auto status = co_await byte(major | std::byte{0x1f});
            if (status != status_code::success)
                co_return status;

            // Consume single-pass ranges once, retaining just one declared chunk.
            std::vector<std::byte> chunk;
            chunk.reserve(chunk_size);
            auto       current = std::ranges::begin(range);
            const auto end     = std::ranges::end(range);
            while (current != end) {
                chunk.clear();
                while (current != end && chunk.size() != chunk_size) {
                    chunk.push_back(static_cast<std::byte>(*current));
                    ++current;
                }
                status = co_await header(chunk.size(), major);
                if (status != status_code::success)
                    co_return status;
                status = co_await payload(chunk);
                if (status != status_code::success)
                    co_return status;
            }
            co_return co_await byte(std::byte{0xff});
        }
    }
};

} // namespace cbor::tags::detail
