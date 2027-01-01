#include "test_util.h"

#include <algorithm>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/codec.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <cbor_tags/codec/unique_ptr.h>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <doctest/doctest.h>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#include <version>

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
#include <cbor_tags/codec/std_expected.h>
#endif

#if defined(__cpp_lib_indirect) && __cpp_lib_indirect >= 202502L
#include <cbor_tags/codec/std_indirect.h>
#endif

using namespace cbor::tags;

namespace {

// A peer sends positions as [y, x], the struct has x first
struct position {
    int x{};
    int y{};

    friend bool operator==(const position &, const position &) = default;

    friend std::ostream &operator<<(std::ostream &out, const position &value) { return out << "{x=" << value.x << " y=" << value.y << "}"; }
};

// One field, so a decoder that has read a header hands it on to that field
struct holder {
    position where;

    friend bool operator==(const holder &, const holder &) = default;

    friend std::ostream &operator<<(std::ostream &out, const holder &value) { return out << "{where=" << value.where << "}"; }
};

// Tagged, a variant reads the tag before it knows which alternative it is
template <std::uint64_t Tag> struct reading {
    static constexpr std::uint64_t cbor_tag = Tag;
    int                            value{};

    friend bool operator==(const reading &, const reading &) = default;

    friend std::ostream &operator<<(std::ostream &out, const reading &value) { return out << "{value=" << value.value << "}"; }
};

struct tagged_text {
    static constexpr std::uint64_t cbor_tag = 100;
    std::string                    text;

    friend bool operator==(const tagged_text &, const tagged_text &) = default;
};

// An encoder writes an enum as the number it is made of, through the codecs
// for that number. Reading one has to go through them as well
enum class level : std::uint32_t { unset = 0, low = 1007, high = 2000 };

// These have no reflected payload; only their codec supplies a complete item.
struct marker {
    bool operator==(const marker &) const = default;
};

struct tagged_marker {
    static constexpr std::uint64_t cbor_tag = 100;

    bool operator==(const tagged_marker &) const = default;
};

// Resumable decoders construct these codecs through intermediate mixins.
// NOLINTNEXTLINE(bugprone-crtp-constructor-accessibility)
template <typename Self> struct markers : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(marker &) {
        unsigned   value{};
        const auto status = static_cast<Self &>(*this).decode(value);
        if (status != status_code::success)
            return status;
        return value == 7U ? status_code::success : status_code::error;
    }

    status_code decode(tagged_marker &) {
        auto      &self   = static_cast<Self &>(*this);
        const auto status = self.decode(static_tag<100>{});
        if (status != status_code::success)
            return status;
        marker payload;
        return decode(payload);
    }
};

template <typename Self> struct count_tags : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;
    unsigned seen{};

    status_code observe_decoded_cbor_tag(std::uint64_t) {
        ++seen;
        return status_code::success;
    }

  private:
    friend Self;
    count_tags() = default;
};

// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct reject_tags : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;
    status_code observe_decoded_cbor_tag(std::uint64_t) { return status_code::unsupported_operation; }
};

// The codecs from centi_degrees through offset_readings only have decode(T &).
// They read the first byte themselves.

// A sensor sends whole centi-degrees, 2150 is 21.50
template <typename Self> struct centi_degrees : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(float &degrees) {
        std::int64_t centi{};
        const auto   status = static_cast<Self &>(*this).decode(centi);
        if (status == status_code::success)
            degrees = static_cast<float>(centi) / 100.0F;
        return status;
    }
};

// y comes first on the wire
template <typename Self> struct y_first : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(position &value) { return static_cast<Self &>(*this).decode(wrap_as_array{value.y, value.x}); }
};

// 1000 more than on the wire, so the value says that the codec ran
template <typename Self> struct offset_numbers : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(std::uint32_t &value) {
        std::uint64_t wire_value{};
        const auto    status = static_cast<Self &>(*this).decode(wire_value);
        if (status == status_code::success)
            value = static_cast<std::uint32_t>(wire_value + 1000);
        return status;
    }
};

// The public call returns incomplete as a status, rather than throwing it.
template <typename Self> struct checked_numbers : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(std::uint32_t &value) {
        std::uint64_t wire_value{};
        const auto    result = static_cast<Self &>(*this)(wire_value);
        if (!result)
            return result.error();
        if (wire_value > std::numeric_limits<std::uint32_t>::max() - 1000U)
            return status_code::error;
        value = static_cast<std::uint32_t>(wire_value + 1000);
        return status_code::success;
    }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

// Reads the tag itself, and 1000 more than on the wire again
// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct offset_readings : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    template <std::uint64_t Tag> status_code decode(reading<Tag> &value) {
        auto &self = static_cast<Self &>(*this);

        as_tag_any tag;
        auto       status = self.decode(tag);
        if (status != status_code::success)
            return status;
        if (tag.tag != Tag)
            return status_code::no_match_for_tag;

        status = self.decode(value.value);
        if (status == status_code::success)
            value.value += 1000;
        return status;
    }
};

// A separate codec handles a reading whose tag the variant has already read.
template <typename Self> struct marked_readings : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(reading<100> &value, std::uint64_t tag) {
        if (tag != 100)
            return status_code::no_match_for_tag;

        const auto status = static_cast<Self &>(*this).decode(value.value);
        if (status == status_code::success)
            value.value += 2000;
        return status;
    }
};

// Both forms: 1000 more from the first byte, 2000 more with the header read
template <typename Self> struct marked_numbers : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(std::uint32_t &value) {
        std::uint64_t wire_value{};
        const auto    status = static_cast<Self &>(*this).decode(wire_value);
        if (status == status_code::success)
            value = static_cast<std::uint32_t>(wire_value + 1000);
        return status;
    }

    status_code decode(std::uint32_t &value, major_type major, std::byte additional_info) {
        std::uint64_t wire_value{};
        const auto    status = static_cast<Self &>(*this).decode(wire_value, major, additional_info);
        if (status == status_code::success)
            value = static_cast<std::uint32_t>(wire_value + 2000);
        return status;
    }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

status_code parse_port(std::string_view text, std::uint16_t &port) {
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), port);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() ? status_code::success : status_code::error;
}

// A port comes as a number or as decimal text. The variant in here asks for
// the very type this codec is for, at the byte the codec started on
// NOLINTBEGIN(bugprone-crtp-constructor-accessibility)
template <typename Self> struct self_asking_port : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(std::uint16_t &port) {
        std::variant<std::uint16_t, std::string> wire;
        const auto                               status = static_cast<Self &>(*this).decode(wire);
        if (status != status_code::success)
            return status;

        if (const auto *number = std::get_if<std::uint16_t>(&wire)) {
            port = *number;
            return status_code::success;
        }
        return parse_port(std::get<std::string>(wire), port);
    }
};

// The same port with the header read first. decode(value, major, info) is the
// decoder's own read of a number, it does not come back to the codec
template <typename Self> struct port_or_text : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(std::uint16_t &port) {
        auto &self               = static_cast<Self &>(*this);
        const auto [major, info] = self.read_initial_byte();

        if (major == major_type::UnsignedInteger)
            return self.decode(port, major, info);

        std::string text;
        const auto  status = self.decode(text, major, info);
        return status == status_code::success ? parse_port(text, port) : status;
    }
};

// float asks for a double and double asks for a float, both at the same byte
template <typename Self> struct each_others : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(float &value) {
        std::optional<double> wide;
        const auto            status = static_cast<Self &>(*this).decode(wide);
        if (status == status_code::success && wide)
            value = static_cast<float>(*wide);
        return status;
    }

    status_code decode(double &value) {
        std::optional<float> narrow;
        const auto           status = static_cast<Self &>(*this).decode(narrow);
        if (status == status_code::success && narrow)
            value = *narrow;
        return status;
    }
};
// NOLINTEND(bugprone-crtp-constructor-accessibility)

} // namespace

// All of them only write the value once they have it, so the resumable
// decoder may run them again from the start
namespace cbor::tags {

template <typename T, typename Self> struct resumable_retry_traits<T, reject_tags<Self>> {
    static constexpr bool decode = true;
};

template <typename Self> struct resumable_retry_traits<marker, markers<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<tagged_marker, markers<Self>> {
    static constexpr bool decode = true;
};

template <typename Self> struct resumable_retry_traits<float, centi_degrees<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<position, y_first<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<std::uint32_t, offset_numbers<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<std::uint32_t, checked_numbers<Self>> {
    static constexpr bool decode = true;
};
template <std::uint64_t Tag, typename Self> struct resumable_retry_traits<reading<Tag>, offset_readings<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<reading<100>, marked_readings<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<std::uint32_t, marked_numbers<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<std::uint16_t, self_asking_port<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<std::uint16_t, port_or_text<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<float, each_others<Self>> {
    static constexpr bool decode = true;
};
template <typename Self> struct resumable_retry_traits<double, each_others<Self>> {
    static constexpr bool decode = true;
};

// A unique pointer gets a new pointee on every run
template <typename T, typename Self> struct resumable_retry_traits<std::unique_ptr<T>, codec::unique_ptr<Self>> {
    static constexpr bool decode = true;
};

} // namespace cbor::tags

namespace {

using input_chunks = std::list<std::span<const std::byte>>;

// Every wire below is followed by 42. A decoder that ends up in the wrong
// place after the value reads something else there
constexpr std::string_view TRAILER_HEX{"182a"};
constexpr int              TRAILER{42};

// One T and the trailer, with an ordinary decoder over the whole input
template <typename T, typename Input, template <typename> typename... Codecs> T read_one_shot(const Input &input) {
    T   value{};
    int trailer{};

    auto decoder = make_decoder<Codecs...>(input);
    auto result  = decoder(value, trailer);

    REQUIRE(result);
    CHECK(trailer == TRAILER);
    return value;
}

// The same with a resumable decoder that gets the input in pieces of this size
template <typename T, template <typename> typename... Codecs> T read_resumable(const std::vector<std::byte> &bytes, std::size_t piece) {
    const std::span<const std::byte> input{bytes};
    input_chunks                     storage;
    auto                             source = make_input_source(storage);

    T   value{};
    int trailer{};

    auto decoder   = make_resumable_decoder<Codecs...>(source);
    auto operation = decoder(value, trailer);

    for (std::size_t offset = 0; offset < input.size() && !operation.done(); offset += piece) {
        storage.emplace_back(input.subspan(offset, std::min(piece, input.size() - offset)));
        operation.resume();
    }

    REQUIRE(operation.done());
    REQUIRE(operation.result());
    CHECK(*operation.result() == bytes.size());
    CHECK(trailer == TRAILER);
    return value;
}

// The bytes through an ordinary decoder, from a vector and from a deque. Each
// value that comes back is handed to look
template <typename T, template <typename> typename... Codecs> void check_one_shot_reads(std::string_view hex, const auto &look) {
    CAPTURE(hex);
    const auto                  bytes = to_bytes(std::string(hex) + std::string(TRAILER_HEX));
    const std::deque<std::byte> segments(bytes.begin(), bytes.end());

    {
        INFO("ordinary");
        look(read_one_shot<T, std::vector<std::byte>, Codecs...>(bytes));
    }
    {
        INFO("ordinary, input that isn't contiguous");
        look(read_one_shot<T, std::deque<std::byte>, Codecs...>(segments));
    }
}

// And through a resumable decoder as well, in one piece and a byte at a time
template <typename T, template <typename> typename... Codecs> void check_reads_as(std::string_view hex, const auto &look) {
    check_one_shot_reads<T, Codecs...>(hex, look);

    CAPTURE(hex);
    const auto bytes = to_bytes(std::string(hex) + std::string(TRAILER_HEX));

    {
        INFO("resumable");
        look(read_resumable<T, Codecs...>(bytes, bytes.size()));
    }
    {
        INFO("resumable, a byte at a time");
        look(read_resumable<T, Codecs...>(bytes, 1));
    }
}

// All four have to come out as the value written here
template <typename T, template <typename> typename... Codecs> void check_reads(std::string_view hex, const T &expected) {
    check_reads_as<T, Codecs...>(hex, [&](const T &value) { CHECK(value == expected); });
}

// The bytes are no T. An ordinary decoder has to end with this status, a
// resumable one has to refuse them however the input is cut up
template <typename T, template <typename> typename... Codecs> void check_rejects(std::string_view hex, status_code expected) {
    CAPTURE(hex);
    const auto                  bytes = to_bytes(std::string(hex) + std::string(TRAILER_HEX));
    const std::deque<std::byte> segments(bytes.begin(), bytes.end());

    const auto ordinary = [&](const auto &input) {
        T value{};

        auto decoder = make_decoder<Codecs...>(input);
        auto result  = decoder(value);

        REQUIRE_FALSE(result);
        CHECK(result.error() == expected);
    };
    {
        INFO("ordinary");
        ordinary(bytes);
    }
    {
        INFO("ordinary, input that isn't contiguous");
        ordinary(segments);
    }

    for (const auto piece : {bytes.size(), std::size_t{1}}) {
        INFO("resumable");
        CAPTURE(piece);
        const std::span<const std::byte> input{bytes};
        input_chunks                     storage;
        auto                             source = make_input_source(storage);

        T value{};

        auto decoder   = make_resumable_decoder<Codecs...>(source);
        auto operation = decoder(value);

        for (std::size_t offset = 0; offset < input.size() && !operation.done(); offset += piece) {
            storage.emplace_back(input.subspan(offset, std::min(piece, input.size() - offset)));
            operation.resume();
        }

        REQUIRE(operation.done());
        CHECK_FALSE(operation.result());
    }
}

// For a pointer: it has to come back holding this
template <typename Pointer> auto points_at(typename Pointer::element_type expected) {
    return [expected](const Pointer &value) {
        REQUIRE(value);
        CHECK(*value == expected);
    };
}

} // namespace

TEST_SUITE("cbor_wire/codec_first_byte") {
    TEST_CASE("std variant decodes a qualified alternative through its mutable value type") {
        const auto                                 bytes = to_bytes("07");
        std::variant<volatile std::uint32_t, bool> value{false};
        REQUIRE(make_decoder<offset_numbers>(bytes)(value));
        REQUIRE(value.index() == 0);
        const auto number = std::get<0>(value);
        CHECK(number == 1007);
    }

    TEST_CASE("an enum propagates incomplete and terminal statuses from its integer codec") {
        // All integer bytes must arrive before the resumable operation can finish.
        check_reads<level, checked_numbers>("1903e8", level::high);

        for (const auto hex : {"19", "1903", "1bffffffffffffffff"}) {
            CAPTURE(hex);
            const auto bytes  = to_bytes(hex);
            level      value  = level::low;
            const auto result = make_decoder<checked_numbers>(bytes)(value);
            REQUIRE_FALSE(result);
            CHECK(result.error() == (hex == std::string_view{"1bffffffffffffffff"} ? status_code::error : status_code::incomplete));
            CHECK(value == level::low);
        }
    }

    TEST_CASE("a first-byte codec supplies the complete item after a header or tag") {
        using decoder_type = decltype(make_decoder<markers>(std::declval<const std::vector<std::byte> &>()));
        using core_type    = decltype(make_decoder(std::declval<const std::vector<std::byte> &>()));
        using context      = detail::payload_decode_context;

        CHECK(detail::codec_payload_encodes_one_item<decoder_type, marker>(detail::payload_context<context::header>{}));
        CHECK(detail::codec_payload_encodes_one_item<decoder_type, tagged_marker>(detail::payload_context<context::tag>{}));
        CHECK(detail::codec_payload_encodes_one_item<decoder_type, std::optional<marker>>());
        CHECK(detail::codec_payload_encodes_one_item<decoder_type, std::vector<marker>>());
        CHECK_FALSE(detail::codec_payload_encodes_one_item<core_type, marker>(detail::payload_context<context::header>{}));
        CHECK_FALSE(detail::codec_payload_encodes_one_item<core_type, tagged_marker>(detail::payload_context<context::tag>{}));

        check_reads<std::optional<marker>, markers>("07", marker{});
        check_reads<std::vector<marker>, markers>("9f0707ff", {marker{}, marker{}});
        check_reads<std::variant<tagged_marker, int>, markers>("d86407", tagged_marker{});
    }

#if defined(__cpp_lib_expected) && __cpp_lib_expected >= 202202L
    TEST_CASE("std expected accepts nested payloads supplied by a first-byte codec") {
        using optional_value = std::expected<std::optional<marker>, int>;
        using array_value    = std::expected<std::vector<marker>, int>;
        using variant_value  = std::expected<std::variant<tagged_marker, int>, int>;

        check_one_shot_reads<optional_value, codec::std_expected, markers>("82f507", [](const optional_value &value) {
            REQUIRE(value.has_value());
            CHECK(value->has_value());
        });
        check_one_shot_reads<array_value, codec::std_expected, markers>("82f59f0707ff", [](const array_value &value) {
            REQUIRE(value.has_value());
            CHECK(value->size() == 2);
        });
        check_one_shot_reads<variant_value, codec::std_expected, markers>("82f5d86407", [](const variant_value &value) {
            REQUIRE(value.has_value());
            CHECK(std::holds_alternative<tagged_marker>(*value));
        });

        // The codec must still reject a different marker and an incomplete integer.
        for (const auto hex : {"82f508", "82f51900"}) {
            CAPTURE(hex);
            const auto     bytes = to_bytes(hex);
            optional_value value;
            const auto     result = make_decoder<codec::std_expected, markers>(bytes)(value);
            REQUIRE_FALSE(result);
            CHECK(result.error() == (hex == std::string_view{"82f508"} ? status_code::error : status_code::incomplete));
        }
    }
#endif

    TEST_CASE("a decode(T &) codec reads a number where the decoder starts on it") { check_reads<float, centi_degrees>("190866", 21.5F); }

    TEST_CASE("a decode(T &) codec reads a number right inside an optional") {
        check_reads<std::optional<float>, centi_degrees>("190866", 21.5F);
    }

    TEST_CASE("a decode(T &) codec reads the elements of an array of known length") {
        check_reads<std::vector<float>, centi_degrees>("821908661908e3", {21.5F, 22.75F});
    }

    TEST_CASE("a decode(T &) codec reads the elements of an indefinite array") {
        check_reads<std::vector<float>, centi_degrees>("9f1908661908e3ff", {21.5F, 22.75F});
    }

    TEST_CASE("a decode(T &) codec reads the values of an indefinite map") {
        check_reads<std::map<int, float>, centi_degrees>("bf01190866021908e3ff", {{1, 21.5F}, {2, 22.75F}});
    }

    TEST_CASE("a decode(T &) codec reads the keys of an indefinite map") {
        check_reads<std::map<std::uint32_t, int>, offset_numbers>("bf01020304ff", {{1001U, 2}, {1003U, 4}});
    }

    TEST_CASE("a decode(T &) codec reads an alternative of a variant") {
        check_reads<std::variant<std::uint32_t, std::string>, offset_numbers>("07", std::uint32_t{1007});
    }

    TEST_CASE("a decode(T &) codec for the number an enum is made of reads the enum") {
        check_reads<level, offset_numbers>("07", level::low);

        // 1000 takes three bytes, so the step back crosses the pieces of a split input
        check_reads<level, offset_numbers>("1903e8", level::high);
        check_reads<std::optional<level>, offset_numbers>("1903e8", level::high);
        check_reads<std::vector<level>, offset_numbers>("9f071903e8ff", {level::low, level::high});
    }

    TEST_CASE("a direct aggregate decode uses the first-byte codec before reflecting fields") {
        // Reflection would assign 7 to x. The codec reads y first.
        check_reads<position, y_first>("820703", position{.x = 3, .y = 7});
    }

    TEST_CASE("a decode(T &) codec reads a struct right inside an optional") {
        check_reads<std::optional<position>, y_first>("820703", position{.x = 3, .y = 7});
    }

    TEST_CASE("a decode(T &) codec reads the structs of an indefinite array") {
        check_reads<std::vector<position>, y_first>("9f820703820905ff", {position{.x = 3, .y = 7}, position{.x = 5, .y = 9}});
    }

    TEST_CASE("a decode(T &) codec reads the only field of a struct whose header is read") {
        check_reads<std::optional<holder>, y_first>("820703", holder{position{.x = 3, .y = 7}});
    }

    TEST_CASE("a variant with no tagged alternatives rejects the first byte without observing a tag") {
        const auto bytes = to_bytes("d86401");
        for (std::size_t count = 1; count <= bytes.size(); ++count) {
            CAPTURE(count);
            auto                    input = std::span{bytes}.first(count);
            std::variant<int, bool> value{42};

            const auto result = make_decoder<reject_tags>(input)(value);
            REQUIRE_FALSE(result);
            CHECK(result.error() == status_code::no_match_in_variant_on_buffer);

            auto decoder   = make_resumable_decoder<reject_tags>(input);
            auto operation = decoder(value);
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::no_match_in_variant_on_buffer);
            CHECK(std::get<int>(value) == 42);
        }
    }

    TEST_CASE("a decode(T &) codec reads a tagged alternative, with the tag in the first byte") {
        check_reads<std::variant<reading<10>, int>, offset_readings>("ca05", reading<10>{1005});
    }

    TEST_CASE("a decode(T &) codec reads a tagged alternative, with 1 more byte of tag") {
        check_reads<std::variant<reading<100>, int>, offset_readings>("d86405", reading<100>{1005});
    }

    TEST_CASE("a decode(T &) codec reads a tagged alternative, with 2 more bytes of tag") {
        check_reads<std::variant<reading<1000>, int>, offset_readings>("d903e805", reading<1000>{1005});
    }

    TEST_CASE("a decode(T &) codec reads a tagged alternative, with 4 more bytes of tag") {
        check_reads<std::variant<reading<100000>, int>, offset_readings>("da000186a005", reading<100000>{1005});
    }

    TEST_CASE("a decode(T &) codec reads a tagged alternative, with 8 more bytes of tag") {
        check_reads<std::variant<reading<4294967296>, int>, offset_readings>("db000000010000000005", reading<4294967296>{1005});
    }

    TEST_CASE("a decode(T &) codec reads a tagged alternative whose tag takes more bytes than it needs") {
        check_reads<std::variant<reading<100>, int>, offset_readings>("d9006405", reading<100>{1005});
    }

    TEST_CASE("the other alternative of that variant is read as before") {
        check_reads<std::variant<reading<100>, int>, offset_readings>("05", std::variant<reading<100>, int>{std::in_place_index<1>, 5});
    }

    TEST_CASE("optional tag fallback rewinds a bidirectional view with a legacy input category") {
        const auto bytes = to_bytes("d9000107");
        // Returning bytes by value removes legacy random access but retains
        // bidirectional traversal under the C++20 iterator concepts.
        auto view = bytes | std::views::transform([](std::byte b) { return b; });
        static_assert(std::ranges::bidirectional_range<const decltype(view)>);

        std::variant<std::optional<tagged_marker>, reading<1>> choice;
        auto                                                   decoder = make_decoder<count_tags, markers>(view);
        REQUIRE(decoder(choice));
        REQUIRE(choice.index() == 1);
        CHECK_EQ(std::get<1>(choice).value, 7);
        CHECK_EQ(decoder.seen, 1U);
        CHECK(decoder.tell() == std::ranges::end(std::as_const(view)));
    }

    TEST_CASE("a rejecting tag observer stops variant dispatch in codec order") {
        const auto                                             bytes = to_bytes("d9000107");
        std::variant<std::optional<tagged_marker>, reading<1>> choice;

        auto check = [&](auto decoder, unsigned expected) {
            const auto result = decoder(choice);
            REQUIRE_FALSE(result);
            CHECK_EQ(result.error(), status_code::unsupported_operation);
            CHECK_EQ(decoder.seen, expected);
        };

        check(make_decoder<reject_tags, count_tags, markers>(bytes), 0);
        check(make_decoder<count_tags, reject_tags, markers>(bytes), 1);
    }

    TEST_CASE("a tagged alternative that fails partway leaves the next one the same bytes") {
        // reading<1> is read by the decoder, tagged_marker (tag 100) by its codec
        using either = std::variant<reading<1>, tagged_marker>;

        check_reads<either, markers>("c105", either{reading<1>{5}});
        check_reads<either, markers>("d86407", either{tagged_marker{}});

        // 1(100(7)). reading<1> takes the 1 and gives up at the 100 inside.
        // tagged_marker has to start at the 1 as well, not at that 100
        check_rejects<either, markers>("c1d86407", status_code::no_match_in_variant_on_buffer);

        // 216("\aabc"), a tag with 1 more byte. Two bytes back from where
        // reading<216> gave up there is d8 64 07, which is 100(7) again
        check_rejects<std::variant<reading<216>, tagged_marker>, markers>("d8d86407616263", status_code::no_match_in_variant_on_buffer);
    }

    TEST_CASE("an optional tagged alternative shares the tag with the other alternatives") {
        using second = std::variant<reading<1>, std::optional<tagged_text>>;
        using first  = std::variant<std::optional<reading<1>>, reading<100>>;
        using nested = std::variant<reading<1>, std::optional<std::variant<reading<1000>, bool>>>;

        // Both the tag argument and the text header are 0x64. Losing the
        // header makes the first 'c' look like a three-byte text header.
        check_reads<second>("d8646463636174", second{tagged_text{"ccat"}});
        check_reads<second>("d900646141", second{tagged_text{"A"}});
        check_reads<first>("d86407", first{reading<100>{7}});
        check_reads<nested>("d903e805", nested{reading<1000>{5}});
    }

    TEST_CASE("a tag observer hears the argument only once when an optional alternative declines it") {
        const auto                                            bytes = to_bytes("d86407");
        std::variant<std::optional<reading<1>>, reading<100>> decoded;
        auto                                                  decoder = make_decoder<count_tags>(bytes);
        REQUIRE(decoder(decoded));
        REQUIRE(decoded.index() == 1);
        CHECK(std::get<1>(decoded).value == 7);
        CHECK(decoder.seen == 1);
    }

    TEST_CASE("a first-byte codec inside an optional alternative reports a repeated tag only once") {
        const auto                                             bytes = to_bytes("d9006407");
        std::variant<reading<1>, std::optional<tagged_marker>> decoded;
        auto                                                   decoder = make_decoder<count_tags, markers>(bytes);
        REQUIRE(decoder(decoded));
        REQUIRE(decoded.index() == 1);
        CHECK(std::get<1>(decoded).has_value());
        CHECK(decoder.seen == 1);
    }

    TEST_CASE("an optional first-byte codec can decline a tag without repeating its observation") {
        using choice = std::variant<std::optional<tagged_marker>, reading<1>>;
        for (std::string_view hex : {"c107", "d9000107"}) {
            CAPTURE(hex);
            const auto bytes   = to_bytes(hex);
            auto       decoder = make_decoder<count_tags, markers>(bytes);
            choice     decoded;

            const auto result = decoder(decoded);
            CHECK_MESSAGE(result, status_message(result ? status_code::success : result.error()));
            CHECK(decoded == choice{reading<1>{7}});
            CHECK(decoder.seen == 1);
            CHECK(decoder.tell() == bytes.end());
        }
    }

    TEST_CASE("a tagged alternative that fails partway leaves a codec inside an optional the same bytes") {
        // The codec is one step further in here: the optional hands on the
        // header it was given, and tagged_marker's codec steps back from there
        using either = std::variant<reading<1>, std::optional<tagged_marker>>;

        check_reads<either, markers>("c105", either{reading<1>{5}});
        check_reads<either, markers>("f6", either{std::optional<tagged_marker>{}});
        check_reads<either, markers>("d86407", either{tagged_marker{}});
        check_reads<either, markers>("d9006407", either{tagged_marker{}});

        // 1(100(7)) again. The optional's tagged_marker has to start at the 1
        check_rejects<either, markers>("c1d86407", status_code::no_match_in_variant_on_buffer);
    }

    TEST_CASE("a variant inside a variant leaves the outer alternatives the same bytes") {
        using inner = std::variant<reading<1>, reading<2>>;
        using outer = std::variant<inner, tagged_marker>;

        check_reads<outer, markers>("c205", outer{inner{reading<2>{5}}});
        check_reads<outer, markers>("d86407", outer{tagged_marker{}});

        // The inner variant reads the tag number, the outer one must not count it twice
        check_rejects<outer, markers>("c1d86407", status_code::no_match_in_variant_on_buffer);
        check_rejects<std::variant<std::variant<reading<216>, reading<2>>, tagged_marker>, markers>(
            "d8d86407616263", status_code::no_match_in_variant_on_buffer);
    }

    TEST_CASE("a decode(T &) codec that asks for its own type at the same byte ends with an error") {
        // Text never comes back to the codec
        check_reads<std::uint16_t, self_asking_port>("6438303830", std::uint16_t{8080});

        // 8080 as a number does. The variant in the codec steps back for the
        // number and calls the codec, which reads that variant again
        check_rejects<std::uint16_t, self_asking_port>("191f90", status_code::error);
        check_rejects<std::vector<std::uint16_t>, self_asking_port>("81191f90", status_code::error);

        // Around two codecs it is the same
        check_rejects<float, each_others>("fa3fc00000", status_code::error);
    }

    TEST_CASE("a decode(T &) codec reads its own type through the header form") {
        check_reads<std::uint16_t, port_or_text>("6438303830", std::uint16_t{8080});
        check_reads<std::uint16_t, port_or_text>("191f90", std::uint16_t{8080});
        check_reads<std::optional<std::uint16_t>, port_or_text>("191f90", std::uint16_t{8080});
        check_reads<std::variant<std::uint16_t, bool>, port_or_text>("191f90", std::uint16_t{8080});
    }

    TEST_CASE("a decode(T &) codec reads what a unique pointer points at") {
        using codec::unique_ptr;

        check_reads_as<std::unique_ptr<std::uint32_t>, unique_ptr, offset_numbers>("07", points_at<std::unique_ptr<std::uint32_t>>(1007));
        check_reads_as<std::unique_ptr<position>, unique_ptr, y_first>("820703", points_at<std::unique_ptr<position>>({.x = 3, .y = 7}));

        // The pointer hands the header on to the only field of the struct
        check_reads_as<std::unique_ptr<holder>, unique_ptr, y_first>("820703",
                                                                     points_at<std::unique_ptr<holder>>({position{.x = 3, .y = 7}}));
    }

    TEST_CASE("a decode(T &) codec reads the tagged struct a unique pointer points at") {
        using codec::unique_ptr;
        using pointer = std::unique_ptr<reading<100>>;

        check_reads_as<pointer, unique_ptr, offset_readings>("d86405", points_at<pointer>({1005}));
        check_reads_as<pointer, unique_ptr, offset_readings>("d9006405", points_at<pointer>({1005}));
    }

    TEST_CASE("a decode(T &) codec reads the unique pointers of an indefinite array") {
        using pointers = std::vector<std::unique_ptr<position>>;

        check_reads_as<pointers, codec::unique_ptr, y_first>("9f820703820905ff", [](const pointers &values) {
            REQUIRE(values.size() == 2);
            REQUIRE(values[0]);
            REQUIRE(values[1]);
            CHECK(*values[0] == position{3, 7});
            CHECK(*values[1] == position{5, 9});
        });
    }

    TEST_CASE("a decode(T &) codec reads what a shared pointer points at") {
        using codec::shared_ptr;

        // Tag 28 goes around what the pointer shares. No resumable side for this codec
        check_one_shot_reads<std::shared_ptr<position>, shared_ptr, y_first>("d81c820703",
                                                                             points_at<std::shared_ptr<position>>({.x = 3, .y = 7}));
        check_one_shot_reads<std::shared_ptr<reading<100>>, shared_ptr, offset_readings>("d81cd86405",
                                                                                         points_at<std::shared_ptr<reading<100>>>({1005}));
    }

    TEST_CASE("a first-byte variant codec observes its tag once for shared references") {
        // The prefix owns reference 0, then the two shared integers own 1 and 2.
        for (const auto prefix : {"d81c07", "d9001c07", "da0000001c07", "db000000000000001c07"}) {
            CAPTURE(std::string_view{prefix});
            const auto                  bytes = to_bytes(std::string(prefix) + "d81c09d81c0ad81d02182a");
            const std::deque<std::byte> segments(bytes.begin(), bytes.end());

            const auto check = [](const auto &input) {
                std::variant<reading<28>, int> first;
                std::shared_ptr<int>           a, b, alias;
                int                            trailer{};
                auto                           decoder = make_decoder<codec::shared_ptr, offset_readings>(input);
                REQUIRE(decoder(first, a, b, alias, trailer));
                REQUIRE(std::holds_alternative<reading<28>>(first));
                CHECK(std::get<reading<28>>(first).value == 1007);
                REQUIRE(a);
                REQUIRE(b);
                REQUIRE(alias);
                CHECK(*a == 9);
                CHECK(*b == 10);
                CHECK(alias == b);
                CHECK(alias != a);
                CHECK(trailer == TRAILER);
            };
            check(bytes);
            check(segments);
        }
    }

#if defined(__cpp_lib_indirect) && __cpp_lib_indirect >= 202502L
    TEST_CASE("a decode(T &) codec reads what a std::indirect holds") {
        using held = std::indirect<position>;

        check_one_shot_reads<held, codec::std_indirect, y_first>("820703", [](const held &value) { CHECK(*value == position{3, 7}); });
    }

    TEST_CASE("std indirect accepts a complete item supplied only by a first-byte codec") {
        using held = std::indirect<marker>;
        check_one_shot_reads<held, codec::std_indirect, markers>("07",
                                                                 [](const held &value) { CHECK_FALSE(value.valueless_after_move()); });
    }
#endif

    TEST_CASE("a variant prefers the tag overload even when another codec can read the first byte") {
        using choice = std::variant<reading<100>, int>;

        check_reads<reading<100>, offset_readings, marked_readings>("d86407", reading<100>{1007});
        check_reads<reading<100>, marked_readings, offset_readings>("d86407", reading<100>{1007});

        check_reads<choice, offset_readings, marked_readings>("d86407", reading<100>{2007});
        check_reads<choice, marked_readings, offset_readings>("d86407", reading<100>{2007});
    }

    TEST_CASE("a codec with both forms gets the one for where the decoder stands") {
        // From the first byte
        check_reads<std::uint32_t, marked_numbers>("07", std::uint32_t{1007});

        // With the header read
        check_reads<std::optional<std::uint32_t>, marked_numbers>("07", std::uint32_t{2007});
        check_reads<std::vector<std::uint32_t>, marked_numbers>("9f0708ff", {2007U, 2008U});
        check_reads<std::variant<std::uint32_t, std::string>, marked_numbers>("07", std::uint32_t{2007});
    }
}
