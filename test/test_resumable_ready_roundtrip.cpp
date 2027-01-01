#include <cbor_tags/cbor_resumable.h>
#include <doctest/doctest.h>
#include <iterator>
#include <list>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace cbor::tags;

namespace {

using input_chunks  = std::list<std::span<const std::byte>>;
using output_chunks = std::list<std::span<std::byte>>;

struct ready_record {
    std::string text;
    float       value{};
    bool        operator==(const ready_record &) const = default;
};

struct tagged_ready_record {
    static constexpr std::uint64_t cbor_tag = 1000;
    std::string                    text;
    bool                           operator==(const tagged_ready_record &) const = default;
};

using ready_variant = std::variant<int, std::string, tagged_ready_record>;

enum class flag : bool { off, on };

struct observed_byte_iterator {
    using value_type       = std::byte;
    using difference_type  = std::ptrdiff_t;
    using iterator_concept = std::input_iterator_tag;
    std::list<std::byte>::const_iterator current;
    std::size_t                         *reads{};

    std::byte operator*() const {
        ++*reads;
        return *current;
    }
    observed_byte_iterator &operator++() {
        ++current;
        return *this;
    }
    void operator++(int) { ++*this; }
    bool operator==(const observed_byte_iterator &) const = default;
};

template <typename T> void check_ready_and_missing(const T &expected) {
    std::vector<std::byte> wire;
    REQUIRE(make_encoder(wire)(expected));
    for (std::size_t cut = 0; cut <= wire.size(); ++cut) {
        CAPTURE(cut);
        const std::span<const std::byte> input{wire};
        input_chunks                     storage{input.first(cut)};
        auto                             source = make_input_source(storage);
        T                                actual;
        auto                             decoder = make_resumable_decoder(source)(actual);
        CHECK(decoder.done() == (cut == wire.size()));
        if (!decoder.done()) {
            storage.emplace_back(input.subspan(cut));
            decoder.resume();
        }
        REQUIRE(decoder.done());
        REQUIRE(decoder.result());
        CHECK(actual == expected);
        CHECK(*decoder.result() == wire.size());

        std::vector<std::byte> output(wire.size());
        output_chunks          chunks{std::span{output}.first(cut)};
        auto                   sink = make_output_buffer(chunks);
        // The temporary belongs to arguments(Tuple values), including any
        // nested temporary tuples forwarded through metadata-only entrypoints.
        auto encoder = make_resumable_encoder(sink)(T{expected});
        CHECK(encoder.done() == (cut == wire.size()));
        if (!encoder.done()) {
            chunks.emplace_back(std::span{output}.subspan(cut));
            encoder.resume();
        }
        REQUIRE(encoder.done());
        REQUIRE(encoder.result());
        T independently_decoded;
        REQUIRE(make_decoder(output)(independently_decoded));
        CHECK(independently_decoded == expected);
    }
}

} // namespace

TEST_SUITE("roundtrip/resumable") {

    TEST_CASE("ready metadata forwarding keeps temporary tuples and aggregates alive while suspended") {
        check_ready_and_missing(ready_record{.text = "owned aggregate text", .value = 0.125F});
        check_ready_and_missing(std::tuple{std::string{"owned tuple text"}, 0.125F});
        check_ready_and_missing(std::optional<ready_record>{ready_record{.text = "optional group", .value = 32.5F}});
        check_ready_and_missing(std::optional<ready_record>{});
    }

    TEST_CASE("boolean enum alternatives survive every split in either variant order") {
        static_assert(!IsUnsignedOrEnum<flag>);
        static_assert(!valid_concept_mapping_v<std::variant<bool, std::optional<flag>>>);

        for (const auto value : {flag::off, flag::on}) {
            check_ready_and_missing(std::variant<flag, std::string>{value});
            check_ready_and_missing(std::variant<unsigned, flag>{value});

            // A specific boolean alternative takes precedence over a simple catch-all.
            check_ready_and_missing(std::variant<simple, std::optional<flag>>{value});
            using nested = std::variant<flag, unsigned>;
            check_ready_and_missing(std::variant<simple, nested>{nested{value}});
        }

        check_ready_and_missing(std::variant<unsigned, flag>{1U});
        check_ready_and_missing(std::variant<simple, std::optional<flag>>{std::nullopt});
    }

    TEST_CASE("variant lookahead and alternative selection retain their selected local across splits") {
        const ready_variant    expected{tagged_ready_record{"selected alternative remains alive"}};
        std::vector<std::byte> wire;
        REQUIRE(make_encoder(wire)(expected));
        for (std::size_t cut = 0; cut <= wire.size(); ++cut) {
            CAPTURE(cut);
            input_chunks  storage{std::span<const std::byte>{wire}.first(cut)};
            auto          source = make_input_source(storage);
            ready_variant actual{17};
            auto          operation = make_resumable_decoder(source)(actual);
            if (!operation.done()) {
                REQUIRE(std::holds_alternative<int>(actual));
                CHECK(std::get<int>(actual) == 17);
                storage.emplace_back(std::span<const std::byte>{wire}.subspan(cut));
                operation.resume();
            }
            REQUIRE(operation.done());
            REQUIRE(operation.result());
            CHECK(actual == expected);
            CHECK(*operation.result() == wire.size());
        }
    }

    TEST_CASE("ready payload entrypoints return an inline result for contiguous and noncontiguous ranges") {
        const std::vector<std::byte> bytes(32, std::byte{0x5a});
        const auto                   check = [&](auto &value) {
            std::vector<std::byte>                                            output(bytes.size());
            output_chunks                                                     storage{std::span{output}};
            auto                                                              sink = make_output_buffer(storage);
            detail::resume_control                                            control;
            detail::resumable_encode_context<decltype(sink), default_options> context{sink, control};
            auto result = detail::resumable_context_access::payload(context, value);
            REQUIRE(result.done());
            CHECK_FALSE(detail::resumable_access::handle(result));
            CHECK(result.result() == status_code::success);
            CHECK(detail::resumable_context_access::offset(context) == bytes.size());
            CHECK(output == bytes);
        };
        check(bytes);
        const std::list<std::byte> noncontiguous(bytes.begin(), bytes.end());
        check(noncontiguous);
    }

    TEST_CASE("payload continuations observe each single pass byte once across empty output windows") {
        const std::list<std::byte> bytes{std::byte{0x13}, std::byte{0x29}, std::byte{0x57}};
        std::size_t                reads{};
        auto                       range = std::ranges::subrange{observed_byte_iterator{.current = bytes.begin(), .reads = &reads},
                                                                 observed_byte_iterator{.current = bytes.end(), .reads = &reads}};
        static_assert(std::ranges::input_range<decltype(range)>);
        static_assert(!std::ranges::forward_range<decltype(range)>);
        std::vector<std::byte>                                            output(bytes.size());
        output_chunks                                                     storage;
        auto                                                              sink = make_output_buffer(storage);
        detail::resume_control                                            control;
        detail::resumable_encode_context<decltype(sink), default_options> context{sink, control};
        auto result = detail::resumable_context_access::payload(context, range);
        REQUIRE_FALSE(result.done());
        detail::resumable_access::handle(result).resume();
        REQUIRE(control.leaf);
        std::exchange(control.leaf, {}).resume();
        CHECK(reads == 1U);
        for (auto &byte : output) {
            storage.emplace_back(&byte, 1);
            sink.refresh();
            REQUIRE(control.leaf);
            std::exchange(control.leaf, {}).resume();
        }
        REQUIRE(result.done());
        CHECK(result.result() == status_code::success);
        CHECK(reads == bytes.size());
        CHECK(std::ranges::equal(output, bytes));
    }

    TEST_CASE("optional and variant availability wait and cancel without changing their values") {
        input_chunks                storage;
        auto                        source = make_input_source(storage);
        std::optional<ready_record> optional{ready_record{.text = "retained", .value = 1.25F}};
        {
            auto operation = make_resumable_decoder(source)(optional);
            REQUIRE_FALSE(operation.done());
            CHECK(optional == std::optional<ready_record>{ready_record{"retained", 1.25F}});
            operation.cancel();
            REQUIRE(operation.done());
            REQUIRE_FALSE(operation.result());
            CHECK(operation.result().error() == status_code::cancelled);
            CHECK(optional == std::optional<ready_record>{ready_record{"retained", 1.25F}});
        }
        ready_variant variant{17};
        auto          operation = make_resumable_decoder(source)(variant);
        REQUIRE_FALSE(operation.done());
        CHECK(variant == ready_variant{17});
        operation.cancel();
        REQUIRE(operation.done());
        REQUIRE_FALSE(operation.result());
        CHECK(operation.result().error() == status_code::cancelled);
        CHECK(variant == ready_variant{17});
    }
}
