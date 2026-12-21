#pragma once

#include "cbor_tags/cbor.h"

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
    struct alignas(__STDCPP_DEFAULT_NEW_ALIGNMENT__) header {
        std::pmr::memory_resource *resource;
        std::size_t                bytes;
    };

  public:
    // Keep the pair out of line on GCC. Inlining only one side makes GCC
    // diagnose a mismatch between the promise and global operators.
#if defined(__GNUC__) && !defined(__clang__)
    [[gnu::noinline]]
#endif
    static void *operator new(std::size_t size) {
        if (size > std::numeric_limits<std::size_t>::max() - sizeof(header))
            throw std::bad_alloc{};

        const auto bytes      = size + sizeof(header);
        auto      *resource   = resumable_frame_scope::current();
        auto      *storage    = resource ? resource->allocate(bytes, alignof(header)) : ::operator new(bytes);
        auto      *allocation = std::construct_at(static_cast<header *>(storage), header{.resource = resource, .bytes = bytes});
        return allocation + 1;
    }

#if defined(__GNUC__) && !defined(__clang__)
    [[gnu::noinline]]
#endif
    static void operator delete(void *frame) noexcept {
        auto *allocation = static_cast<header *>(frame) - 1;
        if (auto *resource = allocation->resource)
            resource->deallocate(allocation, allocation->bytes, alignof(header));
        else
            ::operator delete(allocation);
    }
};
} // namespace cbor::tags::detail
