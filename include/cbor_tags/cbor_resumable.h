#pragma once

#include "cbor_tags/cbor_resumable_source.h"
#include "cbor_tags/detail/cbor_resumable_decoder.h"
#include "cbor_tags/detail/cbor_resumable_encoder.h"

namespace cbor::tags {

namespace detail {
// Decoders name their borrowed view types like the ordinary decoder,
// e.g. decltype(decoder)::tstr_view_t. Encoders have none.
template <typename Context> struct resumable_view_types {};

template <typename Context>
    requires requires { typename Context::tstr_view_t; }
struct resumable_view_types<Context> {
    using bstr_view_t        = typename Context::bstr_view_t;
    using tstr_view_t        = typename Context::tstr_view_t;
    using encoded_item_view  = typename Context::encoded_item_view;
    using encoded_array_view = typename Context::encoded_array_view;
    using encoded_map_view   = typename Context::encoded_map_view;
};

/** Borrows an adapter for each operation. The adapter must outlive the operation and its views. */
template <typename Context> struct resumable_factory : resumable_view_types<Context> {
    using operation = resume_operation<Context>;
    typename Context::source_type &source;

    template <typename... T> [[nodiscard]] auto operator()(T &&...values) const { return operation{source, std::forward<T>(values)...}; }

#if CBOR_TAGS_HAS_MEMORY_RESOURCE
    using resource_operation = resume_operation<typename resource_context<Context>::type>;

    /** Runs the operation and its codec coroutines in the resource, which must outlive the operation. */
    template <typename... T> [[nodiscard]] auto start_with_resource(std::pmr::memory_resource &resource, T &&...values) const {
        return resource_operation{resource, source, std::forward<T>(values)...};
    }
#endif
};

/**
 * Owns the adapter and borrows its storage. The adapter's cursors refer back to it,
 * so the named factory must outlive every operation and borrowed view.
 */
template <typename Context> class storage_resumable_factory : public resumable_view_types<Context> {
    typename Context::source_type source_;

  public:
    using operation = resume_operation<Context>;

    template <typename Storage> explicit storage_resumable_factory(Storage &storage) : source_(storage) {}

    storage_resumable_factory(const storage_resumable_factory &)            = delete;
    storage_resumable_factory &operator=(const storage_resumable_factory &) = delete;
    storage_resumable_factory(storage_resumable_factory &&)                 = delete;
    storage_resumable_factory &operator=(storage_resumable_factory &&)      = delete;

    template <typename... T> [[nodiscard]] auto operator()(T &&...values) & { return operation{source_, std::forward<T>(values)...}; }

#if CBOR_TAGS_HAS_MEMORY_RESOURCE
    using resource_operation = resume_operation<typename resource_context<Context>::type>;

    /** Runs the operation and its codec coroutines in the resource, which must outlive the operation. */
    template <typename... T> [[nodiscard]] auto start_with_resource(std::pmr::memory_resource &resource, T &&...values) & {
        return resource_operation{resource, source_, std::forward<T>(values)...};
    }
#endif

    template <typename... T> auto operator()(T &&...) && = delete;
};

} // namespace detail

/**
 * Returns a decoder factory. The factory borrows the input source.
 * Keep the adapter alive until all operations and any borrowed views are destroyed.
 */
template <template <typename> typename... Codecs, ResumableInputSource Source> auto make_resumable_decoder(Source &source) {
    return detail::resumable_factory<detail::resumable_decode_context<Source, default_options, Codecs...>>{{}, source};
}

/**
 * Returns a decoder factory. The factory owns its adapter and borrows storage.
 * Keep the named factory and storage alive until all operations and any borrowed views are destroyed.
 */
template <template <typename> typename... Codecs, typename Storage>
    requires(!ResumableInputSource<Storage>) && requires(Storage &storage) { make_input_source(storage); }
auto make_resumable_decoder(Storage &storage) {
    using source_type = decltype(make_input_source(storage));
    return detail::storage_resumable_factory<detail::resumable_decode_context<source_type, default_options, Codecs...>>{storage};
}

/**
 * Returns a decoder factory with the supplied options. The factory borrows the input source.
 * Keep the adapter alive until all operations and any borrowed views are destroyed.
 */
template <IsOptions Options, template <typename> typename... Codecs, ResumableInputSource Source>
auto make_resumable_decoder_with_options(Source &source) {
    return detail::resumable_factory<detail::resumable_decode_context<Source, Options, Codecs...>>{{}, source};
}

/**
 * Returns a decoder factory with the supplied options. The factory owns its adapter and borrows storage.
 * Keep the named factory and storage alive until all operations and any borrowed views are destroyed.
 */
template <IsOptions Options, template <typename> typename... Codecs, typename Storage>
    requires(!ResumableInputSource<Storage>) && requires(Storage &storage) { make_input_source(storage); }
auto make_resumable_decoder_with_options(Storage &storage) {
    using source_type = decltype(make_input_source(storage));
    return detail::storage_resumable_factory<detail::resumable_decode_context<source_type, Options, Codecs...>>{storage};
}

/**
 * Returns an encoder factory. The factory borrows the output buffer.
 * Keep the adapter alive until all operations are destroyed.
 */
template <template <typename> typename... Codecs, ResumableOutputBuffer Source> auto make_resumable_encoder(Source &source) {
    return detail::resumable_factory<detail::resumable_encode_context<Source, default_options, Codecs...>>{{}, source};
}

/**
 * Returns an encoder factory. The factory owns its adapter and borrows storage.
 * Keep the named factory and storage alive until all operations are destroyed.
 */
template <template <typename> typename... Codecs, typename Storage>
    requires(!ResumableOutputBuffer<Storage>) && requires(Storage &storage) { make_output_buffer(storage); }
auto make_resumable_encoder(Storage &storage) {
    using source_type = decltype(make_output_buffer(storage));
    return detail::storage_resumable_factory<detail::resumable_encode_context<source_type, default_options, Codecs...>>{storage};
}

/**
 * Returns an encoder factory with the supplied options. The factory borrows the output buffer.
 * Keep the adapter alive until all operations are destroyed.
 */
template <IsOptions Options, template <typename> typename... Codecs, ResumableOutputBuffer Source>
auto make_resumable_encoder_with_options(Source &source) {
    return detail::resumable_factory<detail::resumable_encode_context<Source, Options, Codecs...>>{{}, source};
}

/**
 * Returns an encoder factory with the supplied options. The factory owns its adapter and borrows storage.
 * Keep the named factory and storage alive until all operations are destroyed.
 */
template <IsOptions Options, template <typename> typename... Codecs, typename Storage>
    requires(!ResumableOutputBuffer<Storage>) && requires(Storage &storage) { make_output_buffer(storage); }
auto make_resumable_encoder_with_options(Storage &storage) {
    using source_type = decltype(make_output_buffer(storage));
    return detail::storage_resumable_factory<detail::resumable_encode_context<source_type, Options, Codecs...>>{storage};
}
} // namespace cbor::tags

#include "cbor_tags/detail/cbor_resumable_validation.h"

namespace cbor::tags {

/**
 * Starts validating count consecutive CBOR items at the committed position.
 * The operation borrows the source and waits for input when an item is incomplete.
 */
template <ResumableInputSource Source>
[[nodiscard]] auto make_resumable_validator(Source &source, std::size_t count = 1, validation_options options = {}) {
    return detail::resume_operation<detail::resumable_validation_context<Source>>{
        source, detail::validation_request{.count = count, .options = options}};
}

#if CBOR_TAGS_HAS_MEMORY_RESOURCE
/** Validates like the overload above and runs in the resource, which must outlive the operation. */
template <ResumableInputSource Source>
[[nodiscard]] auto make_resumable_validator(Source &source, std::pmr::memory_resource &resource, std::size_t count = 1,
                                            validation_options options = {}) {
    return detail::resume_operation<detail::resumable_validation_context<Source, detail::resource_options<default_options>>>{
        resource, source, detail::validation_request{.count = count, .options = options}};
}
#endif

/**
 * Decodes a sequence from a borrowed source, keeping one current value and one operation.
 * Each successful decode must consume input. Serialize access to the generator and its source.
 */
template <typename T, ResumableInputSource Source, typename Options = default_options, template <typename> typename... Codecs>
class resumable_generator {
    using context_type   = detail::resumable_decode_context<Source, Options, Codecs...>;
    using operation_type = detail::resume_operation<context_type>;

    // A sequence has no count bound. A zero-byte result would repeat forever.
    static_assert(!detail::resumable_context_access::consumes_zero_bytes<context_type, T>(), "Generator values must consume input");

    Source &source_;
    // Only takes room when the generator has a resource.
    struct no_resource {};
    using resource_pointer = std::conditional_t<context_type::has_resource, detail::frame_resource *, no_resource>;

    CBOR_TAGS_DETAIL_NO_UNIQUE_ADDRESS resource_pointer resource_{};
    T                                                   value_{};
    std::optional<operation_type>                       operation_;

  public:
    explicit resumable_generator(Source &source)
        requires(!context_type::has_resource)
        : source_(source) {}

    resumable_generator(Source &source, detail::frame_resource &resource)
        requires context_type::has_resource
        : source_(source), resource_(&resource) {}

    resumable_generator(const resumable_generator &)            = delete;
    resumable_generator &operator=(const resumable_generator &) = delete;

    /**
     * Starts the next decode and invalidates references to the previous operation.
     * Throws std::logic_error if the current operation is still pending.
     */
    operation_type &next() {
        if (operation_ && !operation_->done())
            throw std::logic_error("generator next is still pending");

        operation_.reset();
        value_ = T{};
        if constexpr (context_type::has_resource)
            operation_.emplace(*resource_, source_, value_);
        else
            operation_.emplace(source_, value_);
        return *operation_;
    }

    /** Drives the current request. Throws std::logic_error before the first next() call. */
    resume_state resume() {
        if (!operation_)
            throw std::logic_error("call generator.next() before resuming");
        return operation_->resume();
    }

    /** Cancels the pending request, for example when the transport closes. */
    void cancel() {
        if (operation_)
            operation_->cancel();
    }

    /** Returns the current destination. Read it after success and copy it before the next request. */
    T &value() noexcept { return value_; }

    const T &value() const noexcept { return value_; }
};

/** Returns a generator borrowing source. Call next() to start each request. */
template <typename T, template <typename> typename... Codecs, ResumableInputSource Source> auto make_resumable_generator(Source &source) {
    return resumable_generator<T, Source, default_options, Codecs...>{source};
}

#if CBOR_TAGS_HAS_MEMORY_RESOURCE
/** Runs every operation started by next() in the resource, which must outlive the generator. */
template <typename T, template <typename> typename... Codecs, ResumableInputSource Source>
auto make_resumable_generator(Source &source, std::pmr::memory_resource &resource) {
    return resumable_generator<T, Source, detail::resource_options<default_options>, Codecs...>{source, resource};
}
#endif
} // namespace cbor::tags
