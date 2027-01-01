#include <array>
#include <cbor_tags/cbor_resumable.h>
#include <doctest/doctest.h>
#include <span>
#include <type_traits>
#include <utility>
#include <vector>

namespace ct = cbor::tags;

namespace {
namespace readings {

struct message {
    int value{};
};

struct reading {
    int value{};

    operator message() const { return {value}; }
};

// A class conversion must not supply a temporary.
template <typename Context> ct::resumable<ct::status_code> resumable_encode(Context &, const message &) {
    co_return ct::status_code::error;
}

// This overload would accept an unrelated probe object, but not reading.
// Overload selection must use the actual argument.
template <typename Context, typename T>
    requires(!std::is_convertible_v<T, message>)
ct::resumable<ct::status_code> resumable_encode(Context &, const T &) {
    co_return ct::status_code::error;
}

} // namespace readings

enum level { unset = 0, low = 1 };
template <typename Context> ct::resumable<ct::status_code> resumable_encode(Context &, const double &) { co_return ct::status_code::error; }

struct label {};
struct converted_label {
    int value{};

    operator label() const { return {}; }
};

template <typename Context> ct::resumable<ct::status_code> resumable_transcode(Context &, const label &) {
    co_return ct::status_code::error;
}

namespace concrete {
using storage = std::vector<std::span<std::byte>>;
using context = ct::detail::resumable_encode_context<decltype(ct::make_output_buffer(std::declval<storage &>())), ct::default_options>;

struct message {
    static inline int alive{};
    int               value{42};

    message() { ++alive; }
    message(const message &) = delete;
    ~message() { --alive; }
};

struct reading {
    int value{41};
        operator message() const { return {}; }
};

// A concrete overload wins a tie with the conversion probe. Check the
// lifetime before accessing the reference, including on the resume path.
ct::resumable<ct::status_code> resumable_encode(context &encoder, const message &item) {
    if (message::alive == 0)
        co_return ct::status_code::error;
    const auto result = co_await encoder(item.value);
    co_return message::alive == 1 ? result : ct::status_code::error;
}
} // namespace concrete
} // namespace

TEST_SUITE("roundtrip/resumable") {
    TEST_CASE("free hooks requiring converted temporaries leave the original values to structural dispatch") {
        const readings::reading first{42};
        const converted_label   second{71};
        std::vector<std::byte>  input;
        REQUIRE(ct::make_encoder(input)(first, second, low));

        std::vector<std::byte> immediate;
        auto                   ready = ct::make_resumable_encoder(immediate);
        REQUIRE(ready(first, second, low).result());

        std::vector<std::byte>            bytes(input.size());
        std::vector<std::span<std::byte>> output;
        auto                              encoder   = ct::make_resumable_encoder(output);
        auto                              operation = encoder(first, second, low);
        REQUIRE_FALSE(operation.done());
        output.emplace_back(bytes);
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());

        readings::reading actual;
        converted_label   decoded;
        level             value{};
        auto              decoder = ct::make_resumable_decoder(bytes);
        REQUIRE(decoder(actual, decoded, value).result());
        CHECK(actual.value == first.value);
        CHECK(decoded.value == second.value);
        CHECK(value == low);
    }

    TEST_CASE("a concrete free hook owns its converted argument until completion or cancellation") {
        concrete::storage        output;
        concrete::reading        reading;
        std::array<std::byte, 8> bytes{};
        auto                     encoder   = ct::make_resumable_encoder(output);
        auto                     operation = encoder(reading);
        REQUIRE_FALSE(operation.done());
        REQUIRE(concrete::message::alive == 1);

        SUBCASE("completion") {
            output.emplace_back(bytes);
            REQUIRE(operation.resume() == ct::resume_state::done);
            REQUIRE(operation.result());
            int actual{};
            REQUIRE(ct::make_decoder(bytes)(actual));
            CHECK(actual == 42);
        }
        SUBCASE("cancellation") {
            operation.cancel();
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == ct::status_code::cancelled);
        }
        CHECK(concrete::message::alive == 0);
    }
}
