#include "test_util.h"

#include <array>
#include <bit>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/typed_array.h>
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <span>
#include <vector>

namespace {
namespace ct = cbor::tags;
namespace ta = ct::rfc8746;

// All slots are constructed so an incorrect fill remains visible to guard checks.
struct byte_output {
    using value_type                 = std::byte;
    using size_type                  = std::size_t;
    static constexpr auto      guard = std::byte{0xa5};
    std::array<std::byte, 320> slots;
    std::size_t                used{};

    byte_output() { slots.fill(guard); }
    auto                              begin() { return slots.begin(); }
    auto                              end() { return begin() + static_cast<std::ptrdiff_t>(used); }
    auto                              begin() const { return slots.begin(); }
    auto                              end() const { return begin() + static_cast<std::ptrdiff_t>(used); }
    auto                              size() const { return used; }
    void                              push_back(std::byte value) { slots.at(used++) = value; }
    template <typename Iterator> void insert(decltype(slots.begin()), Iterator first, Iterator last) {
        while (first != last)
            push_back(*first++);
    }
};

struct narrow_output : byte_output {
    void resize(std::uint8_t count) { used = count; }
};

struct partial_output : byte_output {
    void resize(std::size_t count) { used = count == 0 ? 0 : count - 1; }
};

struct ambiguous_output : byte_output {
    void resize(std::size_t count) { used = count; }
    void resize(std::size_t count, std::byte = {}) { used = count; }
};

struct rvalue_ambiguous_output : byte_output {
    void resize(std::size_t count) { used = count; }
    void resize(std::size_t &&count) { used = count; }
};

// Only the descriptor is volatile. Its backing storage remains writable through ordinary iterators.
struct qualified_output {
    using value_type = std::byte;
    using size_type  = std::size_t;
    byte_output &storage;
    std::size_t &narrow_calls;

    auto                              begin() const volatile { return storage.begin(); }
    auto                              end() const volatile { return storage.end(); }
    auto                              size() const volatile { return storage.size(); }
    void                              push_back(std::byte value) volatile { storage.push_back(value); }
    template <typename Iterator> void insert(decltype(storage.begin()) pos, Iterator first, Iterator last) volatile {
        storage.insert(pos, first, last);
    }

    void resize(std::size_t count) { storage.used = count; }
    void resize(std::uint8_t count) volatile {
        ++narrow_calls;
        storage.used = count;
    }
};

// Select conversion even on a big-endian test host.
constexpr auto order = std::endian::native == std::endian::little ? ta::typed_array_byte_order::big : ta::typed_array_byte_order::little;

auto fixture() {
    std::array<std::uint16_t, 128> values{};
    for (std::size_t index = 0; index != values.size(); ++index)
        values[index] = static_cast<std::uint16_t>(0x0102U + index);
    return values;
}

auto expected_wire(const auto &values) {
    const auto             tag = ta::typed_array_traits<std::uint16_t, order>::tag;
    std::vector<std::byte> bytes{std::byte{0xd8}, static_cast<std::byte>(tag), std::byte{0x59}, std::byte{1}, std::byte{0}};
    for (auto value : values) {
        const auto high = static_cast<std::byte>(value >> 8U);
        const auto low  = static_cast<std::byte>(value);
        bytes.push_back(order == ta::typed_array_byte_order::big ? high : low);
        bytes.push_back(order == ta::typed_array_byte_order::big ? low : high);
    }
    return bytes;
}
} // namespace

TEST_SUITE("cbor_wire/typed_array_destinations") {
    TEST_CASE("converted typed arrays write directly into fixed output") {
        const std::array<std::uint16_t, 2>              values{0x1234, 0x5678};
        const ta::typed_array_ref<std::uint16_t, order> array{values};
        const auto                                      check = [&](auto &output) {
            auto enc = ct::make_encoder_with_options<ct::byte_count_options, ct::codec::typed_array>(output);
            REQUIRE(enc(1U));

            const auto result = [&] {
                ct::test::detail::allocation_failure_guard guard;
                return enc(array);
            }();
            REQUIRE(result);
            CHECK_EQ(*result, 7U);

            // The following item must start just past the converted payload.
            REQUIRE(enc(2U));
            CHECK_EQ(to_hex(output), order == ta::typed_array_byte_order::big ? "01d841441234567802" : "01d845443412785602");
        };

        std::array<std::byte, 9> output{};
        check(output);

        std::array<std::uint8_t, 11> storage{};
        storage.fill(0xa5);
        auto window = std::span{storage}.subspan(1, 9);
        check(window);
        CHECK_EQ(storage.front(), 0xa5);
        CHECK_EQ(storage.back(), 0xa5);
    }

    TEST_CASE("converted typed arrays reject short spans before writing any payload bytes") {
        const std::array<std::uint16_t, 2> values{0x1234, 0x5678};
        std::array<std::byte, 7>           storage{};
        storage.fill(std::byte{0xa5});
        auto output = std::span{storage}.first<6>();

        const auto result = ct::make_encoder<ct::codec::typed_array>(output)(ta::typed_array_ref<std::uint16_t, order>{values});
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), ct::status_code::error);
        CHECK_EQ(to_hex(storage), order == ta::typed_array_byte_order::big ? "d84144a5a5a5a5" : "d84544a5a5a5a5");
    }

    TEST_CASE("empty converted typed arrays fit when the header fills the buffer") {
        std::array<std::byte, 3>                        output{};
        const ta::typed_array_ref<std::uint16_t, order> empty{std::span<const std::uint16_t>{}};
        REQUIRE(ct::make_encoder<ct::codec::typed_array>(output)(empty));
        CHECK_EQ(to_hex(output), order == ta::typed_array_byte_order::big ? "d84140" : "d84540");
    }

    TEST_CASE_TEMPLATE("generated payloads append when output resize is unusable", Output, narrow_output, ambiguous_output,
                       rvalue_ambiguous_output) {
        const auto values = fixture();
        const auto wire   = expected_wire(values);
        for (const bool prefix : {false, true}) {
            Output                 output;
            std::vector<std::byte> expected;
            if (prefix) {
                output.push_back(std::byte{0xf6});
                expected.push_back(std::byte{0xf6});
            }
            expected.insert(expected.end(), wire.begin(), wire.end());

            REQUIRE(ct::make_encoder<ct::codec::typed_array>(output)(ta::typed_array_ref<std::uint16_t, order>{values}));
            CHECK(std::ranges::equal(output, expected));
            CHECK(std::ranges::all_of(std::span{output.slots}.subspan(output.used), [](auto byte) { return byte == Output::guard; }));
        }
    }

    TEST_CASE("generated payloads append when only a narrow resize is callable on volatile output") {
        const auto values = fixture();
        const auto wire   = expected_wire(values);

        byte_output storage;
        storage.push_back(std::byte{0xf6});
        std::size_t               narrow_calls{};
        volatile qualified_output output{.storage = storage, .narrow_calls = narrow_calls};
        static_assert(std::ranges::contiguous_range<decltype(output)>);

        const auto result = ct::make_encoder<ct::codec::typed_array>(output)(ta::typed_array_ref<std::uint16_t, order>{values});
        CHECK(narrow_calls == 0);
        REQUIRE(result);

        REQUIRE(storage.used == 1 + wire.size());
        CHECK(storage.slots.front() == std::byte{0xf6});
        CHECK(std::ranges::equal(std::span{storage}.subspan(1), wire));
        CHECK(std::ranges::all_of(std::span{storage.slots}.subspan(storage.used), [](auto byte) { return byte == byte_output::guard; }));
    }

    TEST_CASE("generated payloads reject a short output resize before filling") {
        const auto     values = fixture();
        const auto     wire   = expected_wire(values);
        partial_output output;
        output.push_back(std::byte{0xf6});
        const auto result = ct::make_encoder<ct::codec::typed_array>(output)(ta::typed_array_ref<std::uint16_t, order>{values});
        REQUIRE_FALSE(result);
        CHECK(result.error() == ct::status_code::error);
        CHECK(output.slots.front() == std::byte{0xf6});
        CHECK(std::ranges::equal(std::span{output.slots}.subspan(1, 5), std::span{wire}.first(5)));
        CHECK(std::ranges::all_of(std::span{output.slots}.subspan(6), [](auto byte) { return byte == byte_output::guard; }));
    }
}
