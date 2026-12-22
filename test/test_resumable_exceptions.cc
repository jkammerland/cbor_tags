// Running out of input or room is part of normal resumable work, so it must not
// throw. Count what the C++ runtime is asked to throw while every value arrives
// and leaves one byte at a time.
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec/typed_array.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace ct = cbor::tags;

namespace {
int thrown = 0;
}

extern "C" [[noreturn]] void __cxa_throw(void *object, void *type, void (*destroy)(void *)) {
    using function           = void (*)(void *, void *, void (*)(void *));
    static const auto throw_ = reinterpret_cast<function>(dlsym(RTLD_NEXT, "__cxa_throw"));
    ++thrown;
    throw_(object, type, destroy);
    std::abort();
}

namespace {
enum class unit : std::uint16_t { none, celsius = 1000 };

struct reading {
    std::uint32_t         sensor{};
    double                value{};
    std::optional<double> limit{};
    unit                  scale{};

    bool operator==(const reading &) const = default;
};

struct report {
    ct::static_tag<1000>           cbor_tag;
    std::int64_t                   offset{};
    std::vector<reading>           readings;
    std::vector<float>             samples;
    std::map<std::string, int>     totals;
    std::variant<int, std::string> note;
};

using counts = ct::rfc8746::typed_array<std::uint16_t>;

bool same(const report &a, const report &b) {
    return a.offset == b.offset && a.readings == b.readings && a.samples == b.samples && a.totals == b.totals && a.note == b.note;
}

report sample() {
    return {.cbor_tag = {},
            .offset   = -5000000000,
            .readings = {{70000, 21.5, 40.0, unit::celsius}, {8, -3.25, std::nullopt, unit::none}},
            .samples  = std::vector<float>(3, 1.5F),
            .totals   = {{"a", 70000}, {"b", 5}},
            .note     = 100000};
}

bool check(const char *what, bool ok) {
    if (!ok || thrown != 0)
        std::fprintf(stderr, "%s: ok=%d, exceptions=%d\n", what, ok, thrown);
    return ok && std::exchange(thrown, 0) == 0;
}
} // namespace

int main() {
    // Make sure the hook is the one the program really uses.
    try {
        throw 1;
    } catch (int) {}
    if (std::exchange(thrown, 0) != 1) {
        std::fputs("the exception counter is not installed\n", stderr);
        return 1;
    }

    const auto             sent = sample();
    const counts           sent_counts{{1, 2, 513}};
    std::vector<std::byte> wire;
    if (!ct::make_encoder<ct::codec::typed_array>(wire)(sent, sent_counts))
        return 1;

    bool passed = true;
    {
        std::vector<std::byte>          storage(wire.size());
        std::list<std::span<std::byte>> output;
        auto                            encoder   = ct::make_resumable_encoder<ct::codec::typed_array>(output);
        auto                            operation = encoder(sent, sent_counts);
        for (auto &byte : storage) {
            output.emplace_back(&byte, 1);
            operation.resume();
        }
        passed = check("encode", operation.done() && operation.result() && storage == wire) && passed;
    }
    {
        std::vector<std::byte> input;
        report                 received;
        counts                 received_counts;
        auto                   decoder   = ct::make_resumable_decoder<ct::codec::typed_array>(input);
        auto                   operation = decoder(received, received_counts);
        for (const auto byte : wire) {
            input.push_back(byte);
            operation.resume();
        }
        passed = check("decode", operation.done() && operation.result() && same(received, sent) &&
                                     received_counts.values() == sent_counts.values()) &&
                 passed;
    }
    {
        std::vector<std::byte> input;
        auto                   source    = ct::make_input_source(input);
        auto                   operation = ct::make_resumable_validator(source, 2);
        for (const auto byte : wire) {
            input.push_back(byte);
            operation.resume();
        }
        passed = check("validate", operation.done() && operation.result().has_value()) && passed;
    }

    return passed ? 0 : 1;
}
