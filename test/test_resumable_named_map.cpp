#include "test_util.h"

#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>

#if CBOR_TAGS_HAS_NAMED_REFLECTION

#include <algorithm>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace cbor::tags;

// Boost.PFR can't read member names of types in an anonymous namespace on MSVC
namespace resumable_named_map_test {

using input_chunks = std::list<std::span<const std::byte>>;

struct named_station {
    std::string                name;
    std::vector<std::uint32_t> values;
    std::optional<std::string> note;
    int                        id;

    bool operator==(const named_station &) const = default;
};

struct named_position {
    double lat;
    double lon;
};

struct named_reading {
    std::string                    sensor;
    as_named_group<named_position> position;
    std::optional<std::uint32_t>   battery;
};

bool same_reading(const named_reading &lhs, const named_reading &rhs) {
    return lhs.sensor == rhs.sensor && lhs.position.value_.lat == rhs.position.value_.lat &&
           lhs.position.value_.lon == rhs.position.value_.lon && lhs.battery == rhs.battery;
}

struct named_extended {
    std::string                                            id;
    as_named_extension<std::map<std::string, std::string>> extra;
};

bool same_extended(const named_extended &lhs, const named_extended &rhs) {
    return lhs.id == rhs.id && lhs.extra.value_ == rhs.extra.value_;
}

struct by_length {
    bool operator()(std::string_view left, std::string_view right) const { return left.size() < right.size(); }
};

template <typename Compare = std::less<std::string>> struct named_multimap {
    int                                                          id{};
    as_named_extension<std::multimap<std::string, int, Compare>> extra;
};

struct named_sensor {
    int id{};
};

template <typename Self> struct sensor_key : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    resumable<status_code> resumable_decode(std::string &key) {
        std::string alias;
        auto        text   = as_tstr_sink([&](std::string_view piece) { alias.append(piece); });
        const auto  status = co_await static_cast<Self &>(*this)(text);
        if (status == status_code::success)
            key = alias == "sensor" ? "id" : alias;

        co_return status;
    }
};

// What a wire has to give at every input split: the value in sent, or the
// status when there is no value. The ordinary decoder has to give the same
template <typename T, typename Equal>
void check_named_map_splits(std::span<const std::byte> wire, const T *sent, status_code status, Equal equal) {
    const auto check = [&](const auto &result, const T &actual) {
        if (sent != nullptr) {
            REQUIRE(result.has_value());
            CHECK(equal(actual, *sent));
        } else {
            REQUIRE_FALSE(result.has_value());
            CHECK(result.error() == status);
        }
    };

    T          ordinary{};
    auto       ordinary_decoder = make_decoder(wire);
    const auto ordinary_result  = ordinary_decoder(as_named_map{ordinary});
    check(ordinary_result, ordinary);

    for (std::size_t cut = 0; cut <= wire.size(); ++cut) {
        CAPTURE(cut);
        input_chunks storage;
        auto         source = make_input_source(storage);
        T            actual{};
        auto         operation = make_resumable_decoder(source)(as_named_map{actual});
        storage.emplace_back(wire.first(cut));
        operation.resume();
        storage.emplace_back(wire.subspan(cut));
        operation.resume();

        REQUIRE(operation.done());
        const auto result = operation.result();
        check(result, actual);
        if (result)
            CHECK(*result == wire.size());
    }

    // One byte per resume: every field and element boundary suspends.
    std::vector<std::byte> input;
    auto                   decoder = make_resumable_decoder(input);
    T                      actual{};
    auto                   operation = decoder(as_named_map{actual});
    for (const auto byte : wire) {
        if (operation.done())
            break;
        input.push_back(byte);
        operation.resume();
    }

    REQUIRE(operation.done());
    check(operation.result(), actual);
}

// The wire decodes to sent
template <typename T, typename Equal> void check_named_map_value(std::span<const std::byte> wire, const T &sent, Equal equal) {
    check_named_map_splits<T>(wire, &sent, status_code::success, equal);
}

// The wire is refused with this status
template <typename T> void check_named_map_status(std::span<const std::byte> wire, status_code status) {
    check_named_map_splits<T>(wire, nullptr, status, [](const T &, const T &) { return false; });
}

std::string repeat(std::string_view hex, std::size_t count) {
    std::string result;
    for (std::size_t index = 0; index < count; ++index)
        result += hex;
    return result;
}

template <typename T> std::vector<std::byte> encode_named(const T &value) {
    std::vector<std::byte> wire;
    REQUIRE(make_encoder(wire)(as_named_map{value}));
    return wire;
}

} // namespace resumable_named_map_test

using namespace resumable_named_map_test;

TEST_SUITE("cbor_wire/resumable") {

    TEST_CASE("named maps resume per entry without repeating completed fields") {
        const named_station sent{
            .name   = std::string(100, 'n'),
            .values = {1, 10, 1000, 100000},
            .note   = std::string(40, 'x'),
            .id     = 7,
        };
        const auto wire = encode_named(sent);

        check_named_map_value(std::span<const std::byte>{wire}, sent, std::equal_to<>{});

        // The original failure: pieces smaller than a field duplicated it.
        std::vector<std::byte> input;
        auto                   decoder = make_resumable_decoder(input);
        named_station          received{};
        auto                   operation = decoder(as_named_map{received});
        for (std::size_t offset = 0; offset < wire.size(); offset += 16) {
            const auto count = std::min<std::size_t>(16, wire.size() - offset);
            input.insert(input.end(), wire.begin() + static_cast<std::ptrdiff_t>(offset),
                         wire.begin() + static_cast<std::ptrdiff_t>(offset + count));
            operation.resume();
        }
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(received.name.size() == 100);
        CHECK(received == sent);
    }

    TEST_CASE("named maps resume flattened groups, optionals and extension fields") {
        const named_reading reading{
            .sensor   = "thermo",
            .position = as_named_group<named_position>{named_position{.lat = 59.3, .lon = 18.1}},
            .battery  = 87,
        };
        check_named_map_value(std::span<const std::byte>{encode_named(reading)}, reading, same_reading);

        named_extended extended{.id = "device"};
        extended.extra.value_ = {{"k1", "v1"}, {"k2", std::string(30, 'v')}};
        check_named_map_value(std::span<const std::byte>{encode_named(extended)}, extended, same_extended);

        // {_ "name": "a", "values": [1], "id": 1}, a map of indefinite length
        // clang-format off
        const auto indefinite = to_bytes("bf" "646e616d65" "6161" "6676616c756573" "8101" "626964" "01" "ff");
        // clang-format on
        check_named_map_value(std::span<const std::byte>{indefinite}, named_station{"a", {1}, std::nullopt, 1}, std::equal_to<>{});
    }

    TEST_CASE("named maps report the ordinary status for malformed entries at every split") {
        // Entries reused below: "name": "a", "values": [], "id": 1.
        // clang-format off
        const std::string name_a    = "646e616d65" "6161";
        const std::string no_values = "6676616c756573" "80";
        const std::string id_1      = "626964" "01";

        const std::pair<std::string, status_code> cases[] = {
            {"a1" "637a7a7a" "01",                                 status_code::unexpected_group_size},       // unknown key "zzz"
            {"a4" + name_a + no_values + id_1 + "626964" "02",     status_code::unexpected_group_size},       // duplicate "id"
            {"a1" + id_1,                                          status_code::unexpected_group_size},       // missing required fields
            {"a4" + name_a + no_values + id_1 + "646e6f7465" "f6", status_code::no_match_for_tstr_on_buffer}, // explicit null for optional "note"
            {"80",                                                 status_code::no_match_for_map_on_buffer},  // not a map
            {"a1" "01" "01",                                       status_code::no_match_for_tstr_on_buffer}, // integer key
            {"a1" "74" + repeat("6b", 20) + "01",                  status_code::unexpected_group_size},       // 20-byte key, longer than every field
        };
        // clang-format on
        for (const auto &[hex, status] : cases) {
            CAPTURE(hex);
            const auto wire = to_bytes(hex);
            REQUIRE_FALSE(wire.empty());
            check_named_map_status<named_station>(wire, status);
        }
    }

    TEST_CASE("named map keys that can't match fail before their payload arrives") {
        // A key header declaring 1 GiB. Waiting for that payload, or reserving
        // it, would be pointless: no field name is that long.
        std::vector<std::byte> input   = to_bytes("a17a40000000");
        auto                   decoder = make_resumable_decoder(input);
        named_station          received{};
        auto                   operation = decoder(as_named_map{received});
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == status_code::unexpected_group_size);
    }

    TEST_CASE("a resumable key hook can accept names longer than the fixed field") {
        // Both maps contain {"sensor": 7}. The hook translates "sensor" to "id".
        for (std::string_view hex : {"a16673656e736f7207", "bf6673656e736f7207ff"}) {
            CAPTURE(hex);
            const auto wire = to_bytes(hex);
            for (std::size_t split = 0; split <= wire.size(); ++split) {
                CAPTURE(split);
                input_chunks storage{std::span{wire}.first(split)};
                named_sensor actual;
                auto         decoder   = make_resumable_decoder<sensor_key>(storage);
                auto         operation = decoder(as_named_map{actual});

                if (split != wire.size()) {
                    REQUIRE_FALSE(operation.done());
                    storage.emplace_back(std::span{wire}.subspan(split));
                    operation.resume();
                }

                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(*operation.result() == wire.size());
                CHECK(actual.id == 7);
            }
        }
    }

    TEST_CASE("named maps encode per entry with the ordinary bytes at every output split") {
        named_station  station{.name = std::string(100, 'n'), .values = {1, 10, 1000}, .note = std::nullopt, .id = 7};
        named_extended extended{.id = "device"};
        extended.extra.value_ = {{"k1", "v1"}, {"k2", std::string(30, 'v')}};
        const named_reading reading{
            .sensor   = "thermo",
            .position = as_named_group<named_position>{named_position{.lat = 59.3, .lon = 18.1}},
            .battery  = 87,
        };

        auto check = [](const auto &value) {
            const auto expected = encode_named(value);
            for (std::size_t cut = 0; cut <= expected.size(); ++cut) {
                CAPTURE(cut);
                std::vector<std::byte>          storage(expected.size());
                std::list<std::span<std::byte>> output;
                auto                            encoder   = make_resumable_encoder(output);
                auto                            operation = encoder(as_named_map{value});
                output.push_back(std::span{storage}.first(cut));
                operation.resume();
                output.push_back(std::span{storage}.subspan(cut));
                operation.resume();

                REQUIRE(operation.done());
                REQUIRE(operation.result());
                CHECK(operation.committed_bytes() == expected.size());
                CHECK(storage == expected);
            }
        };
        check(station);
        check(extended);
        check(reading);

        // Completed entries commit while the rest waits for output space.
        // Retrying the whole map would commit nothing until all of it fits.
        const auto                      expected = encode_named(station);
        std::vector<std::byte>          storage(expected.size());
        std::list<std::span<std::byte>> output;
        auto                            encoder   = make_resumable_encoder(output);
        auto                            operation = encoder(as_named_map{station});
        output.push_back(std::span{storage}.first(16));
        CHECK(operation.resume() == resume_state::need_output);
        CHECK(operation.committed_bytes() > 0);
        CHECK(operation.committed_bytes() <= 16);
    }

    TEST_CASE("named map encoders reject duplicate and shadowing multimap keys") {
        const auto check_rejection = [](const auto &sent) {
            std::vector<std::byte> ordinary;
            const auto             result = make_encoder(ordinary)(as_named_map{sent});
            REQUIRE_FALSE(result);
            CHECK(result.error() == status_code::error);

            std::vector<std::byte> output;
            auto                   encoder   = make_resumable_encoder(output);
            auto                   operation = encoder(as_named_map{sent});
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::error);
            CHECK(output.empty());
        };

        SUBCASE("duplicate extension key") {
            named_multimap<> sent{};
            sent.extra.value_ = {{"foo", 1}, {"bar", 2}, {"foo", 3}};
            check_rejection(sent);
        }

        SUBCASE("distinct keys equivalent under the extension map comparator") {
            named_multimap<by_length> sent{};
            sent.extra.value_ = {{"foo", 1}, {"bar", 2}};
            check_rejection(sent);
        }

        SUBCASE("extension key shadows a fixed field") {
            named_multimap<> sent{};
            sent.extra.value_ = {{"id", 1}};
            check_rejection(sent);
        }
    }

    TEST_CASE("named map encoders preserve distinct multimap extension keys") {
        named_multimap<> sent{};
        sent.id             = 7;
        sent.extra.value_   = {{"foo", 1}, {"bar", 2}};
        const auto ordinary = encode_named(sent);

        std::vector<std::byte> output;
        auto                   encoder   = make_resumable_encoder(output);
        auto                   operation = encoder(as_named_map{sent});
        REQUIRE(operation.done());
        REQUIRE(operation.result());
        CHECK(output == ordinary);

        check_named_map_value(output, sent, [](const auto &actual, const auto &expected) {
            return actual.id == expected.id && actual.extra.value_ == expected.extra.value_;
        });
    }

    TEST_CASE("named map encoding rejects a shadowing extension key before writing") {
        named_extended extended{.id = "device"};
        extended.extra.value_ = {{"id", "shadow"}};

        std::vector<std::byte> ordinary;
        const auto             expected = make_encoder(ordinary)(as_named_map{extended});
        REQUIRE_FALSE(expected);

        std::vector<std::byte> output;
        auto                   encoder   = make_resumable_encoder(output);
        auto                   operation = encoder(as_named_map{extended});
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == expected.error());
        CHECK(output.empty());
    }

    TEST_CASE("named map extension values with duplicate keys are rejected at every split") {
        // {"id": "a", "k": "v", "k": "w"}
        // clang-format off
        const auto duplicate = to_bytes("a3" "6269646161" "616b6176" "616b6177");
        check_named_map_status<named_extended>(duplicate, status_code::unexpected_group_size);
        // clang-format on
    }
}

#endif
