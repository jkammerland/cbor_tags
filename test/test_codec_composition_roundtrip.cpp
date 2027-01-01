#include "cbor_roundtrip.h"

#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/custom_1.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <cbor_tags/codec/typed_array.h>
#include <cbor_tags/codec/unique_ptr.h>

#if __has_include(<version>)
#include <version>
#endif

#if __has_include(<expected>) && defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <cbor_tags/codec/std_expected.h>
#include <expected>
#define CBOR_TAGS_TEST_HAS_STD_EXPECTED 1
#endif

#include <cstddef>
#include <cstdint>
#include <doctest/doctest.h>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

using namespace cbor::tags;
using namespace cbor::tags::custom_1;
using namespace cbor::tags::rfc8746;
using namespace cbor::tags::smart_ptr;
namespace test_support = cbor::tags::test;

#ifdef CBOR_TAGS_TEST_HAS_STD_EXPECTED
#endif

namespace {

enum class codec_report_state : std::uint8_t { idle, active, degraded };

struct compact_codec_event {
    std::string                                   name;
    std::variant<std::int64_t, std::string, bool> value;
    std::optional<std::string>                    unit;
    std::vector<std::vector<int>>                 windows;

    bool operator==(const compact_codec_event &) const = default;
};

struct compact_codec_report {
    codec_report_state                                state{};
    std::optional<std::string>                        note;
    std::vector<compact_codec_event>                  events;
    std::variant<std::string, std::vector<int>, bool> result;
    std::map<std::string, std::vector<int>>           history;

    bool operator==(const compact_codec_report &) const = default;
};

struct codec_owner {
    std::uint64_t            id{};
    std::string              name;
    std::vector<std::string> roles;

    bool operator==(const codec_owner &) const = default;
};

struct nullable_typed_report {
    codec_report_state                                   state{};
    std::optional<std::string>                           note;
    typed_array<std::int32_t>                            samples;
    std::variant<typed_array<double>, std::string>       result;
    std::unique_ptr<codec_owner>                         owner;
    std::unique_ptr<codec_owner>                         observer;
    std::map<std::string, std::vector<std::vector<int>>> groups;
};

struct nullable_typed_report_value {
    codec_report_state                                   state{};
    std::optional<std::string>                           note;
    std::vector<std::int32_t>                            samples;
    std::variant<std::vector<double>, std::string>       result;
    std::optional<codec_owner>                           owner;
    std::optional<codec_owner>                           observer;
    std::map<std::string, std::vector<std::vector<int>>> groups;

    bool operator==(const nullable_typed_report_value &) const = default;
};

nullable_typed_report_value semantic_value(const nullable_typed_report &report) {
    std::variant<std::vector<double>, std::string> result;
    if (report.result.index() == 0) {
        result = std::get<0>(report.result).values();
    } else {
        result = std::get<1>(report.result);
    }

    return {
        .state    = report.state,
        .note     = report.note,
        .samples  = report.samples.values(),
        .result   = std::move(result),
        .owner    = report.owner ? std::optional<codec_owner>{*report.owner} : std::nullopt,
        .observer = report.observer ? std::optional<codec_owner>{*report.observer} : std::nullopt,
        .groups   = report.groups,
    };
}

struct graph_codec_node {
    std::uint64_t              id{};
    std::string                name;
    typed_array<std::int16_t>  samples;
    std::optional<std::string> note;
};

struct graph_codec_report {
    codec_report_state                             state{};
    std::shared_ptr<graph_codec_node>              primary;
    std::vector<std::shared_ptr<graph_codec_node>> mirrors;
    std::string                                    selected;
    std::unique_ptr<codec_owner>                   fallback;
    std::map<std::string, std::vector<int>>        history;
};

struct graph_codec_cycle_node {
    typed_array<std::int16_t>               samples;
    std::shared_ptr<graph_codec_cycle_node> next;
};

#ifdef CBOR_TAGS_TEST_HAS_STD_EXPECTED

struct codec_error {
    std::uint32_t code{};
    std::string   message;

    bool operator==(const codec_error &) const = default;
};

struct expected_typed_report {
    codec_report_state                                     state{};
    std::expected<typed_array<std::int32_t>, codec_error>  samples;
    std::expected<std::optional<std::string>, codec_error> note;
    std::variant<std::string, bool>                        result;
    std::map<std::string, std::vector<int>>                history;
};

struct expected_typed_report_value {
    codec_report_state                                     state{};
    std::expected<std::vector<std::int32_t>, codec_error>  samples;
    std::expected<std::optional<std::string>, codec_error> note;
    std::variant<std::string, bool>                        result;
    std::map<std::string, std::vector<int>>                history;

    bool operator==(const expected_typed_report_value &) const = default;
};

expected_typed_report_value semantic_value(const expected_typed_report &report) {
    std::expected<std::vector<std::int32_t>, codec_error> samples = std::unexpected<codec_error>{codec_error{}};
    if (report.samples) {
        samples = report.samples->values();
    } else {
        samples = std::unexpected<codec_error>{report.samples.error()};
    }

    return {report.state, std::move(samples), report.note, report.result, report.history};
}

#endif

} // namespace

TEST_CASE("custom codec roundtrips realistic aggregate composition") {
    auto check_roundtrip = [](const compact_codec_report &input) {
        compact_codec_report output;
        auto                 encoded = as_ref(static_tag<61000>{}, input);
        auto                 decoded = as_ref(static_tag<61000>{}, output);

        test_support::roundtrip_into<codec::custom_1>(encoded, decoded);
        CHECK(output == input);
    };

    const std::vector<compact_codec_event> events{
        {.name = "temperature", .value = std::int64_t{-12}, .unit = std::string{"C"}, .windows = {{1, 2, 3}, {4}}},
        {.name = "mode", .value = std::string{"maintenance"}, .unit = std::nullopt, .windows = {{5, 6}}},
        {.name = "interlock", .value = true, .unit = std::nullopt, .windows = {}},
    };
    const std::map<std::string, std::vector<int>> history{{"recent", {1, 2, 3}}, {"older", {4}}};

    SUBCASE("text result and engaged optional") {
        check_roundtrip({.state   = codec_report_state::active,
                         .note    = std::string{"calibrated"},
                         .events  = events,
                         .result  = std::string{"ready"},
                         .history = history});
    }
    SUBCASE("array result and disengaged optional") {
        check_roundtrip({.state   = codec_report_state::idle,
                         .note    = std::nullopt,
                         .events  = events,
                         .result  = std::vector<int>{7, 8, 9},
                         .history = history});
    }
    SUBCASE("simple result") {
        check_roundtrip(
            {.state = codec_report_state::degraded, .note = std::string{"fault"}, .events = events, .result = false, .history = history});
    }
}

TEST_CASE("typed array and unique pointer codecs roundtrip aggregate composition") {
    auto check_roundtrip = [](const nullable_typed_report &input) {
        const auto output = test_support::roundtrip<codec::typed_array, codec::unique_ptr>(input);
        CHECK(semantic_value(output) == semantic_value(input));
    };

    SUBCASE("typed result with engaged pointers and optional") {
        nullable_typed_report input{
            .state    = codec_report_state::active,
            .note     = std::string{"calibrated"},
            .samples  = typed_array<std::int32_t>{{1, -2, 3}},
            .result   = typed_array<double>{{1.5, -2.25}},
            .owner    = std::make_unique<codec_owner>(codec_owner{.id = 1, .name = "primary", .roles = {"write", "read"}}),
            .observer = std::make_unique<codec_owner>(codec_owner{.id = 2, .name = "observer", .roles = {"read"}}),
            .groups   = {{"primary", {{1, 2}, {3}}}, {"secondary", {{4, 5, 6}}}},
        };

        check_roundtrip(input);
    }

    SUBCASE("text result with null pointers and optional") {
        nullable_typed_report input{
            .state    = codec_report_state::idle,
            .note     = std::nullopt,
            .samples  = typed_array<std::int32_t>{0},
            .result   = std::string{"offline"},
            .owner    = nullptr,
            .observer = nullptr,
            .groups   = {{"empty", {}}},
        };

        check_roundtrip(input);
    }
}

TEST_CASE("typed array unique and shared pointer codecs preserve aggregate identity") {
    auto check_roundtrip = [](graph_codec_report &input) {
        std::vector<std::byte> buffer;
        auto                   enc = make_encoder<codec::typed_array, codec::unique_ptr, codec::shared_ptr>(buffer);
        REQUIRE(enc(input));

        graph_codec_report output;
        auto               dec = make_decoder<codec::typed_array, codec::unique_ptr, codec::shared_ptr>(buffer);
        REQUIRE(dec(output));
        REQUIRE(dec.tell() == buffer.end());

        CHECK_EQ(output.state, input.state);
        REQUIRE(static_cast<bool>(output.primary));
        CHECK_EQ(output.primary->id, input.primary->id);
        CHECK_EQ(output.primary->name, input.primary->name);
        CHECK_EQ(output.primary->samples.values(), input.primary->samples.values());
        CHECK_EQ(output.primary->note, input.primary->note);
        REQUIRE_EQ(output.mirrors.size(), input.mirrors.size());
        REQUIRE_EQ(output.mirrors.size(), 5U);
        const auto primary_address = static_cast<const void *>(output.primary.get());
        CHECK(static_cast<const void *>(output.mirrors[0].get()) == primary_address);
        REQUIRE(static_cast<bool>(output.mirrors[1]));
        CHECK_FALSE(static_cast<bool>(output.mirrors[2]));
        CHECK(static_cast<const void *>(output.mirrors[3].get()) == primary_address);
        CHECK(static_cast<const void *>(output.mirrors[4].get()) == static_cast<const void *>(output.mirrors[1].get()));
        CHECK_EQ(output.mirrors[1]->id, input.mirrors[1]->id);
        CHECK_EQ(output.mirrors[1]->name, input.mirrors[1]->name);
        CHECK_EQ(output.mirrors[1]->samples.values(), input.mirrors[1]->samples.values());
        CHECK_EQ(output.mirrors[1]->note, input.mirrors[1]->note);
        CHECK_EQ(output.history, input.history);

        CHECK_EQ(output.selected, input.selected);

        CHECK_EQ(static_cast<bool>(output.fallback), static_cast<bool>(input.fallback));
        if (input.fallback) {
            REQUIRE(static_cast<bool>(output.fallback));
            CHECK(*output.fallback == *input.fallback);
        }
    };

    auto primary = std::make_shared<graph_codec_node>(
        graph_codec_node{.id = 1, .name = "primary", .samples = typed_array<std::int16_t>{{1, 2, 3}}, .note = "live"});
    auto secondary = std::make_shared<graph_codec_node>(
        graph_codec_node{.id = 2, .name = "secondary", .samples = typed_array<std::int16_t>{{4, 5}}, .note = std::nullopt});

    SUBCASE("shared pointers and non-null unique pointer") {
        graph_codec_report input{.state    = codec_report_state::active,
                                 .primary  = primary,
                                 .mirrors  = {primary, secondary, nullptr, primary, secondary},
                                 .selected = "automatic",
                                 .fallback = std::make_unique<codec_owner>(codec_owner{.id = 3, .name = "fallback", .roles = {"read"}}),
                                 .history  = {{"recent", {1, 2, 3}}}};
        check_roundtrip(input);
    }

    SUBCASE("text variant and null unique pointer") {
        graph_codec_report input{.state    = codec_report_state::degraded,
                                 .primary  = primary,
                                 .mirrors  = {primary, secondary, nullptr, primary, secondary},
                                 .selected = std::string{"manual"},
                                 .fallback = nullptr,
                                 .history  = {{"recent", {4, 5}}}};
        check_roundtrip(input);
    }
}

TEST_CASE("composed shared pointer stack rejects cycles") {
    SUBCASE("typed graph cycle") {
        auto cycle     = std::make_shared<graph_codec_cycle_node>();
        cycle->samples = typed_array<std::int16_t>{{1, 2, 3}};
        cycle->next    = cycle;

        std::vector<std::byte> buffer;
        auto                   enc    = make_encoder<codec::typed_array, codec::unique_ptr, codec::shared_ptr>(buffer);
        const auto             result = enc(cycle);
        cycle->next.reset();

        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::error);
    }
}

#ifdef CBOR_TAGS_TEST_HAS_STD_EXPECTED

TEST_CASE("typed array and std expected codecs roundtrip success and error aggregate states") {
    auto check_roundtrip = [](const expected_typed_report &input) {
        const auto output = test_support::roundtrip<codec::typed_array, codec::std_expected>(input);
        CHECK(semantic_value(output) == semantic_value(input));
    };

    SUBCASE("value alternatives") {
        expected_typed_report input{
            codec_report_state::active,
            typed_array<std::int32_t>{{1, -2, 3}},
            std::optional<std::string>{"calibrated"},
            std::string{"ready"},
            {{"recent", {1, 2, 3}}},
        };

        check_roundtrip(input);
    }

    SUBCASE("error alternatives") {
        expected_typed_report input{
            codec_report_state::degraded,
            std::unexpected<codec_error>{codec_error{17, "samples unavailable"}},
            std::unexpected<codec_error>{codec_error{18, "note unavailable"}},
            false,
            {{"failed", {17, 18}}},
        };

        check_roundtrip(input);
    }
}

#endif
