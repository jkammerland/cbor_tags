#include <array>
#include <cbor_tags/cbor_ranges.h>
#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <sstream>
#include <utility>
#include <vector>

using namespace cbor::tags;

struct stream_values {
    std::istream &input;

    template <typename Encoder> resumable<status_code> resumable_encode(Encoder &encoder) const {
#if defined(CBOR_RETRY_RANGE_ARRAY)
        auto range = as_array_range(std::ranges::istream_view<int>(input));
#elif defined(CBOR_RETRY_RANGE_MAP)
        auto pairs = std::ranges::istream_view<int>(input) | std::views::transform([](int n) { return std::pair{n, n + 10}; });
        auto range = as_map_range(pairs);
#elif defined(CBOR_RETRY_RANGE_TEXT)
        auto range = as_tstr_range(std::ranges::istream_view<char>(input));
#elif defined(CBOR_RETRY_RANGE_BYTES)
        auto range = as_bstr_range(std::ranges::istream_view<char>(input));
#elif defined(CBOR_RETRY_RANGE_BOUNDED)
        // The size is known, but a second traversal would still lose input.
        auto items = std::ranges::subrange(std::istream_iterator<int>{input}, std::istream_iterator<int>{}, 3);
        auto array = as_array_range(items);
        auto range = as_bounded_size<0, 3>(array);
#elif defined(CBOR_RETRY_RANGE_CONTAINER)
        auto items = std::ranges::subrange(std::istream_iterator<int>{input}, std::istream_iterator<int>{}, 3);
        auto range = std::ranges::ref_view{items};
#elif defined(CBOR_RETRY_RANGE_NESTED)
        // The map itself is replayable, but its mapped value reads from a stream.
        std::array entries{std::pair{1, as_array_range(std::ranges::istream_view<int>(input))}};
        auto       range = as_map_range(entries);
#endif
        co_return co_await encoder.retry(range);
    }
};

int main() {
    std::istringstream     input{"1 2 3"};
    stream_values          values{input};
    std::vector<std::byte> bytes;
    auto                   encoder   = make_resumable_encoder(bytes);
    auto                   operation = encoder(values);
    (void)operation;
}
