#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/cbor_resumable.h"
#include "cbor_tags/codec/typed_array.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numeric>
#include <span>
#include <vector>

namespace {

std::atomic_bool         track_allocations{};
std::atomic<std::size_t> allocation_count{};

} // namespace

void *operator new(std::size_t size) {
    if (track_allocations.load(std::memory_order_relaxed)) {
        allocation_count.fetch_add(1U, std::memory_order_relaxed);
    }
    if (void *pointer = std::malloc(size == 0 ? 1 : size)) {
        return pointer;
    }
    throw std::bad_alloc{};
}

void operator delete(void *pointer) noexcept { std::free(pointer); }
void operator delete(void *pointer, std::size_t) noexcept { std::free(pointer); }

namespace {

struct allocation_counts {
    std::size_t growable{};
    std::size_t fixed{};
};

bool measure(std::size_t count, allocation_counts &allocations) {
    using namespace cbor::tags;

    // Distinct elements expose skipped or repeated writes in either path.
    std::vector<std::uint32_t> values(count);
    std::iota(values.begin(), values.end(), std::uint32_t{1});
    auto                   array = rfc8746::as_typed_array(values);
    std::vector<std::byte> reference;
    if (!make_encoder<codec::typed_array>(reference)(array) || reference.size() <= count * sizeof(std::uint32_t)) {
        return false;
    }

    // Both destinations have enough space. Include the operation and its
    // coroutine frames in the count, excluding storage and fixture setup.
    auto encode = [&](auto &storage, std::size_t &calls) {
        auto encoder = make_resumable_encoder<codec::typed_array>(storage);
        allocation_count.store(0U, std::memory_order_relaxed);
        track_allocations.store(true, std::memory_order_relaxed);
        auto operation = encoder(array);
        track_allocations.store(false, std::memory_order_relaxed);
        calls = allocation_count.load(std::memory_order_relaxed);

        if (!operation.done()) {
            return false;
        }
        const auto result = operation.result();
        return result && *result == reference.size() && operation.committed_bytes() == reference.size();
    };

    std::vector<std::byte> growable;
    growable.reserve(reference.size());
    std::vector<std::byte> fixed(reference.size());
    std::span              output{fixed};
    return encode(growable, allocations.growable) && growable == reference && encode(output, allocations.fixed) && fixed == reference;
}

} // namespace

int main() {
    allocation_counts small, large;
    if (!measure(1, small) || !measure(10'000, large)) {
        return 1;
    }

    // A longer payload must not allocate a continuation per element.
    if (large.growable > small.growable || large.fixed > small.fixed) {
        std::fprintf(stderr, "allocations for 1 and 10000 elements: vector %zu -> %zu, span %zu -> %zu\n", small.growable, large.growable,
                     small.fixed, large.fixed);
        return 2;
    }
    return 0;
}
