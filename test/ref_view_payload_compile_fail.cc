#include <array>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <cstddef>
#include <memory>
#include <ranges>
#include <vector>

using namespace cbor::tags;

// A ref_view exposes its element type through range traits. Each tag still needs a payload.
using markers = std::array<static_tag<7>, 1>;
struct record {
    std::ranges::ref_view<markers> child;
};

#if !defined(CBOR_TAGS_NAMED_MAP)
constexpr auto cbor_tag(const record &) { return static_tag<8>{}; }
#endif

int main() {
    std::vector<std::byte> bytes;
    markers                items{};

#if defined(CBOR_TAGS_SHARED_PTR)
    auto value  = std::make_shared<std::ranges::ref_view<markers>>(items);
    auto result = make_encoder<codec::shared_ptr>(bytes)(value);
#else
    record value{std::views::all(items)};
#if defined(CBOR_TAGS_RESUMABLE_ENCODE)
    auto encoder = make_resumable_encoder(bytes);
#else
    auto encoder = make_encoder(bytes);
#endif

#if defined(CBOR_TAGS_NAMED_MAP)
    auto result = encoder(as_named_map{value});
#else
    auto result = encoder(value);
#endif
#endif
    (void)result;
}
