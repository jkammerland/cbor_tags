#include "test_util.h"

#include <cbor_tags/cbor_resumable.h>
#include <map>
#include <new>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

using namespace cbor::tags;

namespace {

template <typename Result> status_code status_of(const Result &result) { return result ? status_code::success : result.error(); }

// The ordinary decode into an owning destination is the reference for both decoders
template <typename Owning, typename MakeSink> void check_fails_like(const std::vector<std::byte> &wire, MakeSink make_sink) {
    Owning     owning{};
    const auto want = status_of(make_decoder(wire)(owning));
    REQUIRE(want != status_code::success);

    auto sink = make_sink();
    CHECK(status_of(make_decoder(wire)(sink)) == want);

    std::vector<std::byte> input(wire.begin(), wire.end());
    auto                   decoder   = make_resumable_decoder(input);
    auto                   operation = decoder(make_sink());
    REQUIRE(operation.done()); // everything needed to fail is there
    CHECK(status_of(operation.result()) == want);
}

} // namespace

TEST_SUITE("cbor_wire/sinks") {

    TEST_CASE("empty strings, chunks and containers never call the callback") {
        // h'', (_ ""), (_ h'', h'01'), [], {_ }
        const auto               wire = to_bytes("40"
                                                 "7fff"
                                                 "5f404101ff"
                                                 "80"
                                                 "bfff");
        std::vector<std::size_t> pieces;
        auto                     bytes = as_bstr_sink([&](std::span<const std::byte> piece) { pieces.push_back(piece.size()); });
        auto                     text  = as_tstr_sink([&](std::string_view piece) { pieces.push_back(piece.size()); });
        auto                     array = as_array_sink<int>([&](int) { pieces.push_back(0); });
        auto                     map   = as_map_sink<int, int>([&](int, int) { pieces.push_back(0); });

        auto decoder = make_decoder(wire);
        REQUIRE(decoder(bytes, text, bytes, array, map));
        CHECK(pieces == std::vector<std::size_t>{1});

        pieces.clear();
        std::vector<std::byte> input(wire.begin(), wire.end());
        auto                   resumable = make_resumable_decoder(input);
        auto                   operation = resumable(bytes, text, bytes, array, map);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(pieces == std::vector<std::size_t>{1});
    }

    TEST_CASE("a status_code callback stops the decode with its status") {
        const auto wire = to_bytes("43010203"
                                   "83010203");

        SUBCASE("ordinary") {
            std::vector<int> seen;
            auto             decoder = make_decoder(wire);
            const auto       result =
                decoder(as_bstr_sink([](std::span<const std::byte>) { return status_code::success; }), as_array_sink<int>([&](int value) {
                            seen.push_back(value);
                            return value == 2 ? status_code::size_limit_exceeded : status_code::success;
                        }));
            REQUIRE_FALSE(result);
            CHECK(result.error() == status_code::size_limit_exceeded);
            CHECK(seen == std::vector<int>{1, 2});
        }

        SUBCASE("resumable") {
            std::vector<std::byte> input(wire.begin(), wire.end());
            auto                   decoder = make_resumable_decoder(input);
            auto operation = decoder(as_bstr_sink([](std::span<const std::byte>) { return status_code::unexpected_group_size; }));
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::unexpected_group_size);
            CHECK(operation.committed_bytes() == 1); // the header, not the rejected piece
        }
    }

    TEST_CASE("sink exceptions preserve the public status mapping") {
        const auto wire            = to_bytes("63616263");
        auto       expected_status = status_code::error;
        void (*raise)()            = [] { throw std::runtime_error("rejected"); };

        SUBCASE("standard exception") {}
        SUBCASE("nonstandard exception") {
            raise = [] { throw 42; };
        }
        SUBCASE("allocation failure") {
            raise           = [] { throw std::bad_alloc{}; };
            expected_status = status_code::out_of_memory;
        }
        SUBCASE("length failure") {
            raise           = [] { throw std::length_error("rejected"); };
            expected_status = status_code::out_of_memory;
        }

        auto throwing = as_tstr_sink([raise](std::string_view) { raise(); });
        auto result   = make_decoder(wire)(throwing);
        REQUIRE_FALSE(result);
        CHECK(result.error() == expected_status);

        auto decoder   = make_resumable_decoder(wire);
        auto operation = decoder(throwing);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == expected_status);
    }

    TEST_CASE("sinks reject malformed and mismatched input like owning destinations") {
        // Wrong majors, chunks of the other string type, nested indefinite
        // chunks, a break between a key and its value, reserved length encodings
        for (const char *hex : {"01", "5f6161ff", "7f4161ff", "5f5fffff", "7f7fffff", "bf01ff", "5c", "5f5cff", "7f7cff", "9c", "bc"}) {
            CAPTURE(hex);
            const auto wire = to_bytes(hex);
            check_fails_like<std::vector<std::byte>>(wire, [] { return as_bstr_sink([](std::span<const std::byte>) {}); });
            check_fails_like<std::string>(wire, [] { return as_tstr_sink([](std::string_view) {}); });
            check_fails_like<std::vector<int>>(wire, [] { return as_array_sink<int>([](int) {}); });
            check_fails_like<std::map<int, int>>(wire, [] { return as_map_sink<int, int>([](int, int) {}); });
        }
    }

    TEST_CASE("truncated input leaves ordinary sinks incomplete and resumable sinks waiting") {
        for (const char *hex : {"430102", "5f4101", "6361", "8301", "9f01", "a101", "bf01"}) {
            CAPTURE(hex);
            const auto wire = to_bytes(hex);

            auto check = [&](auto make_sink) {
                auto decoder = make_decoder(wire);
                auto result  = decoder(make_sink());
                REQUIRE_FALSE(result);
                CHECK(result.error() == status_code::incomplete);

                std::vector<std::byte> input(wire.begin(), wire.end());
                auto                   resumable_decoder = make_resumable_decoder(input);
                auto                   operation         = resumable_decoder(make_sink());
                CHECK_FALSE(operation.done());
            };

            const auto major = to_bytes(hex).front() >> 5;
            if (major == std::byte{2})
                check([] { return as_bstr_sink([](std::span<const std::byte>) {}); });
            else if (major == std::byte{3})
                check([] { return as_tstr_sink([](std::string_view) {}); });
            else if (major == std::byte{4})
                check([] { return as_array_sink<int>([](int) {}); });
            else
                check([] { return as_map_sink<int, int>([](int, int) {}); });
        }
    }
}
