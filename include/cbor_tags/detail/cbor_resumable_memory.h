#pragma once

#include "cbor_tags/cbor.h"

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <limits>
#include <memory>
#include <memory_resource>
#include <new>
#include <utility>

namespace cbor::tags::detail {

// A hook can create child coroutines without passing the codec context.
// Select their resource only while starting or driving this operation.
class resumable_frame_scope {
    inline static thread_local std::pmr::memory_resource *current_{};
    std::pmr::memory_resource                            *previous_;

  public:
    explicit resumable_frame_scope(std::pmr::memory_resource *resource) noexcept : previous_(std::exchange(current_, resource)) {}

    resumable_frame_scope(const resumable_frame_scope &)            = delete;
    resumable_frame_scope &operator=(const resumable_frame_scope &) = delete;

    ~resumable_frame_scope() { current_ = previous_; }

    static std::pmr::memory_resource *current() noexcept { return current_; }
};

// Only codec tasks participate. Other resumable<T> results keep their own allocation policy.
template <typename T> struct resumable_frame_storage {};

template <> struct resumable_frame_storage<status_code> {
  private:
    // The promise is already gone at deallocation, possibly on another thread.
    struct header {
        std::pmr::memory_resource *resource;
        void                      *allocation;
        std::size_t                bytes;
    };

    static void *allocate(std::size_t size, std::align_val_t requested_alignment) {
        const auto alignment =
            std::max({static_cast<std::size_t>(requested_alignment), alignof(header), std::size_t{__STDCPP_DEFAULT_NEW_ALIGNMENT__}});
        const auto padding = alignment - 1U;
        if (padding > std::numeric_limits<std::size_t>::max() - sizeof(header) ||
            size > std::numeric_limits<std::size_t>::max() - sizeof(header) - padding)
            throw std::bad_alloc{};

        const auto bytes    = sizeof(header) + padding + size;
        auto      *resource = resumable_frame_scope::current();
        auto      *storage  = resource ? resource->allocate(bytes, alignof(header)) : ::operator new(bytes);
        void      *frame    = static_cast<std::byte *>(storage) + sizeof(header);
        auto       space    = size + padding;
        std::align(alignment, size, frame, space);
        std::construct_at(reinterpret_cast<header *>(static_cast<std::byte *>(frame) - sizeof(header)),
                          header{.resource = resource, .allocation = storage, .bytes = bytes});
        return frame;
    }

  public:
    // Keep the allocation pair out of line on GCC. Inlining one side alone
    // makes GCC diagnose a mismatch with the underlying global operators.
#if defined(__GNUC__) && !defined(__clang__)
    [[gnu::noinline]]
#endif
    static void *operator new(std::size_t size) {
        return allocate(size, std::align_val_t{__STDCPP_DEFAULT_NEW_ALIGNMENT__});
    }

    // The compiler passes an alignment prvalue. A coroutine's own arguments
    // are lvalues and must not select this overload through a conversion.
    template <typename Alignment>
        requires std::same_as<Alignment, std::align_val_t>
#if defined(__GNUC__) && !defined(__clang__)
    [[gnu::noinline]]
#endif
    static void *operator new(std::size_t size, Alignment &&alignment) {
        return allocate(size, alignment);
    }

#if defined(__GNUC__) && !defined(__clang__)
    [[gnu::noinline]]
#endif
    static void operator delete(void *frame) noexcept {
        auto *allocation = std::launder(reinterpret_cast<header *>(static_cast<std::byte *>(frame) - sizeof(header)));
        if (auto *resource = allocation->resource)
            resource->deallocate(allocation->allocation, allocation->bytes, alignof(header));
        else
            ::operator delete(allocation->allocation);
    }
};
} // namespace cbor::tags::detail
