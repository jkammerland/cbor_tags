#pragma once

#include "cbor_tags/detail/cbor_codec_fwd.h"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <memory>
#include <new>
#include <version>

// libc++ has no usable std::pmr when targeting systems before macOS 14 or iOS 17.
#if defined(__cpp_lib_memory_resource)
#include <memory_resource>
#define CBOR_TAGS_HAS_MEMORY_RESOURCE 1
#else
#define CBOR_TAGS_HAS_MEMORY_RESOURCE 0
#endif

namespace cbor::tags::detail {

#if CBOR_TAGS_HAS_MEMORY_RESOURCE
using frame_resource = std::pmr::memory_resource;

// Coroutine frames in caller supplied memory. The frame comes first and a record
// of where it came from follows it, since only its address and size come back.
class resource_frame {
    struct record {
        frame_resource *resource;
        std::size_t     alignment;
    };

    static constexpr std::size_t record_offset(std::size_t frame_size) noexcept {
        return (frame_size + alignof(record) - 1U) / alignof(record) * alignof(record);
    }

  public:
    static void *allocate(frame_resource &resource, std::size_t size,
                          std::align_val_t requested = std::align_val_t{__STDCPP_DEFAULT_NEW_ALIGNMENT__}) {
        if (size > std::numeric_limits<std::size_t>::max() - sizeof(record) - alignof(record))
            throw std::bad_alloc{};

        const auto alignment = std::max(static_cast<std::size_t>(requested), alignof(record));
        const auto offset    = record_offset(size);
        auto      *frame     = static_cast<std::byte *>(resource.allocate(offset + sizeof(record), alignment));
        std::construct_at(reinterpret_cast<record *>(frame + offset), record{.resource = &resource, .alignment = alignment});
        return frame;
    }

    static void deallocate(void *frame, std::size_t size) noexcept {
        const auto offset = record_offset(size);
        const auto origin = *std::launder(reinterpret_cast<record *>(static_cast<std::byte *>(frame) + offset));
        origin.resource->deallocate(frame, offset + sizeof(record), origin.alignment);
    }
};
#else
class frame_resource;
#endif

// Marks a context whose operation runs in caller supplied memory. It is part of
// the context's type, so every other context compiles without any of this.
template <typename Options> struct resource_options : Options {};

template <typename Options> struct context_options {
    using type                         = Options;
    static constexpr bool has_resource = false;
};

template <typename Options> struct context_options<resource_options<Options>> {
    using type                         = Options;
    static constexpr bool has_resource = true;
};

// Coroutine lookup asks this for every argument type, also ones that are not
// complete yet such as the closure of a lambda. So go by the name alone.
template <typename T> inline constexpr bool is_resource_context = false;
template <typename Source, typename Options, template <typename> typename... Codecs>
inline constexpr bool is_resource_context<resumable_decode_context<Source, resource_options<Options>, Codecs...>> = true;
template <typename Source, typename Options, template <typename> typename... Codecs>
inline constexpr bool is_resource_context<resumable_encode_context<Source, resource_options<Options>, Codecs...>> = true;
template <typename Source, typename Options>
inline constexpr bool is_resource_context<resumable_validation_context<Source, resource_options<Options>>> = true;

// The same context, running in caller supplied memory.
template <typename Context> struct resource_context;

template <template <typename, typename, template <typename> typename...> typename Context, typename Source, typename Options,
          template <typename> typename... Codecs>
struct resource_context<Context<Source, Options, Codecs...>> {
    using type = Context<Source, resource_options<Options>, Codecs...>;
};

} // namespace cbor::tags::detail
