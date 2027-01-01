#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec.h>
#include <cbor_tags/codec/typed_array.h>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <doctest/doctest.h>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory_resource>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <vector>

using namespace cbor::tags;

namespace {

using input_chunks         = std::list<std::span<const std::byte>>;
using output_chunks        = std::list<std::span<std::byte>>;
using signed_ordered_map   = std::map<std::int64_t, std::uint64_t>;
using signed_unordered_map = std::unordered_map<std::int64_t, std::uint64_t>;

struct override_calls {
    static inline std::size_t decoded{};
    static inline std::size_t encoded{};
};

struct counted_byte_iterator {
    using value_type        = std::byte;
    using difference_type   = std::ptrdiff_t;
    using iterator_category = std::bidirectional_iterator_tag;
    using iterator_concept  = std::bidirectional_iterator_tag;
    std::list<std::byte>::iterator position;
    std::size_t                   *increments{};

    std::byte             &operator*() const { return *position; }
    counted_byte_iterator &operator++() {
        ++position;
        ++*increments;
        return *this;
    }
    counted_byte_iterator operator++(int) {
        const auto previous = *this;
        ++*this;
        return previous;
    }
    counted_byte_iterator &operator--() {
        --position;
        return *this;
    }
    counted_byte_iterator operator--(int) {
        const auto previous = *this;
        --*this;
        return previous;
    }
    friend bool operator==(const counted_byte_iterator &left, const counted_byte_iterator &right) {
        return left.position == right.position;
    }
};

// Both integer codecs are bases of resumable hook adapters.
// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct direct_integer_codec : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    void encode(std::uint32_t value) {
        static_cast<Self &>(*this).encode(static_cast<std::uint64_t>(value) + 1000);
        ++override_calls::encoded;
    }

    status_code decode(std::uint32_t &value) {
        std::uint64_t wire_value{};
        const auto    result = static_cast<Self &>(*this)(wire_value);
        if (!result)
            return result.error();
        if (wire_value < 1000 || wire_value - 1000 > std::numeric_limits<std::uint32_t>::max())
            return status_code::no_match_for_uint_on_buffer;
        value = static_cast<std::uint32_t>(wire_value - 1000);
        ++override_calls::decoded;
        return status_code::success;
    }
};

template <typename Self> struct header_integer_codec : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    void encode(std::uint32_t value) {
        static_cast<Self &>(*this).encode(static_cast<std::uint64_t>(value) + 2000);
        ++override_calls::encoded;
    }

    status_code decode(std::uint32_t &value, major_type major, std::byte info) {
        std::uint64_t wire_value{};
        const auto    status = static_cast<Self &>(*this).decode(wire_value, major, info);
        if (status != status_code::success)
            return status;
        if (wire_value < 2000 || wire_value - 2000 > std::numeric_limits<std::uint32_t>::max())
            return status_code::no_match_for_uint_on_buffer;
        value = static_cast<std::uint32_t>(wire_value - 2000);
        ++override_calls::decoded;
        return status_code::success;
    }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

template <template <typename> typename Codec> void check_indefinite_integer_override(std::uint64_t shift) {
    const std::vector<std::uint32_t> expected{0, 24, 65536};
    const std::vector<std::uint64_t> shifted{shift, shift + 24, shift + 65536};
    std::vector<std::byte>           bytes;
    REQUIRE(make_encoder(bytes)(as_indefinite{shifted}));

    for (const bool bytewise : {false, true}) {
        CAPTURE(bytewise);
        input_chunks               storage;
        auto                       source = make_input_source(storage);
        std::vector<std::uint32_t> actual;
        override_calls::decoded = 0;
        auto operation          = make_resumable_decoder<Codec>(source)(actual);
        if (bytewise) {
            for (const auto &byte : bytes) {
                storage.emplace_back(&byte, 1);
                operation.resume();
            }
        } else {
            storage.emplace_back(bytes);
            operation.resume();
        }

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == bytes.size());
        CHECK(actual == expected);
        CHECK(override_calls::decoded == expected.size());
    }
}

template <template <typename> typename Codec> void check_integer_map_override(std::uint64_t shift) {
    const std::map<std::uint32_t, std::uint32_t> expected{{0, 24}, {256, 65536}};
    const std::map<std::uint64_t, std::uint64_t> shifted{{shift, shift + 24}, {shift + 256, shift + 65536}};
    auto                                         check = [&](auto &value, auto &shifted_value) {
        std::vector<std::byte> wire;
        REQUIRE(make_encoder(wire)(shifted_value));
        for (const bool bytewise : {false, true}) {
            CAPTURE(bytewise);
            input_chunks                           input_storage;
            auto                                   source = make_input_source(input_storage);
            std::map<std::uint32_t, std::uint32_t> actual;
            override_calls::decoded = 0;
            auto decoder            = make_resumable_decoder<Codec>(source)(actual);
            if (bytewise) {
                for (const auto &byte : wire) {
                    input_storage.emplace_back(&byte, 1);
                    decoder.resume();
                }
            } else {
                input_storage.emplace_back(wire);
                decoder.resume();
            }
            REQUIRE(decoder.done());
            REQUIRE(decoder.result());
            CHECK(*decoder.result() == wire.size());
            CHECK(actual == expected);
            CHECK(override_calls::decoded == 2 * expected.size());

            std::vector<std::byte> bytes(wire.size());
            output_chunks          output_storage;
            auto                   sink = make_output_buffer(output_storage);
            override_calls::encoded     = 0;
            auto encoder                = make_resumable_encoder<Codec>(sink)(value);

            // Construction must suspend cleanly while the header has no output.
            REQUIRE_FALSE(encoder.done());
            CHECK_THROWS_AS(static_cast<void>(encoder.result()), std::logic_error);

            if (bytewise) {
                for (auto &byte : bytes) {
                    output_storage.emplace_back(&byte, 1);
                    encoder.resume();
                }
            } else {
                output_storage.emplace_back(bytes);
                encoder.resume();
            }
            REQUIRE(encoder.done());
            REQUIRE(encoder.result());
            CHECK(*encoder.result() == bytes.size());
            CHECK(override_calls::encoded == 2 * expected.size());
            std::map<std::uint64_t, std::uint64_t> encoded_values;
            REQUIRE(make_decoder(bytes)(encoded_values));
            CHECK(encoded_values == shifted);
        }
    };
    check(expected, shifted);
    auto indefinite         = as_indefinite{expected};
    auto shifted_indefinite = as_indefinite{shifted};
    check(indefinite, shifted_indefinite);
}

} // namespace

// These fixture codecs publish their result and completion counters only on success.
namespace cbor::tags {

template <typename Self> struct resumable_retry_traits<std::uint32_t, direct_integer_codec<Self>> {
    static constexpr bool encode = true;
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<std::uint32_t, header_integer_codec<Self>> {
    static constexpr bool encode = true;
    static constexpr bool decode = true;
};

} // namespace cbor::tags

TEST_SUITE("roundtrip/resumable") {

    TEST_CASE_TEMPLATE("indefinite string payloads reserve before unsized input and traverse once", T, std::string,
                       std::vector<std::byte>) {
        const T                expected(96, static_cast<typename T::value_type>(0x61));
        std::vector<std::byte> wire;
        REQUIRE(make_encoder(wire)(as_indefinite{expected}));
        using header_type = std::conditional_t<IsTextString<T>, as_text_any, as_bstr_any>;
        header_type outer;
        header_type child;
        auto        header_decoder = make_decoder(wire);
        REQUIRE(header_decoder(outer, child));
        REQUIRE(outer.indefinite);
        REQUIRE_FALSE(child.indefinite);
        REQUIRE(child.size == expected.size());
        std::list<std::byte> header(wire.cbegin(), header_decoder.tell());
        std::list<std::byte> payload(header_decoder.tell(), wire.cend());
        std::size_t          increments{};
        using chunk = std::ranges::subrange<counted_byte_iterator>;
        static_assert(!std::ranges::sized_range<chunk>);
        std::list<chunk> storage;
        auto             source = make_input_source(storage);
        T                actual;
        auto             operation = make_resumable_decoder(source)(actual);
        storage.emplace_back(counted_byte_iterator{.position = header.begin(), .increments = &increments},
                             counted_byte_iterator{.position = header.end(), .increments = &increments});
        operation.resume();
        REQUIRE_FALSE(operation.done());
        CHECK(actual.empty());
        CHECK(actual.capacity() >= expected.size());
        CHECK(increments == header.size());
        const auto capacity = actual.capacity();

        storage.emplace_back(counted_byte_iterator{.position = payload.begin(), .increments = &increments},
                             counted_byte_iterator{.position = payload.end(), .increments = &increments});

        operation.resume();
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        CHECK(actual == expected);
        CHECK(actual.capacity() == capacity);
        CHECK(increments == wire.size());
    }

    TEST_CASE_TEMPLATE("integer maps retain values across every encode and decode split", Map, signed_ordered_map, signed_unordered_map) {
        const Map expected{{-25, 24}, {256, 65536}, {std::numeric_limits<std::int64_t>::min(), std::numeric_limits<std::uint64_t>::max()}};
        auto      check = [&](auto &value) {
            std::vector<std::byte> wire;
            REQUIRE(make_encoder(wire)(value));
            const std::span<const std::byte> input{wire};
            for (std::size_t cut = 0; cut <= wire.size(); ++cut) {
                CAPTURE(cut);
                input_chunks input_storage;
                auto         source = make_input_source(input_storage);
                Map          actual;
                auto         decoder = make_resumable_decoder(source)(actual);
                input_storage.emplace_back(input.first(cut));
                decoder.resume();
                if (!decoder.done()) {
                    input_storage.emplace_back(input.subspan(cut));
                    decoder.resume();
                }
                REQUIRE(decoder.done());
                REQUIRE(decoder.result());
                CHECK(*decoder.result() == wire.size());
                CHECK(actual == expected);

                std::vector<std::byte> bytes(wire.size());
                output_chunks          output_storage;
                auto                   sink    = make_output_buffer(output_storage);
                auto                   encoder = make_resumable_encoder(sink)(value);
                output_storage.emplace_back(std::span{bytes}.first(cut));
                encoder.resume();
                if (!encoder.done()) {
                    output_storage.emplace_back(std::span{bytes}.subspan(cut));
                    encoder.resume();
                }
                REQUIRE(encoder.done());
                REQUIRE(encoder.result());
                CHECK(*encoder.result() == bytes.size());
                Map encoded_values;
                REQUIRE(make_decoder(bytes)(encoded_values));
                CHECK(encoded_values == expected);
            }
        };
        check(expected);
        auto indefinite = as_indefinite{expected};
        check(indefinite);
    }

    TEST_CASE("integer maps preserve ordinary key and value codec overrides") {
        check_integer_map_override<direct_integer_codec>(1000);
        check_integer_map_override<header_integer_codec>(2000);
    }

    TEST_CASE("maps preserve nested allocator propagation across input boundaries") {
        const std::map<std::string, std::vector<int>> expected{{"first key", {1, 24}}, {"second key", {256, 65536}}};
        std::vector<std::byte>                        wire;
        REQUIRE(make_encoder(wire)(as_indefinite{expected}));
        for (std::size_t cut = 0; cut <= wire.size(); ++cut) {
            CAPTURE(cut);
            std::pmr::monotonic_buffer_resource                    resource;
            std::pmr::map<std::pmr::string, std::pmr::vector<int>> actual{&resource};
            input_chunks                                           storage;
            auto                                                   source    = make_input_source(storage);
            auto                                                   operation = make_resumable_decoder(source)(actual);
            storage.emplace_back(std::span<const std::byte>{wire}.first(cut));
            operation.resume();
            if (!operation.done()) {
                storage.emplace_back(std::span<const std::byte>{wire}.subspan(cut));
                operation.resume();
            }
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == wire.size());
            REQUIRE(actual.size() == expected.size());
            auto expected_entry = expected.begin();
            for (const auto &[key, mapped] : actual) {
                CHECK(std::string{key} == expected_entry->first);
                CHECK(std::vector<int>{mapped.begin(), mapped.end()} == expected_entry->second);
                CHECK(key.get_allocator().resource() == &resource);
                CHECK(mapped.get_allocator().resource() == &resource);
                ++expected_entry;
            }
        }
    }

    TEST_CASE("integer maps consume admitted unsized chunks without an extra resume") {
        const signed_ordered_map expected{{-25, 256}, {65536, std::numeric_limits<std::uint64_t>::max()}};
        std::vector<std::byte>   wire;
        REQUIRE(make_encoder(wire)(as_indefinite{expected}));
        std::list<std::byte> bytes(wire.begin(), wire.end());
        const auto           middle = std::next(bytes.begin(), std::ssize(bytes) / 2);
        using chunk                 = std::ranges::subrange<std::list<std::byte>::iterator>;
        static_assert(!std::ranges::sized_range<chunk>);
        std::list<chunk>   storage;
        auto               source = make_input_source(storage);
        signed_ordered_map actual;
        auto               operation = make_resumable_decoder(source)(actual);
        storage.emplace_back(bytes.begin(), middle);
        storage.emplace_back(middle, bytes.end());
        operation.resume();
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        CHECK(actual == expected);
    }

    TEST_CASE_TEMPLATE("indefinite integer deques retain native limits across every input split", T, std::uint32_t, std::uint64_t,
                       std::int32_t, std::int64_t) {
        std::deque<T> expected{0, 24, 256, 65536, std::numeric_limits<T>::max()};
        if constexpr (std::is_signed_v<T>) {
            expected.push_back(-25);
            expected.push_back(std::numeric_limits<T>::min());
        }
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(as_indefinite{expected}));
        const std::span<const std::byte> input{bytes};

        for (std::size_t cut = 0; cut <= input.size(); ++cut) {
            CAPTURE(cut);
            input_chunks  storage;
            auto          source = make_input_source(storage);
            std::deque<T> actual;
            auto          indefinite = as_indefinite{actual};
            auto          operation  = make_resumable_decoder(source)(indefinite);
            storage.emplace_back(input.first(cut));
            operation.resume();
            if (!operation.done()) {
                storage.emplace_back(input.subspan(cut));
                operation.resume();
            }
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == bytes.size());
            CHECK(actual == expected);
        }
    }

    TEST_CASE("indefinite integers preserve direct and header codec dispatch") {
        check_indefinite_integer_override<direct_integer_codec>(1000);
        check_indefinite_integer_override<header_integer_codec>(2000);
    }

    TEST_CASE("indefinite integers cross admitted unsized chunks without an extra resume") {
        const std::vector<std::int64_t> expected{1, -25, 65536, std::numeric_limits<std::int64_t>::min()};
        std::vector<std::byte>          wire;
        REQUIRE(make_encoder(wire)(as_indefinite{expected}));
        std::list<std::byte> bytes(wire.begin(), wire.end());
        const auto           middle = std::next(bytes.begin(), std::ssize(bytes) / 2);
        using chunk                 = std::ranges::subrange<std::list<std::byte>::iterator>;
        static_assert(!std::ranges::sized_range<chunk>);
        std::list<chunk>          storage;
        auto                      source = make_input_source(storage);
        std::vector<std::int64_t> actual{99};
        auto                      operation = make_resumable_decoder(source)(actual);
        storage.emplace_back(bytes.begin(), middle);
        storage.emplace_back(middle, bytes.end());
        operation.resume();

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        std::vector<std::int64_t> appended{99};
        appended.insert(appended.end(), expected.begin(), expected.end());
        CHECK(actual == appended);
    }

    // Each of these elements is handled by a coroutine of its own. The call
    // stack must not get deeper with every one of them, whatever the compiler
    // makes of a coroutine handing over to the next
    TEST_CASE("many strings are written without piling up on the call stack") {
        const std::vector<std::string> names(100'000, "ab");

        std::vector<std::byte> reference;
        auto                   ordinary        = make_encoder(reference);
        const auto             ordinary_result = ordinary(names);
        REQUIRE(ordinary_result);

        // 9a 00 01 86 a0, then 62 61 62 for every string
        REQUIRE(reference.size() == 5 + 3 * names.size());

        std::vector<std::byte> output;
        auto                   encoder   = make_resumable_encoder(output);
        auto                   operation = encoder(names);

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == reference.size());
        CHECK(output == reference);
    }

    TEST_CASE("many strings are read without piling up on the call stack") {
        // 9a 00 03 0d 40, then 62 61 62 for every string
        std::vector<std::byte> wire{std::byte{0x9a}, std::byte{0x00}, std::byte{0x03}, std::byte{0x0d}, std::byte{0x40}};
        for (std::size_t index = 0; index < 200'000; ++index)
            wire.insert(wire.end(), {std::byte{0x62}, std::byte{0x61}, std::byte{0x62}});

        std::vector<std::string> names;
        auto                     decoder   = make_resumable_decoder(wire);
        auto                     operation = decoder(names);

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        CHECK(names == std::vector<std::string>(200'000, "ab"));
    }

    TEST_CASE("a large typed array is written to growing output without piling up on the call stack") {
        const std::vector<float> samples(100'000, 1.5F);

        std::vector<std::byte> reference;
        auto                   ordinary        = make_encoder<codec::typed_array>(reference);
        const auto             ordinary_result = ordinary(rfc8746::as_typed_array(samples));
        REQUIRE(ordinary_result);

        // The tag in 2 bytes, 5a 00 06 1a 80, then 4 bytes for every float
        REQUIRE(reference.size() == 2 + 5 + 4 * samples.size());

        std::vector<std::byte> output;
        auto                   encoder   = make_resumable_encoder<codec::typed_array>(output);
        auto                   operation = encoder(rfc8746::as_typed_array(samples));

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == reference.size());
        CHECK(output == reference);
    }
}
