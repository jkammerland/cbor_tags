#include <algorithm>
#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <numeric>
#include <span>
#include <type_traits>
#include <vector>

namespace {

struct requests {
    std::size_t count{};
    std::size_t bytes{};
};

// This executable runs one operation at a time on the calling thread.
thread_local requests *active{};
thread_local bool      fail_next{};

void *allocate(std::size_t size) {
    if (fail_next) {
        fail_next = false;
        throw std::bad_alloc{};
    }

    if (active) {
        ++active->count;
        active->bytes += size;
    }

    if (auto *pointer = std::malloc(size == 0 ? 1 : size))
        return pointer;

    throw std::bad_alloc{};
}

} // namespace

// Both fixtures use default-aligned storage. Keep the replacement functions
// out of timing executables and count each array allocation exactly once.
void *operator new(std::size_t size) { return allocate(size); }
void *operator new[](std::size_t size) { return allocate(size); }
void  operator delete(void *pointer) noexcept { std::free(pointer); }
void  operator delete[](void *pointer) noexcept { std::free(pointer); }
void  operator delete(void *pointer, std::size_t) noexcept { std::free(pointer); }
void  operator delete[](void *pointer, std::size_t) noexcept { std::free(pointer); }

namespace {
namespace ct = cbor::tags;

enum class mode { ordinary, ready, suspended };

template <typename Factory, typename Value, typename Byte>
bool run(Factory &factory, Value &value, std::span<Byte> bytes, std::vector<std::span<Byte>> &parts) {
    auto operation = factory(value);
    if (!parts.empty()) {
        if (operation.done())
            return false;

        parts.push_back(bytes.subspan(parts.front().size()));
        if (operation.resume() != ct::resume_state::done)
            return false;
    }

    if (!operation.done())
        return false;

    const auto result = operation.result();
    return result && *result == bytes.size() && operation.committed_bytes() == bytes.size();
}

template <mode Mode, typename Value, typename Byte> bool transfer(Value &value, std::span<Byte> buffer) {
    constexpr bool decode = std::is_const_v<Byte>;
    if constexpr (Mode == mode::ordinary) {
        if constexpr (decode)
            return static_cast<bool>(ct::make_decoder(buffer)(value));
        else
            return static_cast<bool>(ct::make_encoder(buffer)(value));
    } else {
        std::vector<std::span<Byte>> parts;

        auto &storage = [&]() -> decltype(auto) {
            if constexpr (Mode == mode::suspended) {
                parts.push_back(buffer.first(buffer.size() / 2));
                return (parts);
            } else {
                return (buffer);
            }
        }();

        if constexpr (decode) {
            auto factory = ct::make_resumable_decoder(storage);
            return run(factory, value, buffer, parts);
        } else {
            auto factory = ct::make_resumable_encoder(storage);
            return run(factory, value, buffer, parts);
        }
    }
}

template <mode Mode, typename T> bool measure(const char *workload, const T &sent, std::span<const std::byte> wire) {
    const char            *path = Mode == mode::ordinary ? "ordinary" : Mode == mode::ready ? "ready" : "suspended";
    std::vector<std::byte> output(wire.size());

    requests encoding;
    active             = &encoding;
    const bool encoded = transfer<Mode>(sent, std::span{output});
    active             = nullptr;
    if (!encoded || !std::ranges::equal(output, wire))
        return false;

    requests decoding;
    active = &decoding;
    T          received{};
    const bool decoded = transfer<Mode>(received, wire);
    active             = nullptr;
    if (!decoded || received != sent)
        return false;

    std::printf("%s,encode,%s,%zu,%zu,%zu\n", workload, path, wire.size(), encoding.count, encoding.bytes);
    std::printf("%s,decode,%s,%zu,%zu,%zu\n", workload, path, wire.size(), decoding.count, decoding.bytes);
    return true;
}

template <typename T> bool compare(const char *workload, const T &sent) {
    std::vector<std::byte> wire;
    return ct::make_encoder(wire)(sent) && wire.size() > 1 && measure<mode::ordinary>(workload, sent, wire) &&
           measure<mode::ready>(workload, sent, wire) && measure<mode::suspended>(workload, sent, wire);
}

bool check_failures(const std::vector<std::uint32_t> &sent) {
    std::vector<std::byte> wire;
    if (!ct::make_encoder(wire)(sent))
        return false;

    // Operation state is allocated before a result exists. Construction must
    // release the factory on failure so a subsequent call can use the input.
    auto                       factory = ct::make_resumable_decoder(wire);
    std::vector<std::uint32_t> received;
    fail_next = true;
    try {
        auto operation = factory(received);
        return false;
    } catch (const std::bad_alloc &) {
        if (fail_next)
            return false;
    }

    auto operation = factory(received);
    if (!operation.done() || !operation.result() || received != sent)
        return false;

    // The ordinary decoder translates a destination allocation failure.
    std::vector<std::uint32_t> fresh;
    auto                       decoder = ct::make_decoder(wire);
    fail_next                          = true;
    const auto result                  = decoder(fresh);
    return !fail_next && !result && result.error() == ct::status_code::out_of_memory;
}

} // namespace

int main() {
    std::vector<std::uint32_t> values(256);
    std::iota(values.begin(), values.end(), std::uint32_t{1});

    std::puts("workload,direction,path,wire_bytes,requests,requested_bytes");
    return compare("uint32", std::uint32_t{1000}) && compare("vector", values) && check_failures(values) ? 0 : 1;
}
