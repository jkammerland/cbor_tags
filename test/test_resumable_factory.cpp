#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec/typed_array.h>
#include <cstddef>
#include <cstdint>
#include <list>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <vector>

using namespace cbor::tags;

namespace {
using input_chunks  = std::list<std::span<const std::byte>>;
using output_chunks = std::list<std::span<std::byte>>;

struct typed_record {
    std::string                         name;
    rfc8746::typed_array<std::uint32_t> values;
};

// An ordinary customization commits only when its entire item succeeds.
struct ordinary_text {
    std::string                      value;
    template <typename Encoder> auto encode(Encoder &encoder) const { return encoder(value); }
};
} // namespace

namespace cbor::tags {
template <> struct resumable_retry_traits<ordinary_text> {
    static constexpr bool encode = true;
    static constexpr bool decode = false;
};
} // namespace cbor::tags

TEST_SUITE("roundtrip/resumable_factory") {
    TEST_CASE("named decoder accepts empty batches and vector descriptor growth") {
        const std::vector<std::string> expected{"first", std::string(256, 'x'), "last"};
        std::vector<std::byte>         encoded;
        REQUIRE(make_encoder(encoded)(expected));
        const auto bytes = std::span<const std::byte>{encoded};

        std::vector<std::span<const std::byte>> chunks;
        chunks.reserve(1);
        auto                     decoder = make_resumable_decoder(chunks);
        std::vector<std::string> actual;
        auto                     operation = decoder(actual);
        chunks.emplace_back(bytes.first(0));
        CHECK(operation.resume() == resume_state::need_input);
        CHECK(chunks.size() == 1);

        const std::array batch{bytes.first(0), bytes.first(1), bytes.subspan(1, 1)};
        chunks.insert(chunks.end(), batch.begin(), batch.end());
        CHECK(operation.resume() == resume_state::need_input);
        CHECK(chunks.size() == 4);
        for (std::size_t offset = 2; offset < bytes.size(); ++offset) {
            chunks.emplace_back(bytes.subspan(offset, 1));
            operation.resume();
        }

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == bytes.size());
        CHECK(actual == expected);
        CHECK(chunks.size() == bytes.size() + 2);
        CHECK(operation.remaining_input().empty());
    }

    TEST_CASE("named decoder continues through prepopulated fixed descriptor storage") {
        const std::uint32_t    first  = 24;
        const std::string      second = "next item";
        std::vector<std::byte> encoded;
        auto                   ordinary = make_encoder(encoded);
        REQUIRE(ordinary(first));
        const auto first_size = encoded.size();
        REQUIRE(ordinary(second));
        const auto bytes = std::span<const std::byte>{encoded};
        std::array descriptors{bytes.first(first_size), bytes.subspan(first_size)};
        auto       storage = std::span{descriptors};
        auto       decoder = make_resumable_decoder(storage);

        {
            std::uint32_t actual{};
            auto          operation = decoder(actual);
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(actual == first);
            CHECK(*operation.result() == first_size);
            CHECK(std::ranges::distance(operation.remaining_input()) == static_cast<std::ptrdiff_t>(bytes.size() - first_size));

            // Completion alone does not release the shared cursor.
            std::string other = "untouched";
            CHECK_THROWS_AS((void)decoder(other), std::logic_error);
            CHECK(other == "untouched");
        }

        std::string actual;
        auto        operation = decoder(actual);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(actual == second);
        CHECK(*operation.result() == bytes.size() - first_size);
        CHECK(operation.remaining_input().empty());
    }

    TEST_CASE("named encoder reports per-operation committed bytes across sequential calls") {
        const std::uint32_t        first  = 65536;
        const std::string          second = "second";
        std::array<std::byte, 128> bytes{};
        std::array                 descriptors{std::span{bytes}.first(2), std::span{bytes}.subspan(2)};
        auto                       storage = std::span{descriptors};
        auto                       encoder = make_resumable_encoder(storage);

        const auto first_size = [&] {
            auto operation = encoder(first);
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK_THROWS_AS((void)encoder(second), std::logic_error);
            return operation.committed_bytes();
        }();

        auto operation = encoder(second);
        REQUIRE(operation.done());
        REQUIRE(operation.result());

        // 65536 is 1a 00 01 00 00 and "second" is 66 73 65 63 6f 6e 64. Each
        // operation counts its own bytes: 5 and 7, not the 12 in the storage
        CHECK(first_size == 5);
        CHECK(operation.committed_bytes() == 7);
        CHECK(to_hex(std::span<const std::byte>{bytes}.first(12)) == "1a00010000667365636f6e64");

        auto first_view  = std::span<const std::byte>{bytes}.first(first_size);
        auto second_view = std::span<const std::byte>{bytes}.subspan(first_size, operation.committed_bytes());
        CHECK(first_view.end() == second_view.begin());
        CHECK(static_cast<std::size_t>(std::ranges::distance(first_view)) + *operation.result() +
                  static_cast<std::size_t>(std::ranges::distance(operation.remaining_output())) ==
              bytes.size());

        // Callers inspect their own retained storage using the committed counts.
        std::uint32_t first_actual{};
        std::string   second_actual;
        REQUIRE(make_decoder(first_view)(first_actual));
        REQUIRE(make_decoder(second_view)(second_actual));
        CHECK(first_actual == first);
        CHECK(second_actual == second);
    }

    TEST_CASE("named encoder excludes tentative ordinary writes and unused capacity") {
        const ordinary_text        expected{"ordinary item spanning output buffers"};
        std::array<std::byte, 2>   first{};
        std::array<std::byte, 128> second{};
        output_chunks              chunks;
        auto                       encoder   = make_resumable_encoder(chunks);
        auto                       operation = encoder(expected);

        chunks.emplace_back(first);
        CHECK(operation.resume() == resume_state::need_output);
        CHECK(operation.committed_bytes() == 0);
        chunks.emplace_back();
        CHECK(operation.resume() == resume_state::need_output);
        CHECK(chunks.size() == 2);
        chunks.emplace_back(second);
        REQUIRE(operation.resume() == resume_state::done);
        REQUIRE(operation.result());
        REQUIRE(operation.committed_bytes() <= first.size() + second.size());
        auto        joined   = std::views::join(chunks);
        const auto  count    = static_cast<std::ranges::range_difference_t<decltype(joined)>>(operation.committed_bytes());
        auto        produced = std::ranges::subrange(joined.begin(), std::ranges::next(joined.begin(), count));
        std::string actual;
        auto        decoder = make_decoder(produced);
        REQUIRE(decoder(actual));
        CHECK(actual == expected.value);
        CHECK(decoder.tell() == produced.end());
        CHECK(*operation.result() < first.size() + second.size());
    }

    TEST_CASE("named factories combine strict integer options with typed array codecs") {
        const typed_record     expected{.name   = "typed",
                                        .values = rfc8746::typed_array<std::uint32_t>{std::vector<std::uint32_t>{1, 24, 65536}}};
        std::vector<std::byte> reference;
        REQUIRE(make_encoder_with_options<strict_integer_decoder_options, codec::typed_array>(reference)(expected));

        // Independently decode factory output using the ordinary codec and options.
        std::vector<std::byte> bytes(reference.size());
        output_chunks          outputs;
        auto                   encoder  = make_resumable_encoder_with_options<strict_integer_decoder_options, codec::typed_array>(outputs);
        auto                   encoding = encoder(expected);
        for (auto &byte : bytes) {
            outputs.emplace_back(&byte, 1);
            encoding.resume();
        }
        REQUIRE(encoding.done());
        REQUIRE(encoding.result());
        CHECK(*encoding.result() == reference.size());
        typed_record decoded;
        REQUIRE(make_decoder_with_options<strict_integer_decoder_options, codec::typed_array>(bytes)(decoded));
        CHECK(decoded.name == expected.name);
        CHECK(decoded.values.values() == expected.values.values());

        // Decode independently produced ordinary bytes through the named factory.
        input_chunks inputs;
        auto         decoder = make_resumable_decoder_with_options<strict_integer_decoder_options, codec::typed_array>(inputs);
        typed_record actual;
        auto         decoding = decoder(actual);
        for (const auto &byte : reference) {
            inputs.emplace_back(&byte, 1);
            decoding.resume();
        }
        REQUIRE(decoding.done());
        REQUIRE(decoding.result());
        CHECK(*decoding.result() == reference.size());
        CHECK(actual.name == expected.name);
        CHECK(actual.values.values() == expected.values.values());
    }

    TEST_CASE("named factory keeps a truncated typed value waiting until it is cancelled") {
        const std::string      expected = "incomplete text";
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder(bytes)(expected));
        input_chunks chunks;
        auto         decoder = make_resumable_decoder(chunks);
        std::string  actual;
        auto         operation = decoder(actual);
        chunks.emplace_back(std::span<const std::byte>{bytes}.first(bytes.size() - 1));
        REQUIRE(operation.resume() == resume_state::need_input);
        CHECK_THROWS_AS((void)decoder(actual), std::logic_error);
        CHECK(actual == expected.substr(0, expected.size() - 1));

        operation.cancel();
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == status_code::cancelled);
        CHECK(actual == expected.substr(0, expected.size() - 1));
    }
}
