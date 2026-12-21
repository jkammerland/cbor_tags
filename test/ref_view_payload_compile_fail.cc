#include "range_payload_fixtures.h"

#include <array>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <cstddef>
#include <memory>
#include <ranges>
#include <vector>

using namespace cbor::tags;

template <typename Child> struct record {
    Child child;
};

#if !defined(CBOR_TAGS_NAMED_MAP)
template <typename Child> constexpr auto cbor_tag(const record<Child> &) { return static_tag<8>{}; }
#endif

int main() {
    std::vector<std::byte> bytes;

#if defined(CBOR_TAGS_CONST_PROJECTION)
    const auto items = std::array{1} | std::views::transform(range_payload::project_integer<false>{});
    record     value{as_indefinite{items}};
#elif defined(CBOR_TAGS_MARKER_PROXY)
    static_tag<7> marker;
    record        value{range_payload::one_proxy(marker)};
#elif defined(CBOR_TAGS_PROJECTED_PROXY)
    auto   items = std::views::single(7) | std::views::transform(range_payload::project_integer<true>{});
    record value{range_payload::one_proxy(items)};
#else
    // A ref_view exposes its element type through range traits.
    using markers = std::array<static_tag<7>, 1>;
    markers items{};
#if defined(CBOR_TAGS_SHARED_PTR)
    auto value = std::make_shared<std::ranges::ref_view<markers>>(items);
#else
    record value{std::views::all(items)};
#endif
#endif

#if defined(CBOR_TAGS_SHARED_PTR)
    auto encoder = make_encoder<codec::shared_ptr>(bytes);
#elif defined(CBOR_TAGS_RESUMABLE_ENCODE)
    auto encoder = make_resumable_encoder(bytes);
#else
    auto encoder = make_encoder(bytes);
#endif

#if defined(CBOR_TAGS_NAMED_MAP)
    auto result = encoder(as_named_map{value});
#else
    auto result = encoder(value);
#endif
    (void)result;
}
