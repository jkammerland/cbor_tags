#include "test_util.h"

#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_lazy_tags.h>
#include <cbor_tags/codec/custom_1.h>
#include <cbor_tags/codec/typed_array.h>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <doctest/doctest.h>
#include <iterator>
#include <map>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

using namespace cbor::tags;

namespace {

using cbor::tags::test::detail::allocation_failure_guard;
using cbor::tags::test::detail::fail_test_allocations;

struct accept_any_tag {
    bool operator()(std::uint64_t) const { return true; }
};

struct lazy_tag_leaf {
    std::uint64_t id{};
    std::string   name;
};

struct lazy_tag_payload {
    lazy_tag_leaf              leaf;
    std::vector<int>           values;
    std::map<std::string, int> lookup;
};

struct lazy_compact_payload {
    std::uint16_t    id{};
    std::string      label;
    std::vector<int> values;

    bool operator==(const lazy_compact_payload &) const = default;
};

enum class lazy_report_state : std::uint8_t { idle, active, degraded };

struct lazy_report_event {
    static constexpr std::uint64_t cbor_tag = 60130;

    std::string                                   name;
    std::variant<std::int64_t, std::string, bool> value;
    std::optional<std::string>                    unit;

    bool operator==(const lazy_report_event &) const = default;
};

struct lazy_report_detail {
    static constexpr std::uint64_t cbor_tag = 60131;

    std::uint32_t                           code{};
    std::map<std::string, std::vector<int>> channels;

    bool operator==(const lazy_report_detail &) const = default;
};

using lazy_report_result = std::variant<std::int64_t, std::string, std::vector<std::byte>, lazy_report_detail>;

struct lazy_report {
    lazy_report_state                       state{};
    std::optional<std::string>              note;
    std::vector<lazy_report_event>          events;
    lazy_report_result                      result;
    std::map<std::string, std::vector<int>> history;

    bool operator==(const lazy_report &) const = default;
};

std::vector<std::byte> make_deeply_nested_tag(std::size_t depth) {
    std::vector<std::byte> buffer;
    buffer.reserve(depth + 4);
    for (std::size_t index = 0; index < depth; ++index) {
        buffer.push_back(std::byte{0x81});
    }
    buffer.push_back(std::byte{0xD8});
    buffer.push_back(std::byte{0x64});
    buffer.push_back(std::byte{0x18});
    buffer.push_back(std::byte{0x2A});
    return buffer;
}

template <typename Buffer>
concept CanFindStaticTags = requires(Buffer &&buffer) { find_tags<100>(std::forward<Buffer>(buffer)); };

template <typename Buffer>
concept CanFindRuntimeTags = requires(Buffer &&buffer) { find_tags(std::forward<Buffer>(buffer), accept_any_tag{}); };

template <typename Ptr> struct lazy_tag_byte_iterator {
    Ptr p{};

    using value_type        = std::byte;
    using difference_type   = std::ptrdiff_t;
    using iterator_category = std::bidirectional_iterator_tag;
    using iterator_concept  = std::bidirectional_iterator_tag;

    decltype(auto) operator*() const { return *p; }

    lazy_tag_byte_iterator &operator++() {
        ++p;
        return *this;
    }

    lazy_tag_byte_iterator operator++(int) {
        auto copy = *this;
        ++(*this);
        return copy;
    }

    lazy_tag_byte_iterator &operator--() {
        --p;
        return *this;
    }

    lazy_tag_byte_iterator operator--(int) {
        auto copy = *this;
        --(*this);
        return copy;
    }

    friend bool operator==(lazy_tag_byte_iterator lhs, lazy_tag_byte_iterator rhs) { return lhs.p == rhs.p; }
};

// These overloads would win if the payload subrange selected its decoder through ADL.
using lazy_iterator_subrange                = std::ranges::subrange<lazy_tag_byte_iterator<const std::byte *>>;
void make_decoder(lazy_iterator_subrange &) = delete;

template <template <typename> typename Extension> void make_decoder(lazy_iterator_subrange &) = delete;

struct lazy_tag_distinct_const_iterator_view : std::ranges::view_interface<lazy_tag_distinct_const_iterator_view> {
    std::byte  *first{};
    std::size_t count{};

    lazy_tag_distinct_const_iterator_view() = default;
    lazy_tag_distinct_const_iterator_view(std::byte *data, std::size_t size) : first(data), count(size) {}

    lazy_tag_byte_iterator<std::byte *>       begin() { return {first}; }
    lazy_tag_byte_iterator<std::byte *>       end() { return {first + count}; }
    lazy_tag_byte_iterator<const std::byte *> begin() const { return {first}; }
    lazy_tag_byte_iterator<const std::byte *> end() const { return {first + count}; }
};

} // namespace

namespace cbor::tags::test::detail {
void set_test_allocation_failure(bool enabled) noexcept { fail_test_allocations = enabled; }
} // namespace cbor::tags::test::detail

void *operator new(std::size_t size) {
    if (fail_test_allocations) {
        throw std::bad_alloc{};
    }
    if (void *ptr = std::malloc(size == 0 ? 1 : size)) {
        return ptr;
    }
    throw std::bad_alloc{};
}

void *operator new[](std::size_t size) {
    if (fail_test_allocations) {
        throw std::bad_alloc{};
    }
    if (void *ptr = std::malloc(size == 0 ? 1 : size)) {
        return ptr;
    }
    throw std::bad_alloc{};
}

void operator delete(void *ptr) noexcept { std::free(ptr); }
void operator delete[](void *ptr) noexcept { std::free(ptr); }
void operator delete(void *ptr, std::size_t) noexcept { std::free(ptr); }
void operator delete[](void *ptr, std::size_t) noexcept { std::free(ptr); }

static_assert(CanFindStaticTags<std::vector<std::byte> &>);
static_assert(CanFindStaticTags<const std::vector<std::byte> &>);
static_assert(CanFindStaticTags<std::span<const std::byte> &>);
static_assert(!CanFindStaticTags<std::vector<std::byte>>);
static_assert(!CanFindStaticTags<std::span<const std::byte>>);
static_assert(!CanFindRuntimeTags<std::vector<std::byte>>);
static_assert(!CanFindStaticTags<std::ranges::owning_view<std::vector<std::byte>> &>);
static_assert(std::ranges::view<lazy_tag_distinct_const_iterator_view>);
static_assert(CborInputBuffer<lazy_tag_distinct_const_iterator_view>);
static_assert(CanFindStaticTags<lazy_tag_distinct_const_iterator_view &>);

using lazy_tag_byte_vector        = std::vector<std::byte>;
using lazy_tag_byte_subrange      = std::ranges::subrange<lazy_tag_byte_vector::const_iterator>;
using lazy_tag_mutable_span_match = tag_match<std::span<std::byte>>;
using lazy_tag_mutable_payload    = decltype(std::declval<lazy_tag_mutable_span_match &>().payload_range());
static_assert(CanFindStaticTags<lazy_tag_byte_subrange &>);
static_assert(!CanFindStaticTags<lazy_tag_byte_subrange>);
static_assert(!std::is_aggregate_v<lazy_tag_mutable_span_match>);
static_assert(!std::assignable_from<decltype(*std::declval<lazy_tag_mutable_span_match &>().payload_range().begin()), std::byte>);
static_assert(!std::assignable_from<decltype(*std::declval<lazy_tag_mutable_payload &>().range.begin()), std::byte>);

namespace {

[[nodiscard]] auto make_static_tags_from_local_span(const lazy_tag_byte_vector &buffer) {
    std::span<const std::byte> span{buffer.data(), buffer.size()};
    return find_tags<100>(span);
}

[[nodiscard]] auto make_runtime_tags_from_local_subrange(const lazy_tag_byte_vector &buffer) {
    lazy_tag_byte_subrange subrange{buffer.begin(), buffer.end()};
    return find_tags(subrange, [](std::uint64_t tag) { return tag == 100; });
}

} // namespace

TEST_CASE("lazy tag scanner keeps local span descriptors alive") {
    auto buffer = to_bytes("d864182a");
    auto view   = make_static_tags_from_local_span(buffer);
    auto it     = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 100);
    CHECK_EQ(to_hex(it->payload_span()), "182a");

    ++it;
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::success);
}

TEST_CASE("lazy tag scanner keeps local subrange descriptors alive") {
    auto buffer = to_bytes("d864182a");
    auto view   = make_runtime_tags_from_local_subrange(buffer);
    auto it     = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 100);
    CHECK_EQ(to_hex(it->payload_range()), "182a");

    int decoded{};
    CHECK(it->decode(decoded));
    CHECK_EQ(decoded, 42);

    ++it;
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::success);
}

TEST_CASE("lazy tag scanner view construction does not copy buffer contents") {
    auto buffer = to_bytes("d864182a");
    bool threw  = false;

    {
        allocation_failure_guard guard;
        try {
            auto vector_view = find_tags<100>(buffer);

            std::span<const std::byte> span{buffer.data(), buffer.size()};
            auto                       span_view = find_tags<100>(span);

            lazy_tag_byte_subrange subrange{buffer.begin(), buffer.end()};
            auto                   subrange_view = find_tags<100>(subrange);

            (void)vector_view;
            (void)span_view;
            (void)subrange_view;
        } catch (...) { threw = true; }
    }

    CHECK(!threw);
}

TEST_CASE("lazy tag scanner finds matching tags in nested arrays and maps") {
    auto buffer = to_bytes("82d864182aa101d8c863616263");

    auto                     view = find_tags<100, 200>(buffer);
    std::vector<uint64_t>    tags;
    std::vector<std::string> payloads;
    for (const auto &match : view) {
        tags.push_back(match.tag());
        payloads.push_back(to_hex(match.payload_range()));
    }

    CHECK_EQ(tags, (std::vector<std::uint64_t>{100, 200}));
    CHECK_EQ(payloads, (std::vector<std::string>{"182a", "63616263"}));
    CHECK_EQ(view.status(), status_code::success);
}

TEST_CASE("lazy tag scanner validates a shared array only once while yielding a tag chain") {
    constexpr std::size_t  depth = 32;
    std::vector<std::byte> buffer;
    auto                   enc = make_encoder(buffer);
    for (std::size_t n = 0; n < depth; ++n) {
        REQUIRE(enc(static_tag<100>{}));
    }
    const auto array_offset = buffer.size();
    REQUIRE(enc(std::vector<int>(1024, 1)));

    // Count array reads separately from the tag headers visited by the walker.
    std::size_t array_reads{};
    auto        count_reads = [&](const std::byte &byte) {
        if (&byte >= buffer.data() + array_offset) {
            ++array_reads;
        }
        return byte;
    };

    auto input = buffer | std::views::transform(count_reads);
    auto view  = find_tags<100>(input);

    std::size_t matches{}, first_reads{};
    {
        allocation_failure_guard guard;
        for (auto it = view.begin(); it != view.end(); ++it) {
            if (matches == 0) {
                first_reads = array_reads;
            }
            ++matches;
        }
    }

    CHECK_EQ(matches, depth);
    CHECK_GT(first_reads, 0U);
    CHECK_EQ(array_reads, first_reads);
    CHECK_EQ(view.status(), status_code::success);
}

TEST_CASE("lazy tag scanner keeps filtered chains separate across containers and siblings") {
    std::vector<std::byte> buffer;
    auto                   enc = make_encoder(buffer);
    REQUIRE(enc(static_tag<100>{}, static_tag<101>{}, static_tag<102>{}, as_array{2}, static_tag<103>{}, static_tag<104>{}, 7, 8));
    REQUIRE(enc(static_tag<105>{}, static_tag<106>{}, 9));

    std::deque<std::byte>      input(buffer.begin(), buffer.end());
    std::vector<std::uint64_t> visited;
    auto                       view = find_tags(input, [&](std::uint64_t tag) {
        visited.push_back(tag);
        return tag % 2 == 0;
    });

    auto it = view.begin();
    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 100);
    CHECK_EQ(visited, (std::vector<std::uint64_t>{100}));

    ++it;
    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 102);
    int first{}, second{};
    REQUIRE(it->make_decoder()(as_array{2}, static_tag<103>{}, static_tag<104>{}, first, second));
    CHECK_EQ(first, 7);
    CHECK_EQ(second, 8);

    // The inner payload must stop before the second array entry.
    ++it;
    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 104);
    int value{};
    REQUIRE(it->decode(value));
    CHECK_EQ(value, 7);
    const auto extra = it->make_decoder()(value, second);
    REQUIRE_FALSE(extra);
    CHECK_EQ(extra.error(), status_code::incomplete);

    ++it;
    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 106);
    REQUIRE(it->decode(value));
    CHECK_EQ(value, 9);

    ++it;
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::success);
    CHECK_EQ(visited, (std::vector<std::uint64_t>{100, 101, 102, 103, 104, 105, 106}));
}

TEST_CASE("lazy tag scanner stops at an incomplete sibling after a filtered tag chain") {
    std::vector<std::byte> buffer;
    auto                   enc = make_encoder(buffer);
    REQUIRE(enc(static_tag<100>{}, static_tag<101>{}, 7, static_tag<102>{}, static_tag<100>{}));

    auto view = find_tags<100>(buffer);
    auto it   = view.begin();
    REQUIRE(it != view.end());
    int value{};
    REQUIRE(it->make_decoder()(static_tag<101>{}, value));
    CHECK_EQ(value, 7);
    CHECK_EQ(view.status(), status_code::success);

    ++it;
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::incomplete);
}

TEST_CASE("lazy tag scanner supports runtime predicates and decodes only matching payloads") {
    auto buffer = to_bytes("82d864182aa101d8c863616263");

    auto view = find_tags(buffer, [](std::uint64_t tag) { return tag > 150; });
    auto it   = view.begin();
    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 200);

    std::string decoded;
    CHECK(it->decode(decoded));
    CHECK_EQ(decoded, "abc");

    auto dec                    = it->make_decoder();
    using match_decode_result   = decltype(it->decode(decoded));
    using decoder_call_result   = decltype(dec(decoded));
    using decoder_decode_result = decltype(dec.decode(decoded));
    static_assert(std::same_as<match_decode_result, decoder_call_result>);
    static_assert(std::same_as<decoder_call_result, decoder_decode_result>);

    decoded.clear();
    CHECK(dec.decode(decoded));
    CHECK_EQ(decoded, "abc");
}

TEST_CASE("each call on a lazy payload decoder starts at the tagged item's first byte") {
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder(bytes)(static_tag<100>{}, wrap_as_array{7, 8}));

    auto matches = find_tags<100>(bytes);
    auto it      = matches.begin();
    REQUIRE(it != matches.end());
    auto read = it->make_decoder();

    // Reading the header alone leaves the complete array available on the next call.
    REQUIRE(read(as_array{2}));
    int first{}, second{};
    REQUIRE(read(as_array{2}, first, second));
    CHECK_EQ(first, 7);
    CHECK_EQ(second, 8);

    ++it;
    CHECK(it == matches.end());
    CHECK_FALSE(matches.failed());
}

TEST_CASE("lazy tag payload decoder accepts opt-in codec mixins") {
    std::vector<std::int32_t> values{1, -2, 3};
    std::vector<std::byte>    buffer;
    auto                      enc = make_encoder<codec::typed_array>(buffer);
    REQUIRE(enc(make_tag_pair(static_tag<100>{}, rfc8746::as_typed_array(values))));

    auto view = find_tags<100>(buffer);
    auto it   = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 100);

    auto                               payload_decoder = it->make_decoder<codec::typed_array>();
    rfc8746::typed_array<std::int32_t> decoded;
    REQUIRE(payload_decoder(decoded));
    CHECK_EQ(decoded.values(), values);

    rfc8746::typed_array<std::int32_t> decoded_via_match;
    REQUIRE(it->decode<codec::typed_array>(decoded_via_match));
    CHECK_EQ(decoded_via_match.values(), values);
}

TEST_CASE("lazy tag payload decoder accepts compact tagged payloads") {
    using namespace cbor::tags::custom_1;

    const lazy_compact_payload payload{.id = 7, .label = "ready", .values = {1, -2, 3}};

    std::vector<std::byte> buffer;
    auto                   enc = make_encoder<codec::custom_1>(buffer);
    REQUIRE(enc(as_ref(static_tag<1001>{}, payload)));

    auto view = find_tags<1001>(buffer);
    auto it   = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 1001);

    lazy_compact_payload decoded_via_decoder{};
    auto                 payload_decoder = it->make_decoder<codec::custom_1>();
    REQUIRE(payload_decoder(as_payload(decoded_via_decoder)));
    CHECK(decoded_via_decoder == payload);

    lazy_compact_payload decoded_via_match{};
    auto                 payload_ref = as_payload(decoded_via_match);
    REQUIRE(it->decode<codec::custom_1>(payload_ref));
    CHECK(decoded_via_match == payload);

    lazy_compact_payload full_envelope_decoded{};
    auto                 full_envelope_ref    = as_ref(static_tag<1001>{}, full_envelope_decoded);
    auto                 full_envelope_result = it->decode<codec::custom_1>(full_envelope_ref);
    REQUIRE_FALSE(full_envelope_result);
    CHECK_EQ(full_envelope_result.error(), status_code::no_match_for_tag_on_buffer);
}

TEST_CASE("lazy tag scanner exposes contiguous payload spans") {
    auto buffer = to_bytes("d864182a");
    auto view   = find_tags<100>(buffer);
    auto it     = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(to_hex(it->payload_span()), "182a");
}

TEST_CASE("lazy tag scanner accepts const lvalue buffers") {
    const auto buffer = to_bytes("d864182a");
    auto       view   = find_tags<100>(buffer);
    auto       it     = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 100);
    CHECK_EQ(to_hex(it->payload_span()), "182a");
}

TEST_CASE("lazy tag scanner supports views with distinct const and mutable iterators") {
    auto                                  buffer = to_bytes("d864182a");
    lazy_tag_distinct_const_iterator_view input{buffer.data(), buffer.size()};

    auto view = find_tags<100>(input);
    auto it   = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 100);
    CHECK_EQ(to_hex(it->payload_range()), "182a");

    int decoded{};
    REQUIRE(it->decode(decoded));
    CHECK_EQ(decoded, 42);

    ++it;
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::success);
}

TEST_CASE("lazy payload decoders ignore factories in the iterator namespace") {
    std::vector<std::byte> bytes;
    auto                   enc = make_encoder(bytes);
    REQUIRE(enc(static_tag<100>{}, 42));

    lazy_tag_distinct_const_iterator_view input{bytes.data(), bytes.size()};
    auto                                  matches = find_tags<100>(input);
    auto                                  match   = matches.begin();
    REQUIRE(match != matches.end());

    int plain{};
    REQUIRE(match->decode(plain));
    CHECK_EQ(plain, 42);

    int composed{};
    REQUIRE(match->decode<codec::typed_array>(composed));
    CHECK_EQ(composed, 42);
}

TEST_CASE("lazy tag scanner supports non-contiguous buffers") {
    auto                  vector_buffer = to_bytes("82d864182aa101d8c863616263");
    std::deque<std::byte> buffer(vector_buffer.begin(), vector_buffer.end());
    auto                  view = find_tags<200>(buffer);
    auto                  it   = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 200);
    CHECK_EQ(to_hex(it->payload_range()), "63616263");

    std::string decoded;
    CHECK(it->decode(decoded));
    CHECK_EQ(decoded, "abc");
}

TEST_CASE("lazy tag scanner finds tags inside valid indefinite containers") {
    auto buffer = to_bytes("9fa101d864182abf02d8c863616263ffff");

    auto                     view = find_tags<100, 200>(buffer);
    std::vector<uint64_t>    tags;
    std::vector<std::string> payloads;
    for (const auto &match : view) {
        tags.push_back(match.tag());
        payloads.push_back(to_hex(match.payload_range()));
    }

    CHECK_EQ(tags, (std::vector<std::uint64_t>{100, 200}));
    CHECK_EQ(payloads, (std::vector<std::string>{"182a", "63616263"}));
    CHECK_EQ(view.status(), status_code::success);
}

TEST_CASE("lazy tag scanner skips large unrelated byte strings") {
    std::vector<std::byte> payload(1024, std::byte{0xAB});
    std::vector<std::byte> buffer;
    auto                   enc = make_encoder(buffer);

    REQUIRE(enc(as_array{2}, make_tag_pair(static_tag<1>{}, payload), make_tag_pair(static_tag<2>{}, 7)));

    auto view = find_tags<2>(buffer);
    auto it   = view.begin();
    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 2);

    int decoded{};
    CHECK(it->decode(decoded));
    CHECK_EQ(decoded, 7);
    ++it;
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::success);
}

TEST_CASE("lazy tag scanner uses no heap allocation while scanning") {
    auto buffer = to_bytes("82820102d86401");
    auto view   = find_tags<100>(buffer);
    auto it     = decltype(view.begin()){};
    bool threw  = false;

    {
        allocation_failure_guard guard;
        try {
            it = view.begin();
            if (it != view.end()) {
                ++it;
            }
        } catch (...) { threw = true; }
    }

    CHECK(!threw);
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::success);
}

TEST_CASE("lazy tag scanner decodes nested aggregate payloads after no-allocation scanning") {
    lazy_tag_payload       payload{.leaf = {.id = 7, .name = "alpha"}, .values = {1, 2, 3, 4}, .lookup = {{"x", 10}, {"y", 20}}};
    std::vector<std::byte> unrelated(std::size_t{16} * 1024, std::byte{0xAB});
    using payload_tag = tagged_object<static_tag<901>, lazy_tag_payload>;
    std::map<int, payload_tag> nested{{5, make_tag_pair(static_tag<901>{}, payload)}};

    std::vector<std::byte> buffer;
    auto                   enc = make_encoder(buffer);
    REQUIRE(enc(as_array{2}, make_tag_pair(static_tag<1000>{}, unrelated), nested));

    auto view  = find_tags<901>(buffer);
    auto it    = decltype(view.begin()){};
    bool threw = false;

    {
        allocation_failure_guard guard;
        try {
            it = view.begin();
        } catch (...) { threw = true; }
    }

    CHECK(!threw);
    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 901);

    lazy_tag_payload decoded;
    REQUIRE(it->decode(decoded));
    CHECK_EQ(decoded.leaf.id, payload.leaf.id);
    CHECK_EQ(decoded.leaf.name, payload.leaf.name);
    CHECK_EQ(decoded.values, payload.values);
    CHECK_EQ(decoded.lookup, payload.lookup);

    ++it;
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::success);

    auto full_view = find_tags<901>(buffer);
    int  matches{};
    threw = false;
    {
        allocation_failure_guard guard;
        try {
            for (auto full_it = full_view.begin(); full_it != full_view.end(); ++full_it) {
                ++matches;
            }
        } catch (...) { threw = true; }
    }
    CHECK(!threw);
    CHECK_EQ(matches, 1);
    CHECK_EQ(full_view.status(), status_code::success);
}

TEST_CASE("lazy tag scanner roundtrips realistic aggregate matches") {
    auto make_report = [](lazy_report_state state, lazy_report_result result, std::optional<std::string> note) {
        return lazy_report{
            .state = state,
            .note  = std::move(note),
            .events =
                {
                    {.name = "temperature", .value = std::int64_t{-12}, .unit = std::string{"C"}},
                    {.name = "mode", .value = std::string{"maintenance"}, .unit = std::nullopt},
                    {.name = "interlock", .value = true, .unit = std::nullopt},
                },
            .result  = std::move(result),
            .history = {{"recent", {1, 2, 3}}, {"older", {4}}},
        };
    };

    std::vector<lazy_report> expected{
        make_report(lazy_report_state::active, std::int64_t{-9001}, std::string{"calibrated"}),
        make_report(lazy_report_state::idle, std::string{"offline"}, std::nullopt),
        make_report(lazy_report_state::active, std::vector<std::byte>{std::byte{0x00}, std::byte{0x7f}, std::byte{0xff}},
                    std::string{"binary"}),
        make_report(lazy_report_state::degraded, lazy_report_detail{.code = 19, .channels = {{"phase-a", {1, 3}}, {"phase-b", {2, 4}}}},
                    std::nullopt),
    };

    using tagged_report = tagged_object<static_tag<902>, lazy_report>;
    std::vector<tagged_report> tagged;
    tagged.reserve(expected.size());
    for (const auto &report : expected) {
        tagged.emplace_back(make_tag_pair(static_tag<902>{}, report));
    }

    std::vector<std::byte> buffer;
    auto                   enc = make_encoder(buffer);
    REQUIRE(enc(as_array{2}, make_tag_pair(static_tag<999>{}, std::string{"unrelated"}),
                std::map<std::string, std::vector<tagged_report>>{{"reports", tagged}}));

    auto check_matches = [&](auto &input) {
        std::vector<lazy_report> decoded;
        auto                     view = find_tags<902>(input);
        for (auto it = view.begin(); it != view.end(); ++it) {
            lazy_report report;
            REQUIRE(it->decode(report));
            decoded.push_back(std::move(report));
        }

        CHECK_EQ(view.status(), status_code::success);
        CHECK(decoded == expected);
    };

    SUBCASE("contiguous input") { check_matches(buffer); }

    SUBCASE("non-contiguous input") {
        std::deque<std::byte> input(buffer.begin(), buffer.end());
        check_matches(input);
    }
}

TEST_CASE("lazy tag scanner stress scans deeply nested definite containers without heap allocation") {
    auto buffer = make_deeply_nested_tag(200);

    auto view  = find_tags<100>(buffer);
    auto it    = decltype(view.begin()){};
    bool threw = false;

    {
        allocation_failure_guard guard;
        try {
            it = view.begin();
        } catch (...) { threw = true; }
    }

    CHECK(!threw);
    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 100);

    int decoded{};
    REQUIRE(it->decode(decoded));
    CHECK_EQ(decoded, 42);

    ++it;
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::success);
}

TEST_CASE("lazy tag scanner handles no-allocation depth boundary") {
    {
        auto buffer = make_deeply_nested_tag(255);
        auto view   = find_tags<100>(buffer);
        bool threw  = false;
        int  matches{};

        {
            allocation_failure_guard guard;
            try {
                for (auto it = view.begin(); it != view.end(); ++it) {
                    ++matches;
                }
            } catch (...) { threw = true; }
        }

        CHECK(!threw);
        CHECK_EQ(matches, 1);
        CHECK_EQ(view.status(), status_code::success);
    }

    {
        auto buffer = make_deeply_nested_tag(256);
        auto view   = find_tags<100>(buffer);
        bool threw  = false;

        {
            allocation_failure_guard guard;
            try {
                auto it = view.begin();
                CHECK(it == view.end());
            } catch (...) { threw = true; }
        }

        CHECK(!threw);
        CHECK(view.failed());
        CHECK_EQ(view.status(), status_code::size_limit_exceeded);
    }
}

TEST_CASE("lazy tag scanner status reflects scanning performed so far") {
    auto buffer = to_bytes("d86401ff");
    auto view   = find_tags<100>(buffer);
    auto it     = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 100);
    CHECK_EQ(view.status(), status_code::success);

    ++it;
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::malformed_structure);
}

TEST_CASE("lazy tag scanner yields nested matches before malformed nonmatching tag tails") {
    auto buffer = to_bytes("c19fd8640118");
    auto view   = find_tags<100>(buffer);
    auto it     = view.begin();

    REQUIRE(it != view.end());
    CHECK_EQ(it->tag(), 100);
    CHECK_EQ(to_hex(it->payload_range()), "01");
    CHECK_EQ(view.status(), status_code::success);

    bool threw = false;
    {
        allocation_failure_guard guard;
        try {
            ++it;
        } catch (...) { threw = true; }
    }
    CHECK(!threw);
    CHECK(it == view.end());
    CHECK_EQ(view.status(), status_code::incomplete);
}

TEST_CASE("lazy tag scanner reports truncated matching payloads") {
    auto buffer = to_bytes("d86418");
    auto view   = find_tags<100>(buffer);
    auto it     = view.begin();

    CHECK(it == view.end());
    CHECK(view.failed());
    CHECK_EQ(view.status(), status_code::incomplete);

    std::deque<std::byte> non_contiguous(buffer.begin(), buffer.end());
    auto                  non_contiguous_view = find_tags<100>(non_contiguous);
    CHECK(non_contiguous_view.begin() == non_contiguous_view.end());
    CHECK(non_contiguous_view.failed());
    CHECK_EQ(non_contiguous_view.status(), status_code::incomplete);
}

TEST_CASE("lazy tag scanner reports malformed tagged payloads") {
    {
        auto buffer = to_bytes("d8641f");
        auto view   = find_tags<100>(buffer);
        auto it     = view.begin();
        CHECK(it == view.end());
        CHECK(view.failed());
        CHECK_EQ(view.status(), status_code::invalid_additional_info);
    }

    {
        auto buffer = to_bytes("d864df");
        auto view   = find_tags<100>(buffer);
        auto it     = view.begin();
        CHECK(it == view.end());
        CHECK(view.failed());
        CHECK_EQ(view.status(), status_code::invalid_additional_info);
    }

    for (const auto *hex : {"d864fc", "d864fd", "d864fe"}) {
        auto buffer = to_bytes(hex);
        auto view   = find_tags<100>(buffer);
        auto it     = view.begin();
        CAPTURE(hex);
        CHECK(it == view.end());
        CHECK(view.failed());
        CHECK_EQ(view.status(), status_code::invalid_additional_info);
    }

    {
        auto                  vector_buffer = to_bytes("d864df");
        std::deque<std::byte> buffer(vector_buffer.begin(), vector_buffer.end());
        auto                  view = find_tags<100>(buffer);
        auto                  it   = view.begin();
        CHECK(it == view.end());
        CHECK(view.failed());
        CHECK_EQ(view.status(), status_code::invalid_additional_info);
    }
}

TEST_CASE("lazy tag scanner reports malformed indefinite items") {
    {
        auto buffer = to_bytes("bf01ff");
        auto view   = find_tags<100>(buffer);
        auto it     = view.begin();
        CHECK(it == view.end());
        CHECK(view.failed());
        CHECK_EQ(view.status(), status_code::malformed_structure);
    }

    {
        auto                  vector_buffer = to_bytes("bf01ff");
        std::deque<std::byte> buffer(vector_buffer.begin(), vector_buffer.end());
        auto                  view = find_tags<100>(buffer);
        auto                  it   = view.begin();
        CHECK(it == view.end());
        CHECK(view.failed());
        CHECK_EQ(view.status(), status_code::malformed_structure);
    }

    {
        auto buffer = to_bytes("5f5fff");
        auto view   = find_tags<100>(buffer);
        auto it     = view.begin();
        CHECK(it == view.end());
        CHECK(view.failed());
        CHECK_EQ(view.status(), status_code::malformed_structure);
    }
}
