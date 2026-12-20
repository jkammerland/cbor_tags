#include "test_util.h"

#include <cbor_tags/cbor_ranges.h>
#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <list>
#include <ranges>
#include <span>
#include <sstream>
#include <string_view>
#include <utility>
#include <vector>

using namespace cbor::tags;

namespace {

template <bool Retry, typename Range> struct range_hook {
    Range &range;

    template <typename Encoder> resumable<status_code> resumable_encode(Encoder &encoder) const {
        if constexpr (Retry)
            return encoder.retry(range);
        else
            return encoder(range);
    }
};

template <bool Retry, typename MakeRange> void check_range_splits(std::string_view hex, MakeRange make_range) {
    const auto expected = to_bytes(hex);
    for (std::size_t split = 0; split <= expected.size(); ++split) {
        CAPTURE(hex);
        CAPTURE(split);

        // A new stream for each split prevents one trial consuming another's input.
        std::istringstream input{"1 2 3"};
        auto               range = make_range(input);
        static_assert(std::ranges::forward_range<decltype(range.range_)> == Retry);
        range_hook<Retry, decltype(range)> value{range};

        std::vector<std::byte>          output(expected.size());
        std::list<std::span<std::byte>> storage{std::span{output}.first(split)};
        auto                            encoder   = make_resumable_encoder(storage);
        auto                            operation = encoder(value);
        if (split < expected.size()) {
            REQUIRE_FALSE(operation.done());
            if constexpr (Retry)
                CHECK(operation.committed_bytes() == 0);

            storage.emplace_back(std::span{output}.subspan(split));
            REQUIRE(operation.resume() == resume_state::done);
        }

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(operation.committed_bytes() == expected.size());
        CHECK(output == expected);
    }
}

} // namespace

TEST_SUITE("cbor_wire/resumable") {

    TEST_CASE("a hook delegates single-pass ranges without losing elements at any output split") {
        check_range_splits<false>("9f010203ff", [](auto &input) { return as_array_range(std::ranges::istream_view<int>(input)); });
        check_range_splits<false>("bf010b020c030dff", [](auto &input) {
            return as_map_range(std::ranges::istream_view<int>(input) | std::views::transform([](int n) { return std::pair{n, n + 10}; }));
        });
        check_range_splits<false>("7f6231326133ff", [](auto &input) { return as_tstr_range(std::ranges::istream_view<char>(input), 2); });
        check_range_splits<false>("5f4231324133ff", [](auto &input) { return as_bstr_range(std::ranges::istream_view<char>(input), 2); });
    }

    TEST_CASE("a hook retries forward ranges from the beginning at every output split") {
        check_range_splits<true>(
            "9f010203ff", [](auto &) { return as_array_range(std::views::iota(1, 4) | std::views::filter([](int) { return true; })); });
        check_range_splits<true>("a3010b020c030d", [](auto &) {
            return as_map_range(std::views::iota(1, 4) | std::views::transform([](int n) { return std::pair{n, n + 10}; }));
        });
        check_range_splits<true>("63313233", [](auto &) { return as_tstr_range(std::string_view{"123"}); });
        check_range_splits<true>("43313233", [](auto &) { return as_bstr_range(std::string_view{"123"}); });
    }
}
