#include <array>
#include <cbor_tags/cbor_resumable_source.h>
#include <cstddef>
#include <cstdio>
#include <iterator>
#include <ranges>

int main() {
    const std::array bytes{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};

    // Both the chunk iterator and the byte iterator may support bidirectional
    // traversal while reporting input_iterator_tag to legacy algorithms.
    const auto chunk_at = [&](unsigned) -> const auto & { return bytes; };
    auto       chunks = std::views::iota(0U, 1U) | std::views::transform(chunk_at) | std::views::filter([](const auto &) { return true; });
    auto       outer  = cbor::tags::make_input_source(chunks);
    outer.commit(outer.begin());
    if (*outer.committed_position() != bytes.front())
        return 1;

    const auto byte_at = [&](unsigned i) -> decltype(auto) { return bytes[i]; };
    auto       view    = std::views::iota(0U, 4U) | std::views::transform(byte_at) | std::views::filter([](std::byte) { return true; });
    static_assert(std::ranges::bidirectional_range<decltype(view)>);

    // Grow only the admitted prefix, keeping all underlying iterators valid.
    auto input  = std::ranges::subrange{view.begin(), std::ranges::next(view.begin(), 2), 2};
    auto source = cbor::tags::make_input_source(input);
    static_assert(cbor::tags::ResumableInputSource<decltype(source)>);
    source.commit(source.end());

    input = std::ranges::subrange{view.begin(), view.end(), bytes.size()};
    source.refresh();

    const auto position = source.committed_position();
    if (position.offset() != 2 || source.remaining_size(position) != 2 || position == source.end())
        return 2;

    const auto first = *position;
    if (first != bytes[2]) {
        std::fprintf(stderr, "expected byte 3 after growth, got %u\n", std::to_integer<unsigned>(first));
        return 3;
    }
    return 0;
}
