#include <array>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <cstddef>
#include <iterator>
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

#if defined(CBOR_TAGS_CONST_PROJECTION)
// Borrowing the const view selects the projection that yields a bare tag.
struct projection {
    constexpr unsigned      operator()(int &) const { return 7; }
    constexpr static_tag<7> operator()(const int &) const { return {}; }
};
#elif defined(CBOR_TAGS_MARKER_PROXY)
// Resumable encoding materializes the marker before it can suspend.
struct marker_proxy {
    marker_proxy() = default;
    operator static_tag<7>() const { return {}; }
};

struct marker_iterator {
    using value_type      = static_tag<7>;
    using difference_type = std::ptrdiff_t;

    int position{};

    marker_proxy     operator*() const { return {}; }
    marker_iterator &operator++() {
        ++position;
        return *this;
    }
    void operator++(int) { ++*this; }
    bool operator==(const marker_iterator &) const = default;
};

static_assert(std::input_iterator<marker_iterator>);
#endif

int main() {
    std::vector<std::byte> bytes;

#if defined(CBOR_TAGS_CONST_PROJECTION)
    const auto items = std::array{1} | std::views::transform(projection{});
    record     value{as_indefinite{items}};
#elif defined(CBOR_TAGS_MARKER_PROXY)
    record value{std::ranges::subrange{marker_iterator{}, marker_iterator{1}, std::size_t{1}}};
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
