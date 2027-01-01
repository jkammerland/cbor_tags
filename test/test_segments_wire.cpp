#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_segments.h>
#include <cbor_tags/cbor_traversal.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

using namespace cbor::tags;

TEST_SUITE("cbor_wire/segments") {
    TEST_CASE("segmented items preserve shareable indices across a split tag header") {
        byte_segments segments;
        segments.append_owned_segment(to_bytes("d8"));
        segments.append_owned_segment(to_bytes("1c01"));
        const auto item = validate_item_segments(std::move(segments));
        REQUIRE(item);

        const auto             owner = std::make_shared<int>(2);
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder<codec::shared_ptr>(bytes)(*item, owner, owner));
        CHECK(bytes == to_bytes("d81c01d81c02d81d01"));

        std::shared_ptr<int> first, second, reference;
        REQUIRE(make_decoder<codec::shared_ptr>(bytes)(first, second, reference));
        CHECK(reference == second);
        CHECK(reference != first);
    }

    TEST_CASE("only a byte string can forward a segmented reference without its scope") {
        byte_segments segments;
        segments.append_owned_segment(to_bytes("d81d00"));
        const auto item = validate_item_segments(std::move(segments));
        REQUIRE(item);

        std::vector<std::byte> bytes;
        const auto             result = make_encoder<codec::shared_ptr>(bytes)(*item);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::unsupported_operation);
        CHECK(bytes.empty());

        REQUIRE(make_encoder<codec::shared_ptr>(bytes)(as_bstr(*item)));
        CHECK(bytes == to_bytes("43d81d00"));
    }

    TEST_CASE("segment structure checks remain distinct from strict item validation") {
        struct fixture {
            std::string_view hex;
            status_code      strict_status;
        };
        constexpr std::array cases{
            fixture{.hex = "61ff", .strict_status = status_code::invalid_utf8_sequence},
            fixture{.hex = "f800", .strict_status = status_code::malformed_structure},
            fixture{.hex = "6161", .strict_status = status_code::success},
            fixture{.hex = "f820", .strict_status = status_code::success},
        };

        for (const auto &test : cases) {
            CAPTURE(test.hex);
            const auto input = to_bytes(test.hex);
            const auto bytes = std::span<const std::byte>{input};

            // Transport splits do not change the permissive structural contract.
            for (std::size_t split = 0; split <= bytes.size(); ++split) {
                CAPTURE(split);
                byte_segments segments;
                segments.append_owned_segment(bytes.first(split));
                segments.append_owned_segment(bytes.subspan(split));

                // Keep two distinct descriptors, including empty boundary segments.
                REQUIRE(segments.size() == 2);
                REQUIRE(segments.front().size() == split);
                REQUIRE(segments.back().size() == bytes.size() - split);

                const auto item = validate_item_segments(std::move(segments));
                REQUIRE(item);
                CHECK(item->flatten() == input);
            }

            // The strict API additionally checks text and simple-value encodings.
            auto       decoder = make_decoder(input);
            const auto result  = validate_item(decoder);
            if (test.strict_status == status_code::success) {
                REQUIRE(result);
            } else {
                REQUIRE_FALSE(result);
                CHECK(result.error() == test.strict_status);
            }
        }
    }
}
