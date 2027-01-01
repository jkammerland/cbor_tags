#include "counted_input.h"
#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/cbor_resumable_ring.h>
#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

namespace ct = cbor::tags;

namespace marker_test {

// These codecs are bases of other marker codecs and resumable adapters.
// Explicit nullptr means undefined. A null denoting an absent optional is
// part of the optional's encoding, independent of this customization.
// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct explicit_tokens : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code decode(std::nullptr_t &) {
        ct::simple token{};
        const auto status = static_cast<Self &>(*this).decode(token);
        if (status != ct::status_code::success)
            return status;
        return token.value == 23 ? ct::status_code::success : ct::status_code::no_match_for_tag_simple_on_buffer;
    }

    // Reject explicit header and delimiter requests so accidental dispatch is visible.
    ct::status_code decode(ct::as_array_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::as_map_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::as_text_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::as_bstr_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::as_tag_any &) { return ct::status_code::unsupported_operation; }
    ct::status_code decode(ct::indefinite_break &) { return ct::status_code::unsupported_operation; }

    ct::status_code decode(ct::static_tag<100>) { return ct::status_code::unsupported_operation; }

    ct::status_code decode(ct::dynamic_tag<std::uint64_t> &) { return ct::status_code::unsupported_operation; }
};

// A container must compile even when its header codec has no retry declaration.
template <typename Self> struct non_retrying_tokens : explicit_tokens<Self> {};

// A variant has already read the number when it selects a tag token.
template <typename Self> struct reject_tag_header : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code decode(ct::static_tag<100> &, ct::major_type, std::byte) { return ct::status_code::unsupported_operation; }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

// A non-aggregate with only a header codec still needs the ordinary forwarding path.
struct header_record {
    static constexpr std::uint64_t cbor_tag = 100;
    int                            value;

    explicit header_record(int n = 0) : value(n) {}

    bool operator==(const header_record &) const = default;
};

// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct record_header_codec : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code decode(header_record &record, ct::major_type major, std::byte info) {
        auto      &decoder = static_cast<Self &>(*this);
        const auto status  = decoder.decode(ct::static_tag<101>{}, major, info);
        if (status != ct::status_code::success)
            return status;

        return decoder.decode(record.value);
    }
};

// Only the matching argument category accepts tag 101 instead of 100.
template <typename Self, typename Argument> struct remap_tag : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code decode(Argument) { return static_cast<Self &>(*this).decode(ct::static_tag<101>{}); }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

template <typename Self> using lvalue_tag = remap_tag<Self, ct::static_tag<100> &>;

template <typename Self> using temporary_tag = remap_tag<Self, ct::static_tag<100> &&>;

// These overloads have no retry declaration because the opposite argument
// category must never call them.
// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct undeclared_lvalue_tag : lvalue_tag<Self> {};

template <typename Self> struct undeclared_temporary_tag : temporary_tag<Self> {};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

struct reading {
    static constexpr std::uint64_t cbor_tag = 100;
    int                            value{};
    bool                           operator==(const reading &) const = default;
};

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct optional_hook : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    // Looking up the unused ordinary overload would instantiate its deduced body.
    auto decode(std::optional<reading> &value) { return static_cast<Self &>(*this).ordinary_overload_must_not_be_instantiated(value); }

    ct::resumable<ct::status_code> resumable_decode(std::optional<reading> &value) {
        reading    decoded;
        const auto status = co_await static_cast<Self &>(*this)(decoded);
        if (status == ct::status_code::success)
            value = decoded;

        co_return status;
    }
};

struct second_reading {
    static constexpr std::uint64_t cbor_tag = 101;
    int                            value{};

    bool operator==(const second_reading &) const = default;
};

using nested_reading = std::variant<reading, int>;

// A mixin owns the entire item, including the choice of tag number.
// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct remapped_reading : ct::codec::base<Self> {
    using ct::codec::base<Self>::decode;
    using ct::codec::base<Self>::encode;

    void encode(const reading &record) {
        auto &encoder = static_cast<Self &>(*this);
        encoder.encode(ct::static_tag<101>{});
        encoder.encode(record.value);
    }

    ct::status_code decode(reading &record) {
        const auto result = static_cast<Self &>(*this)(ct::static_tag<101>{}, record.value);
        return result ? ct::status_code::success : result.error();
    }

    ct::resumable<ct::status_code> resumable_encode(const reading &record) {
        co_return co_await static_cast<Self &>(*this)(ct::static_tag<101>{}, record.value);
    }

    ct::resumable<ct::status_code> resumable_decode(reading &record) {
        co_return co_await static_cast<Self &>(*this)(ct::static_tag<101>{}, record.value);
    }
};

// A whole-item codec can run out of input before it sees a tag mismatch.
template <typename Self> struct late_check : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code decode(nested_reading &) { return ct::status_code::unsupported_operation; }

    ct::status_code decode(reading &record) { return read(record); }

    ct::status_code decode(second_reading &record) { return read(record); }

    template <typename Record> ct::status_code read(Record &record) {
        ct::as_tag_any tag{};
        int            payload{};
        const auto     result = static_cast<Self &>(*this)(tag, payload);
        if (!result)
            return result.error();
        if (tag.tag != Record::cbor_tag)
            return ct::status_code::no_match_for_tag;

        record.value = payload;
        return ct::status_code::success;
    }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

// A hook can ask an ordinary decoder to retry the tentative item. Starting
// the hook itself again would repeat effects outside the declared retry.
std::size_t hook_starts{};

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct delegated_late_check : late_check<Self> {
    ct::resumable<ct::status_code> resumable_decode(reading &record) {
        ++hook_starts;
        co_return co_await static_cast<Self &>(*this).retry(record);
    }

    ct::resumable<ct::status_code> resumable_decode(second_reading &record) {
        co_return co_await static_cast<Self &>(*this)(ct::static_tag<101>{}, record.value);
    }
};

struct wrapped_reading {
    static constexpr std::uint64_t cbor_tag = 100;
    int                            value{};
};

struct direct_reading {
    static constexpr std::uint64_t cbor_tag = 101;
    int                            value{};
};

struct reading_prefix {};

// Both candidates can suspend in a nested variant. The wrapped one must
// first commit its tag and array header together.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct nested_hooks : late_check<Self> {
    using late_check<Self>::decode;

    ct::status_code decode(reading_prefix &) {
        const auto result = static_cast<Self &>(*this)(ct::static_tag<100>{}, ct::as_array{1});
        return result ? ct::status_code::success : result.error();
    }

    ct::resumable<ct::status_code> resumable_decode(wrapped_reading &record) {
        reading_prefix prefix;
        const auto     status = co_await static_cast<Self &>(*this).retry(prefix);
        if (status != ct::status_code::success)
            co_return status;
        co_return co_await nested(record.value);
    }

    ct::resumable<ct::status_code> resumable_decode(direct_reading &record) { return nested(record.value); }

    ct::resumable<ct::status_code> nested(int &value) {
        std::variant<second_reading, int> item;
        const auto                        status = co_await static_cast<Self &>(*this)(item);
        if (status == ct::status_code::success)
            value = std::get<second_reading>(item).value;
        co_return status;
    }
};

std::vector<std::uint64_t> observed_tags;

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct log_tags : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code observe_decoded_cbor_tag(std::uint64_t tag) {
        observed_tags.push_back(tag);
        return ct::status_code::success;
    }
};

template <typename Self> struct reject_tag : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code observe_decoded_cbor_tag(std::uint64_t tag) {
        return tag == 100 ? ct::status_code::size_limit_exceeded : ct::status_code::success;
    }

  private:
    // Both resumable contexts inherit the codec through the encode mixin.
    friend Self;
    template <typename, bool> friend struct ct::detail::resumable_encode_mixin;
    reject_tag() = default;
};

struct tagged_field {
    ct::static_tag<100> cbor_tag;
    int                 value{};

    bool operator==(const tagged_field &) const = default;
};

struct hooked_reading {
    ct::static_tag<100> cbor_tag;
    int                 value{};

    bool operator==(const hooked_reading &) const = default;

    template <typename Decoder> auto decode(Decoder &decoder) { return decoder(value); }

    template <typename Decoder> ct::resumable<ct::status_code> resumable_decode(Decoder &decoder) { co_return co_await decoder(value); }
};

struct class_record {
    static constexpr std::uint64_t cbor_tag = 100;
    int                            value{};

    bool operator==(const class_record &) const = default;

    template <typename Decoder> auto decode(Decoder &decoder) { return decoder(value); }
};

// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct direct_record : ct::codec::decoder_base<Self> {
    using ct::codec::decoder_base<Self>::decode;

    ct::status_code decode(class_record &record) {
        auto      &decoder = static_cast<Self &>(*this);
        int        value{};
        const auto result = decoder(ct::static_tag<100>{}, value);
        if (!result)
            return result.error();

        record.value = value + 10;
        return ct::status_code::success;
    }
};

struct named_value {
    int x{};
};

} // namespace marker_test

namespace cbor::tags {
template <typename T, typename Self> struct resumable_retry_traits<T, marker_test::explicit_tokens<Self>> {
    static constexpr bool decode = true;
};

template <typename T, typename Self> struct resumable_retry_traits<T, marker_test::late_check<Self>> {
    static constexpr bool decode = true;
};

template <typename T, typename Self> struct resumable_retry_traits<T, marker_test::delegated_late_check<Self>> {
    static constexpr bool decode = true;
};

template <typename T, typename Self> struct resumable_retry_traits<T, marker_test::nested_hooks<Self>> {
    static constexpr bool decode = true;
};

template <typename T, typename Self> struct resumable_retry_traits<T, marker_test::log_tags<Self>> {
    static constexpr bool decode = true;
};

template <typename T, typename Self> struct resumable_retry_traits<T, marker_test::reject_tag<Self>> {
    static constexpr bool decode = true;
};

template <> struct resumable_retry_traits<marker_test::class_record> {
    static constexpr bool decode = true;
};

template <typename Self> struct resumable_retry_traits<marker_test::class_record, marker_test::direct_record<Self>> {
    static constexpr bool decode = true;
};

template <typename Self> struct resumable_retry_traits<marker_test::header_record, marker_test::record_header_codec<Self>> {
    static constexpr bool decode = true;
};

template <typename Self, typename Argument> struct resumable_retry_traits<static_tag<100>, marker_test::remap_tag<Self, Argument>> {
    static constexpr bool decode = true;
};
} // namespace cbor::tags

namespace {
template <typename T> struct marker_setup {
    T initial{};
};

using marker_test::explicit_tokens;

// Adapters can reuse a built-in iterator while exposing only the
// remaining extent or relying solely on their end iterator.
template <typename Storage> struct source_without_size : ct::input_source<Storage> {
    using ct::input_source<Storage>::input_source;

  private:
    using ct::input_source<Storage>::size;
};

using remaining_only_source = source_without_size<std::vector<std::byte>>;

struct iterator_only_source : remaining_only_source {
    using remaining_only_source::remaining_only_source;

  private:
    using remaining_only_source::remaining_size;
};

static_assert(ct::detail::HasBulkUnsignedRead<remaining_only_source::iterator>);
static_assert(!std::ranges::sized_range<const remaining_only_source>);
static_assert(ct::detail::HasRemainingInputSize<remaining_only_source, remaining_only_source::iterator>);
static_assert(!std::ranges::sized_range<const iterator_only_source>);
static_assert(!ct::detail::HasRemainingInputSize<iterator_only_source, iterator_only_source::iterator>);

// Once the retry frame exists, a short argument needs no further allocation.
// Run assertions after the guard releases the test framework's allocator.
ct::resume_state resume_without_allocation(auto &operation) {
    ct::test::detail::allocation_failure_guard guard;
    return operation.resume();
}

template <typename T, template <typename> typename Codec = explicit_tokens>
void check_marker_splits(std::string_view hex, const T &expected, const marker_setup<T> &setup = {}) {
    const auto wire     = to_bytes(hex);
    auto       ordinary = setup.initial;
    REQUIRE(ct::make_decoder<Codec>(wire)(ordinary));
    CHECK(ordinary == expected);

    for (std::size_t split = 0; split <= wire.size(); ++split) {
        CAPTURE(hex);
        CAPTURE(split);
        auto                                  actual = setup.initial;
        std::list<std::span<const std::byte>> input{std::span{wire}.first(split)};
        auto                                  decoder   = ct::make_resumable_decoder<Codec>(input);
        auto                                  operation = decoder(actual);
        if (split != wire.size()) {
            REQUIRE_FALSE(operation.done());
            input.emplace_back(std::span{wire}.subspan(split));
            operation.resume();
        }

        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        CHECK(actual == expected);
    }
}

template <typename T, template <typename> typename Codec = explicit_tokens>
void check_tag_mismatch(std::string_view hex, ct::status_code expected) {
    const auto wire = to_bytes(hex);
    T          ordinary{};
    const auto result = ct::make_decoder<Codec>(wire)(ordinary);
    REQUIRE_FALSE(result);
    REQUIRE(result.error() == expected);

    for (std::size_t split = 0; split <= wire.size(); ++split) {
        CAPTURE(hex);
        CAPTURE(split);

        T                                     actual{};
        std::list<std::span<const std::byte>> input{std::span{wire}.first(split)};
        auto                                  decoder   = ct::make_resumable_decoder<Codec>(input);
        auto                                  operation = decoder(actual);
        if (split != wire.size()) {
            REQUIRE_FALSE(operation.done());
            input.emplace_back(std::span{wire}.subspan(split));
            operation.resume();
        }

        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == expected);
        CHECK(operation.committed_bytes() == 0);
    }
}
} // namespace

TEST_SUITE("cbor_wire/resumable") {
    TEST_CASE("an absent optional consumes null without decoding an explicit nullptr") {
        check_marker_splits<std::optional<int>>("f6", std::nullopt, {.initial = 42});
        check_marker_splits<std::nullptr_t>("f7", nullptr);
    }

    TEST_CASE("implicit container headers and breaks bypass explicit token codecs") {
        check_marker_splits<std::vector<int>>("8101", {1});
        check_marker_splits<std::map<int, int>>("bf0102ff", {{1, 2}});
        check_marker_splits<std::string>("7f61416142ff", "AB");
        check_marker_splits<std::vector<std::byte>>("5f4101ff", {std::byte{1}});
    }

    TEST_CASE("a split array length commits only when complete") {
        std::vector<std::byte> input   = to_bytes("98");
        auto                   decoder = ct::make_resumable_decoder<marker_test::non_retrying_tokens>(input);
        std::vector<int>       values;
        auto                   operation = decoder(values);
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 0);

        input.push_back(std::byte{24});
        operation.resume();
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 2);

        input.insert(input.end(), 24, std::byte{1});
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(*operation.result() == 26);
        CHECK(values == std::vector<int>(24, 1));
    }

    TEST_CASE("complete structural headers check each argument extent once") {
        // Tag 1000 and a non-minimal two-byte string length each have a
        // separate argument, followed by one payload byte and a trailing item.
        const auto        wire = to_bytes("d903e85900010709");
        ct::input_ring<8> ring;
        REQUIRE(ring.append(wire) == wire.size());

        resumable_test::counted_input<decltype(ring), 8>         input{.source = ring};
        std::tuple<ct::static_tag<1000>, std::vector<std::byte>> value;
        auto                                                     operation = ct::make_resumable_decoder(input)(value);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(input.queries[1] == 1);
        CHECK(input.queries[4] == 1);
        CHECK(to_hex(std::get<1>(value)) == "07");
        CHECK(operation.committed_bytes() == 7);
        CHECK(to_hex(operation.remaining_input()) == "09");
    }

    TEST_CASE("a mismatched container header preserves the ordinary decoder error") {
        auto             input = to_bytes("a0");
        std::vector<int> values;
        const auto       ordinary = ct::make_decoder<explicit_tokens>(input)(values);
        REQUIRE_FALSE(ordinary);
        CHECK(ordinary.error() == ct::status_code::no_match_for_array_on_buffer);

        auto decoder   = ct::make_resumable_decoder<explicit_tokens>(input);
        auto operation = decoder(values);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ordinary.error());
        CHECK(operation.committed_bytes() == 0);
    }

    TEST_CASE("explicit array header requests still select the installed codec") {
        auto             input   = to_bytes("8101");
        auto             decoder = ct::make_resumable_decoder<explicit_tokens>(input);
        ct::as_array_any header{};
        auto             operation = decoder(header);
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ct::status_code::unsupported_operation);
        CHECK(operation.committed_bytes() == 0);
    }

    TEST_CASE("variant lookahead does not decode an explicit tag header") {
        using choice = std::variant<marker_test::reading, int>;
        check_marker_splits<choice>("d86407", marker_test::reading{7}, {.initial = 42});
    }

    TEST_CASE("tagged tuples and records after a header compare the tag number directly") {
        using namespace marker_test;
        using dynamic_tuple = std::tuple<ct::dynamic_tag<std::uint64_t>, int>;

        check_marker_splits<std::tuple<ct::static_tag<100>, int>, non_retrying_tokens>("d86407", {ct::static_tag<100>{}, 7});
        check_marker_splits<dynamic_tuple>("d86407", {{100}, 7}, {.initial = {{100}, 0}});

        check_marker_splits<std::optional<reading>>("d86407", reading{7});
        check_marker_splits<std::optional<tagged_field>>("d86407", tagged_field{.cbor_tag = {}, .value = 7});
        check_marker_splits<std::variant<tagged_field, int>>("d86407", tagged_field{.cbor_tag = {}, .value = 7}, {.initial = 42});
        check_marker_splits<std::variant<hooked_reading, int>>("d86407", hooked_reading{.cbor_tag = {}, .value = 7}, {.initial = 42});
    }

    TEST_CASE("a variant passes the tag through an optional to a record with its own hook") {
        using record = marker_test::hooked_reading;
        using choice = std::variant<std::optional<record>, int>;

        check_marker_splits<choice>("d86407", std::optional{record{.cbor_tag = {}, .value = 7}}, {.initial = 42});
        check_marker_splits<choice>("f6", std::optional<record>{}, {.initial = 42});
    }

    TEST_CASE("direct records dispatch inline tags as temporaries and tag fields as lvalues") {
        using namespace marker_test;

        check_marker_splits<reading, lvalue_tag>("d86407", reading{7});
        check_marker_splits<reading, temporary_tag>("d86507", reading{7});

        check_marker_splits<tagged_field, lvalue_tag>("d86507", tagged_field{.cbor_tag = {}, .value = 7});
        check_marker_splits<tagged_field, temporary_tag>("d86407", tagged_field{.cbor_tag = {}, .value = 7});
        check_marker_splits<ct::static_tag<100>, lvalue_tag>("d865", {});
        check_marker_splits<ct::static_tag<100>, temporary_tag>("d864", {});
    }

    TEST_CASE("tag retries ignore inactive reference categories") {
        using namespace marker_test;
        check_marker_splits<reading, undeclared_lvalue_tag>("d86407", reading{7});
        check_marker_splits<tagged_field, undeclared_temporary_tag>("d86407", tagged_field{.cbor_tag = {}, .value = 7});
    }

    TEST_CASE("a static tag alternative bypasses the header overload and honors a direct codec") {
        using tag    = ct::static_tag<100>;
        using choice = std::variant<tag, int>;

        check_marker_splits<choice, marker_test::reject_tag_header>("d864", tag{}, {.initial = 42});
        check_marker_splits<choice, marker_test::lvalue_tag>("d865", tag{}, {.initial = 42});
        check_tag_mismatch<choice, marker_test::lvalue_tag>("d864", ct::status_code::no_match_in_variant_on_buffer);
    }

    TEST_CASE("variant selection skips the ordinary overload of an optional with a resumable hook") {
        using record    = marker_test::reading;
        using choice    = std::variant<std::optional<record>, int>;
        const auto wire = to_bytes("d86407");

        for (std::size_t split = 0; split <= wire.size(); ++split) {
            CAPTURE(split);
            std::list<std::span<const std::byte>> input{std::span{wire}.first(split)};
            choice                                decoded{42};
            auto                                  decoder   = ct::make_resumable_decoder<marker_test::optional_hook>(input);
            auto                                  operation = decoder(decoded);

            if (split != wire.size()) {
                REQUIRE_FALSE(operation.done());
                input.emplace_back(std::span{wire}.subspan(split));
                operation.resume();
            }

            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(*operation.result() == wire.size());
            CHECK(decoded == choice{record{7}});
        }
    }

    TEST_CASE("a direct codec takes priority over automatic class tagging inside wrappers") {
        using record = marker_test::class_record;
        using choice = std::variant<record, int>;
        check_marker_splits<choice, marker_test::direct_record>("d86407", record{17}, {.initial = 42});
        check_marker_splits<std::optional<record>, marker_test::direct_record>("d86407", record{17});
    }

    TEST_CASE("a tagged alternative without a number overload reaches its header codec") {
        using record = marker_test::header_record;
        using choice = std::variant<record, int>;
        check_marker_splits<choice, marker_test::record_header_codec>("d86507", record{7}, {.initial = 42});

        using wrapped = std::variant<std::optional<record>, int>;
        check_marker_splits<wrapped, marker_test::record_header_codec>("d86507", std::optional{record{7}}, {.initial = 42});
    }

    TEST_CASE("a variant lets a mixin hook choose and decline remapped tags") {
        using namespace marker_test;
        using other  = ct::static_tag<102>;
        using choice = std::variant<reading, other, int>;

        const choice           sent{reading{7}};
        std::vector<std::byte> bytes;
        auto                   encoder   = ct::make_resumable_encoder<remapped_reading>(bytes);
        auto                   operation = encoder(sent);
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        REQUIRE(bytes == to_bytes("d86507"));

        std::vector<std::byte> ordinary;
        REQUIRE(ct::make_encoder<remapped_reading>(ordinary)(sent));
        CHECK(ordinary == bytes);

        check_marker_splits<choice, remapped_reading>("d86507", sent, {.initial = 42});
        check_marker_splits<choice, remapped_reading>("d866", other{}, {.initial = 42});
        check_tag_mismatch<choice, remapped_reading>("d864", ct::status_code::no_match_in_variant_on_buffer);

        using nested = std::variant<nested_reading, other>;
        check_marker_splits<nested, remapped_reading>("d86507", nested_reading{reading{7}});
        check_marker_splits<nested, remapped_reading>("d866", other{});
    }

    TEST_CASE("an incomplete codec candidate cannot delay a complete tag alternative") {
        using record = marker_test::reading;
        using other  = ct::static_tag<102>;
        using choice = std::variant<record, other>;
        check_marker_splits<choice, marker_test::late_check>("d866", other{});
        check_marker_splits<choice, marker_test::late_check>("d86407", record{7});
    }

    TEST_CASE("an incomplete retry delegated by a hook leaves a complete variant alternative available") {
        using namespace marker_test;
        using other  = ct::static_tag<102>;
        using choice = std::variant<reading, other>;

        check_marker_splits<choice, delegated_late_check>("d866", other{});
        check_marker_splits<std::variant<std::optional<reading>, other>, delegated_late_check>("d866", other{});
        check_marker_splits<std::variant<nested_reading, other>, delegated_late_check>("d866", other{});
        check_marker_splits<choice, delegated_late_check>("d86407", reading{7});
    }

    TEST_CASE("a variant resumes the same hook unless a later hook commits the tag") {
        using namespace marker_test;
        using choice = std::variant<reading, second_reading, int>;

        for (bool later : {false, true}) {
            CAPTURE(later);
            hook_starts = 0;

            auto   bytes = to_bytes(later ? "d865" : "d864");
            choice actual{42};
            auto   decoder   = ct::make_resumable_decoder<delegated_late_check>(bytes);
            auto   operation = decoder(actual);
            REQUIRE_FALSE(operation.done());
            CHECK(operation.committed_bytes() == (later ? 2 : 0));
            CHECK(actual == choice{42});

            for (auto byte : to_bytes("1903e8")) {
                REQUIRE_FALSE(operation.done());
                bytes.push_back(byte);
                operation.resume();
            }

            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(operation.committed_bytes() == 5);
            CHECK(actual == (later ? choice{second_reading{1000}} : choice{reading{1000}}));
            CHECK(hook_starts == 1);
        }
    }

    TEST_CASE("optional and nested variants defer a speculative wait to the outer choice") {
        using record   = marker_test::reading;
        using other    = ct::static_tag<102>;
        using optional = std::variant<std::optional<record>, other>;
        using nested   = std::variant<marker_test::nested_reading, other>;
        check_marker_splits<optional, marker_test::late_check>("d866", other{});
        check_marker_splits<nested, marker_test::late_check>("d866", other{});
        check_marker_splits<nested, marker_test::late_check>("d86407", marker_test::nested_reading{record{7}});
    }

    TEST_CASE("cancelling a tentative hook preserves the selected nested variant's tag observation") {
        using namespace marker_test;
        observed_tags.clear();

        auto                                          bytes = to_bytes("d864");
        std::variant<wrapped_reading, direct_reading> value{direct_reading{}};
        auto                                          decoder   = ct::make_resumable_decoder<nested_hooks, log_tags>(bytes);
        auto                                          operation = decoder(value);
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 0);
        CHECK(observed_tags == std::vector<std::uint64_t>{100});

        // The wrapped reading accepts the prefix and peeks at its inner tag.
        // Cancelling the other hook unwinds a different nested variant.
        const auto header = to_bytes("81d865");
        bytes.insert(bytes.end(), header.begin(), header.end());
        REQUIRE(operation.resume() == ct::resume_state::need_input);
        CHECK(operation.committed_bytes() == 3);
        CHECK(observed_tags == std::vector<std::uint64_t>{100, 101});

        bytes.push_back(std::byte{7});
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(*operation.result() == 6);
        REQUIRE(std::holds_alternative<wrapped_reading>(value));
        CHECK(std::get<wrapped_reading>(value).value == 7);
        CHECK(observed_tags == std::vector<std::uint64_t>{100, 101});
    }

    TEST_CASE("one resume retries all incomplete tag candidates in declaration order") {
        using choice = std::variant<marker_test::reading, marker_test::second_reading>;
        check_marker_splits<choice, marker_test::late_check>("d86407", marker_test::reading{7});
        check_marker_splits<choice, marker_test::late_check>("d86508", marker_test::second_reading{8});
    }

    TEST_CASE("a remapping tag codec can decline a later alternative without consuming its tag") {
        using other  = ct::static_tag<102>;
        using choice = std::variant<ct::static_tag<100>, other>;
        check_marker_splits<choice, marker_test::lvalue_tag>("d866", other{});
    }

    TEST_CASE("variant lookahead observes a split tag only after its argument is complete") {
        using record = std::tuple<ct::static_tag<1000>, int>;
        marker_test::observed_tags.clear();

        const auto                            wire = to_bytes("d903e80709");
        const std::span                       bytes{wire};
        std::list<std::span<const std::byte>> input{bytes.first(1)};
        std::variant<record, int>             value{42};
        auto                                  decoder   = ct::make_resumable_decoder<marker_test::log_tags>(input);
        auto                                  operation = decoder(value);
        REQUIRE_FALSE(operation.done());

        input.emplace_back(bytes.subspan(1, 1));
        REQUIRE(resume_without_allocation(operation) == ct::resume_state::need_input);
        CHECK(operation.committed_bytes() == 0);
        CHECK(to_hex(operation.remaining_input()) == "d903");
        CHECK(marker_test::observed_tags.empty());
        CHECK(std::get<int>(value) == 42);

        input.emplace_back(bytes.subspan(2));
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(*operation.result() == 4);
        CHECK(operation.committed_bytes() == 4);
        CHECK(to_hex(operation.remaining_input()) == "09");
        CHECK(marker_test::observed_tags == std::vector<std::uint64_t>{1000});
        CHECK(std::get<1>(std::get<record>(value)) == 7);
    }

    TEST_CASE("structural tag errors preserve the ordinary decoder status") {
        using tuple = std::tuple<ct::static_tag<100>, int>;

        check_tag_mismatch<tuple>("07", ct::status_code::no_match_for_tag_on_buffer);
        check_tag_mismatch<tuple>("5b", ct::status_code::no_match_for_tag_on_buffer);
        check_tag_mismatch<tuple>("df", ct::status_code::invalid_additional_info);
        check_tag_mismatch<tuple>("d865", ct::status_code::no_match_for_tag);
        check_tag_mismatch<tuple, marker_test::reject_tag>("d90064", ct::status_code::size_limit_exceeded);
        check_tag_mismatch<std::optional<marker_test::reading>>("d865", ct::status_code::no_match_for_tag);
        check_tag_mismatch<std::variant<marker_test::reading, int>>("d865", ct::status_code::no_match_in_variant_on_buffer);
    }

    TEST_CASE("one-shot scalar reads consume the available prefix on unsized list input") {
        using source_type = source_without_size<std::list<std::byte>>;
        static_assert(!std::ranges::sized_range<const source_type>);
        static_assert(!ct::detail::HasBulkUnsignedRead<source_type::iterator>);
        static_assert(ct::detail::HasRemainingInputSize<source_type, source_type::iterator>);

        auto check = [](std::string_view hex, auto initial) {
            CAPTURE(hex);
            const auto           wire = to_bytes(hex);
            std::list<std::byte> bytes{wire.begin(), wire.end()};
            source_type          source{bytes};
            auto                 decoder = ct::make_decoder(source);
            auto                 value   = initial;
            const auto           result  = decoder(value);
            REQUIRE_FALSE(result);
            CHECK(result.error() == ct::status_code::incomplete);
            CHECK(value == initial);
            CHECK(decoder.byte_offset() == bytes.size());
            CHECK(decoder.tell() == source.end());
        };

        check("1900", 42U);
        check("fa3fc0", 42.0f);
    }

    TEST_CASE_TEMPLATE("one-shot scalar reads reach the end of unsized bulk adapters", Source, remaining_only_source,
                       iterator_only_source) {
        static_assert(!std::ranges::sized_range<const Source>);
        static_assert(ct::detail::HasBulkUnsignedRead<typename Source::iterator>);

        auto check = [](std::string_view hex, auto initial) {
            CAPTURE(hex);
            auto       bytes = to_bytes(hex);
            Source     source{bytes};
            auto       decoder = ct::make_decoder(source);
            auto       value   = initial;
            const auto result  = decoder(value);

            REQUIRE_FALSE(result);
            CHECK(result.error() == ct::status_code::incomplete);
            CHECK(value == initial);
            CHECK(decoder.byte_offset() == bytes.size());
            CHECK(decoder.tell() == source.end());
        };

        check("1900", 42U);
        check("fa3fc0", 42.0f);
    }

    TEST_CASE_TEMPLATE("unsized adapters with a bulk iterator retain split lengths", Source, remaining_only_source, iterator_only_source) {
        auto                   bytes = to_bytes("5900");
        Source                 source{bytes};
        std::vector<std::byte> value;
        auto                   operation = ct::make_resumable_decoder(source)(value);
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 0);
        CHECK(to_hex(operation.remaining_input()) == "5900");
        CHECK(value.empty());

        bytes.insert(bytes.end(), {std::byte{1}, std::byte{7}});
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(operation.committed_bytes() == 4);
        CHECK(to_hex(value) == "07");
    }

    TEST_CASE_TEMPLATE("unsized adapters with a bulk iterator retain split floats", Source, remaining_only_source, iterator_only_source) {
        auto   bytes = to_bytes("fa3fc0");
        Source source{bytes};
        float  value     = 42.0f;
        auto   operation = ct::make_resumable_decoder(source)(value);
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 0);
        CHECK(to_hex(operation.remaining_input()) == "fa3fc0");
        CHECK(value == 42.0f);

        bytes.insert(bytes.end(), {std::byte{}, std::byte{}, std::byte{9}});
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(operation.committed_bytes() == 5);
        CHECK(value == 1.5f);
        CHECK(to_hex(operation.remaining_input()) == "09");
    }

    TEST_CASE("an unsized source suspends within a length without allocating") {
        const auto            wire = to_bytes("5b00000000000000010709");
        std::list<std::byte>  bytes{wire.begin(), wire.end()};
        std::ranges::subrange input{bytes.begin(), std::next(bytes.begin())};
        static_assert(!std::ranges::sized_range<decltype(input)>);

        std::vector<std::byte> value;
        auto                   decoder   = ct::make_resumable_decoder(input);
        auto                   operation = decoder(value);
        REQUIRE_FALSE(operation.done());

        // The last byte of a non-minimal eight-byte argument is still missing.
        input = {bytes.begin(), std::next(bytes.begin(), 8)};
        REQUIRE(resume_without_allocation(operation) == ct::resume_state::need_input);
        CHECK(operation.committed_bytes() == 0);
        CHECK(value.empty());

        // Complete the header before exposing the payload through a new end.
        input = {bytes.begin(), std::next(bytes.begin(), 9)};
        REQUIRE(operation.resume() == ct::resume_state::need_input);
        CHECK(operation.committed_bytes() == 9);
        CHECK(value.empty());

        input = {bytes.begin(), bytes.end()};
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(operation.committed_bytes() == 10);
        CHECK(to_hex(value) == "07");
        CHECK(to_hex(operation.remaining_input()) == "09");
    }

    TEST_CASE("reserved structural header widths reject after suspension without allocation") {
        auto check = [](auto &value, std::byte major, std::uint8_t info) {
            std::list<std::span<const std::byte>> input;
            auto                                  decoder   = ct::make_resumable_decoder(input);
            auto                                  operation = decoder(value);
            REQUIRE_FALSE(operation.done());

            const std::array wire{major | static_cast<std::byte>(info)};
            input.emplace_back(wire);
            REQUIRE(resume_without_allocation(operation) == ct::resume_state::done);
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == ct::status_code::invalid_additional_info);
            CHECK(operation.committed_bytes() == 0);
            CHECK(to_hex(operation.remaining_input()) == to_hex(wire));
        };

        for (const std::uint8_t info : {28, 29, 30}) {
            CAPTURE(info);
            std::vector<std::uint32_t>           array;
            std::map<int, int>                   map;
            std::vector<std::byte>               bytes;
            std::string                          text;
            std::tuple<ct::static_tag<100>, int> tagged{};
            check(array, std::byte{0x80}, info);
            check(map, std::byte{0xa0}, info);
            check(bytes, std::byte{0x40}, info);
            check(text, std::byte{0x60}, info);
            check(tagged, std::byte{0xc0}, info);
            CHECK(array.empty());
            CHECK(map.empty());
            CHECK(bytes.empty());
            CHECK(text.empty());
            CHECK(std::get<1>(tagged) == 0);
        }

        std::tuple<ct::static_tag<100>, int> tagged{};
        check(tagged, std::byte{0xc0}, 31);
    }

    TEST_CASE("a split byte string length waits without allocating across a ring wrap") {
        const auto             header = to_bytes("590400");
        std::vector<std::byte> payload(1024, std::byte{0xab});
        payload.front() = std::byte{1};
        payload.back()  = std::byte{2};
        std::vector<std::byte> received;

        // Put the two argument bytes on opposite sides of the wrap.
        ct::input_ring<1028> input{1026};
        auto                 operation = ct::make_resumable_decoder(input)(
            ct::as_bstr_sink([&](std::span<const std::byte> piece) { received.insert(received.end(), piece.begin(), piece.end()); }));
        REQUIRE_FALSE(operation.done());

        for (std::size_t i = 0; i != 2; ++i) {
            REQUIRE(input.append(std::span{header}.subspan(i, 1)) == 1);
            REQUIRE(resume_without_allocation(operation) == ct::resume_state::need_input);
            CHECK(operation.committed_bytes() == 0);
            CHECK(to_hex(operation.remaining_input()) == to_hex(std::span{header}.first(i + 1)));
            CHECK(received.empty());
        }

        REQUIRE(input.append(std::span{header}.last(1)) == 1);
        REQUIRE(operation.resume() == ct::resume_state::need_input);
        CHECK(operation.committed_bytes() == header.size());
        CHECK(received.empty());

        REQUIRE(input.append(payload) == payload.size());
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(*operation.result() == header.size() + payload.size());
        CHECK(operation.committed_bytes() == header.size() + payload.size());
        CHECK(received == payload);
    }

    TEST_CASE("indefinite strings reject invalid chunk headers before reading an argument") {
        // The first chunk is committed. A nested indefinite string or a
        // text chunk cannot continue a byte string, even with no length bytes.
        for (auto initial : {std::byte{0x5f}, std::byte{0x79}}) {
            for (const bool use_sink : {false, true}) {
                auto                   input   = to_bytes("5f4107");
                auto                   decoder = ct::make_resumable_decoder(input);
                std::vector<std::byte> received;
                auto                   sink = ct::as_bstr_sink(
                    [&](std::span<const std::byte> bytes) { received.insert(received.end(), bytes.begin(), bytes.end()); });

                auto operation = use_sink ? decoder(sink) : decoder(received);
                REQUIRE_FALSE(operation.done());
                REQUIRE(to_hex(received) == "07");

                input.push_back(initial);
                REQUIRE(operation.resume() == ct::resume_state::done);
                REQUIRE_FALSE(operation.result());
                CHECK(operation.result().error() == ct::status_code::malformed_structure);
                CHECK(operation.committed_bytes() == 3);
                CHECK(to_hex(operation.remaining_input()) == to_hex(initial));
                CHECK(to_hex(received) == "07");
            }
        }
    }

    TEST_CASE("a split string chunk length leaves the sink untouched until complete") {
        auto        input   = to_bytes("7f7900");
        auto        decoder = ct::make_resumable_decoder(input);
        std::string received;
        std::size_t calls{};
        auto        operation = decoder(ct::as_tstr_sink([&](std::string_view text) {
            ++calls;
            received.append(text);
        }));
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 1);
        CHECK(to_hex(operation.remaining_input()) == "7900");
        REQUIRE(resume_without_allocation(operation) == ct::resume_state::need_input);
        CHECK(received.empty());
        CHECK(calls == 0);

        const auto tail = to_bytes("0141ff01");
        input.insert(input.end(), tail.begin(), tail.end());
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE(operation.result());
        CHECK(operation.committed_bytes() == 6);
        CHECK(received == "A");
        CHECK(calls == 1);
        CHECK(to_hex(operation.remaining_input()) == "01");
    }

    TEST_CASE("a break commits before reporting an undersized string") {
        auto        input   = to_bytes("7f6141");
        auto        decoder = ct::make_resumable_decoder(input);
        std::string received;
        auto        operation = decoder(ct::as_bounded_size<2, 4>(received));
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 3);
        CHECK(received == "A");

        input.insert(input.end(), {std::byte{0xff}, std::byte{9}});
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ct::status_code::size_limit_exceeded);
        CHECK(operation.committed_bytes() == 4);
        CHECK(to_hex(operation.remaining_input()) == "09");
    }

    TEST_CASE("a rejected sink piece leaves its split header committed without replaying earlier chunks") {
        auto                   input   = to_bytes("5f41015900");
        auto                   decoder = ct::make_resumable_decoder(input);
        std::vector<std::byte> delivered;
        auto                   operation = decoder(ct::as_bstr_sink([&](std::span<const std::byte> bytes) {
            delivered.insert(delivered.end(), bytes.begin(), bytes.end());
            return delivered.size() == 1 ? ct::status_code::success : ct::status_code::unexpected_group_size;
        }));
        REQUIRE_FALSE(operation.done());
        CHECK(operation.committed_bytes() == 3);
        CHECK(to_hex(delivered) == "01");

        const auto tail = to_bytes("0102ff09");
        input.insert(input.end(), tail.begin(), tail.end());
        REQUIRE(operation.resume() == ct::resume_state::done);
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == ct::status_code::unexpected_group_size);
        CHECK(operation.committed_bytes() == 6);
        CHECK(to_hex(operation.remaining_input()) == "02ff09");
        CHECK(to_hex(delivered) == "0102");
    }

    TEST_CASE("sink headers and indefinite delimiters bypass explicit token codecs") {
        const auto             wire = to_bytes("9f01ffbf0203ff7f6141ff5f4104ff");
        std::vector<int>       numbers;
        std::string            text;
        std::vector<std::byte> bytes;
        auto                   array = ct::as_array_sink<int>([&](int value) { numbers.push_back(value); });
        auto                   map   = ct::as_map_sink<int, int>([&](int key, int value) { numbers.insert(numbers.end(), {key, value}); });
        auto                   chars = ct::as_tstr_sink([&](std::string_view piece) { text.append(piece); });
        auto blob = ct::as_bstr_sink([&](std::span<const std::byte> piece) { bytes.insert(bytes.end(), piece.begin(), piece.end()); });

        std::vector<std::byte> input;
        auto                   decoder   = ct::make_resumable_decoder<explicit_tokens>(input);
        auto                   operation = decoder(array, map, chars, blob);
        for (auto byte : wire) {
            REQUIRE_FALSE(operation.done());
            input.push_back(byte);
            operation.resume();
        }
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == wire.size());
        CHECK(numbers == std::vector<int>{1, 2, 3});
        CHECK(text == "A");
        CHECK(bytes == to_bytes("04"));
    }

#if CBOR_TAGS_HAS_NAMED_REFLECTION
    TEST_CASE("named maps bypass explicit map header and delimiter codecs") {
        auto                     input   = to_bytes("bf617801ff");
        auto                     decoder = ct::make_resumable_decoder<explicit_tokens>(input);
        marker_test::named_value value{};
        auto                     operation = decoder(ct::as_named_map{value});
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(*operation.result() == input.size());
        CHECK(value.x == 1);
    }
#endif
}
