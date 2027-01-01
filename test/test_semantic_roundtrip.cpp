#include "cbor_roundtrip.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <doctest/doctest.h>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace test_support = cbor::tags::test;

namespace {

enum class telemetry_state : std::uint8_t { starting, active, degraded };

struct diagnostic_snapshot {
    static constexpr std::uint64_t cbor_tag = 60100;

    std::uint32_t                           code{};
    std::string                             message;
    std::map<std::string, std::vector<int>> channels;

    bool operator==(const diagnostic_snapshot &) const = default;
};

using sample_value = std::variant<std::int64_t, std::string, bool>;

struct telemetry_sample {
    static constexpr std::uint64_t cbor_tag = 60101;

    std::string                   source;
    sample_value                  value;
    std::optional<std::string>    unit;
    std::vector<std::vector<int>> windows;

    bool operator==(const telemetry_sample &) const = default;
};

using telemetry_payload = std::variant<std::int64_t, std::string, std::vector<std::byte>, diagnostic_snapshot>;

struct telemetry_frame {
    std::uint64_t                                               sequence{};
    telemetry_state                                             state{};
    std::optional<std::string>                                  device_name;
    std::vector<telemetry_sample>                               samples;
    telemetry_payload                                           payload;
    std::map<std::string, std::variant<int, std::string, bool>> attributes;
    std::array<std::uint16_t, 3>                                calibration{};
    std::optional<diagnostic_snapshot>                          diagnostic;

    bool operator==(const telemetry_frame &) const = default;
};

telemetry_frame make_frame(telemetry_payload payload) {
    return {
        .sequence    = 42,
        .state       = telemetry_state::degraded,
        .device_name = std::string{"line-controller"},
        .samples =
            {
                {.source = "temperature", .value = std::int64_t{-12}, .unit = std::string{"C"}, .windows = {{1, 2, 3}, {4}}},
                {.source = "mode", .value = std::string{"maintenance"}, .unit = std::nullopt, .windows = {{5, 6}}},
                {.source = "interlock", .value = true, .unit = std::nullopt, .windows = {}},
            },
        .payload = std::move(payload),
        .attributes =
            {
                {"attempt", 3},
                {"operator", std::string{"night-shift"}},
                {"verified", true},
            },
        .calibration = {11, 22, 33},
        .diagnostic  = diagnostic_snapshot{.code = 7, .message = "sensor drift", .channels = {{"raw", {8, 9}}, {"filtered", {10}}}},
    };
}

} // namespace

TEST_CASE("core roundtrips every payload alternative in a realistic aggregate") {
    SUBCASE("integer payload") {
        const auto input  = make_frame(std::int64_t{-9001});
        const auto output = test_support::roundtrip(input);
        CHECK(output == input);
    }

    SUBCASE("text payload") {
        const auto input  = make_frame(std::string{"manual override"});
        const auto output = test_support::roundtrip(input);
        CHECK(output == input);
    }

    SUBCASE("binary payload") {
        const auto input  = make_frame(std::vector<std::byte>{std::byte{0x00}, std::byte{0x7f}, std::byte{0xff}});
        const auto output = test_support::roundtrip(input);
        CHECK(output == input);
    }

    SUBCASE("tagged aggregate payload") {
        const auto input = make_frame(
            diagnostic_snapshot{.code = 19, .message = "over current", .channels = {{"phase-a", {1, 3, 5}}, {"phase-b", {2, 4, 6}}}});
        const auto output = test_support::roundtrip(input);
        CHECK(output == input);
    }
}

TEST_CASE("core roundtrips empty containers and disengaged optionals in aggregate composition") {
    telemetry_frame input{
        .sequence    = 0,
        .state       = telemetry_state::starting,
        .device_name = std::nullopt,
        .samples     = {},
        .payload     = std::vector<std::byte>{},
        .attributes  = {},
        .calibration = {0, 0, 0},
        .diagnostic  = std::nullopt,
    };

    const auto output = test_support::roundtrip(input);
    CHECK(output == input);
}

TEST_CASE("core roundtrip replaces preseeded scalar optional and variant state") {
    auto input = make_frame(std::string{"fresh"});
    input.device_name.reset();
    input.diagnostic.reset();
    telemetry_frame output;
    output.sequence    = 999;
    output.state       = telemetry_state::active;
    output.device_name = std::string{"stale"};
    output.payload     = diagnostic_snapshot{.code = 999, .message = "stale", .channels = {{"old", {99}}}};
    output.calibration = {99, 99, 99};
    output.diagnostic  = diagnostic_snapshot{.code = 998, .message = "stale", .channels = {}};

    test_support::roundtrip_into(input, output);
    CHECK(output == input);
}

TEST_CASE("core map decoding follows the destination's insertion policy") {
    const std::map<int, int> source{{1, 10}, {2, 20}};

    SUBCASE("a map updates existing keys") {
        std::map<int, int> destination{{1, 99}, {7, 70}};
        test_support::roundtrip_into(source, destination);
        CHECK(destination == std::map<int, int>{{1, 10}, {2, 20}, {7, 70}});
    }

    SUBCASE("a multimap retains every entry") {
        std::multimap<int, int> destination{{1, 99}, {7, 70}};
        test_support::roundtrip_into(source, destination);
        CHECK(destination == std::multimap<int, int>{{1, 99}, {1, 10}, {2, 20}, {7, 70}});
    }
}
