#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_concepts_checking.h"
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/cbor_operators.h"
#include "cbor_tags/codec/custom_1.h"
#include "cbor_tags/codec/shared_ptr.h"
#include "cbor_tags/codec/unique_ptr.h"
#include "cbor_tags/detail/cbor_optional_variant_traits.h"
#include "cbor_tags/extensions/cbor_visualization.h"
#include "require_optional.h"
#include "test_util.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <doctest/doctest.h>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace tags = cbor::tags;

namespace variant_traits_test {

template <typename... Ts> struct structural_variant {
    std::variant<Ts...> storage;

    [[nodiscard]] constexpr std::size_t index() const noexcept { return storage.index(); }

    template <std::size_t I, typename... Args> constexpr decltype(auto) emplace(Args &&...args) {
        return storage.template emplace<I>(std::forward<Args>(args)...);
    }
};

template <std::size_t I, typename... Ts> constexpr decltype(auto) get(structural_variant<Ts...> &value) noexcept {
    return std::get<I>(value.storage);
}

template <std::size_t I, typename... Ts> constexpr decltype(auto) get(const structural_variant<Ts...> &value) noexcept {
    return std::get<I>(value.storage);
}

template <typename Visitor, typename... Variants> constexpr decltype(auto) visit(Visitor &&visitor, Variants &&...variants) {
    return std::visit(std::forward<Visitor>(visitor), std::forward<Variants>(variants).storage...);
}

template <typename... Ts> struct legacy_structural_variant {
    std::variant<Ts...> storage;

    [[nodiscard]] constexpr int which() const noexcept { return static_cast<int>(storage.index()); }

    template <typename U> constexpr legacy_structural_variant &operator=(U &&value) {
        storage = std::forward<U>(value);
        return *this;
    }
};

template <typename T, typename... Ts> constexpr decltype(auto) get(legacy_structural_variant<Ts...> &value) noexcept {
    return std::get<T>(value.storage);
}

template <typename T, typename... Ts> constexpr decltype(auto) get(const legacy_structural_variant<Ts...> &value) noexcept {
    return std::get<T>(value.storage);
}

template <typename Visitor, typename... Variants> constexpr decltype(auto) apply_visitor(Visitor &&visitor, Variants &&...variants) {
    return std::visit(std::forward<Visitor>(visitor), std::forward<Variants>(variants).storage...);
}

template <typename... Ts> struct manual_variant {
    std::variant<Ts...> storage;

    [[nodiscard]] constexpr std::size_t selected() const noexcept { return storage.index(); }
};

struct incomplete_traits_variant {
    std::variant<std::uint64_t, std::string> storage;
};

} // namespace variant_traits_test

namespace cbor::tags {

template <typename... Ts> struct variant_traits<variant_traits_test::manual_variant<Ts...>> {
    using variant_type = variant_traits_test::manual_variant<Ts...>;

    static constexpr std::size_t size = sizeof...(Ts);

    template <std::size_t I> using alternative = std::tuple_element_t<I, std::tuple<Ts...>>;

    [[nodiscard]] static constexpr std::size_t index(const variant_type &value) noexcept { return value.selected(); }

    template <std::size_t I, typename VariantRef> static constexpr decltype(auto) get(VariantRef &&value) {
        return std::get<I>(std::forward<VariantRef>(value).storage);
    }

    template <typename Visitor, typename... VariantRefs> static constexpr decltype(auto) visit(Visitor &&visitor, VariantRefs &&...values) {
        return std::visit(std::forward<Visitor>(visitor), std::forward<VariantRefs>(values).storage...);
    }

    template <std::size_t I, typename U> static constexpr void assign(variant_type &value, U &&decoded_value) {
        value.storage.template emplace<I>(std::forward<U>(decoded_value));
    }
};

template <> struct variant_traits<variant_traits_test::incomplete_traits_variant> {
    static constexpr std::size_t size = 2U;
};

} // namespace cbor::tags

TEST_CASE("non-std variants require explicit variant_traits opt-in") {
    using structural_variant = variant_traits_test::structural_variant<std::uint64_t, std::string>;
    using legacy_variant     = variant_traits_test::legacy_structural_variant<std::uint64_t, std::string>;
    using manual_variant     = variant_traits_test::manual_variant<std::uint64_t, std::string>;
    using incomplete_variant = variant_traits_test::incomplete_traits_variant;

    static_assert(!tags::IsVariant<structural_variant>);
    static_assert(tags::IsAggregate<structural_variant>);
    static_assert(!tags::IsVariant<legacy_variant>);
    static_assert(!tags::IsCborMajor<legacy_variant>);
    static_assert(!tags::IsVariant<incomplete_variant>);
    static_assert(!tags::IsVariant<std::tuple<std::uint64_t, std::string>>);

    static_assert(tags::IsVariant<std::variant<std::uint64_t, std::string>>);
    static_assert(tags::IsVariant<tags::detail::catch_all_variant>);
    static_assert(tags::IsVariant<manual_variant>);
    static_assert(std::is_aggregate_v<manual_variant>);
    static_assert(tags::IsCborMajor<manual_variant>);
    static_assert(tags::valid_concept_mapping_v<manual_variant>);
    static_assert(!tags::IsAggregate<manual_variant>);

    CHECK(tags::detail::variant_size_v<manual_variant> == 2U);
}

TEST_CASE("optional and variant queries normalize types and follow declared alternatives") {
    constexpr auto matches_text = []<typename T>() { return std::same_as<T, std::string>; };
    using manual_variant        = variant_traits_test::manual_variant<int, bool, std::optional<std::string>>;
    using nested_variant        = std::optional<std::variant<int, std::optional<manual_variant>>>;
    using no_match              = std::optional<variant_traits_test::manual_variant<int, std::variant<bool, double>>>;

    CHECK(tags::detail::has_matching_alternative<const std::string &, matches_text>());
    CHECK(tags::detail::has_matching_alternative<volatile std::string &&, matches_text>());
    CHECK(tags::detail::has_matching_alternative<const manual_variant &, matches_text>());
    CHECK(tags::detail::has_matching_alternative<const nested_variant &, matches_text>());
    CHECK_FALSE(tags::detail::has_matching_alternative<no_match, matches_text>());
    CHECK_FALSE(tags::detail::has_matching_alternative<std::vector<std::string>, matches_text>());
    CHECK_FALSE(tags::detail::has_matching_alternative<std::map<int, std::string>, matches_text>());
    CHECK_FALSE(tags::detail::has_matching_alternative<std::variant<int, std::vector<std::string>>, matches_text>());
    CHECK_FALSE(tags::detail::has_matching_alternative<std::optional<std::map<int, std::string>>, matches_text>());
}

TEST_CASE("optional and variant queries match the current wrapper before recursing") {
    constexpr auto matches_wrapper = []<typename T>() {
        static_assert(!std::same_as<T, int>, "a matching wrapper must stop recursion into its payload");
        return tags::IsOptional<T> || tags::IsVariant<T>;
    };
    CHECK(tags::detail::has_matching_alternative<const std::optional<int> &, matches_wrapper>());
    CHECK(tags::detail::has_matching_alternative<const std::variant<int> &, matches_wrapper>());
    CHECK(tags::detail::has_matching_alternative<const variant_traits_test::manual_variant<int> &, matches_wrapper>());
}

TEST_CASE("custom variant traits roundtrip through normal CBOR") {
    using variant = variant_traits_test::manual_variant<std::uint64_t, std::string>;

    std::vector<std::byte> buffer;
    auto                   enc = tags::make_encoder(buffer);
    variant                input{std::variant<std::uint64_t, std::string>{std::string{"manual-variant"}}};
    REQUIRE(enc(input));

    auto    dec = tags::make_decoder(buffer);
    variant output;
    REQUIRE(dec(output));

    REQUIRE(tags::detail::variant_index(output) == 1U);
    CHECK(std::get<1>(output.storage) == "manual-variant");
}

TEST_CASE("custom variant traits decode nested alternatives recursively") {
    using nested_variant = variant_traits_test::manual_variant<std::uint64_t, std::string>;
    using outer_variant  = variant_traits_test::manual_variant<nested_variant, bool>;

    std::vector<std::byte> buffer;
    auto                   enc = tags::make_encoder(buffer);
    REQUIRE(enc(std::string{"nested"}));

    auto          dec = tags::make_decoder(buffer);
    outer_variant output;
    REQUIRE(dec(output));

    REQUIRE(tags::detail::variant_index(output) == 0U);
    const auto &nested = std::get<0>(output.storage);
    REQUIRE(tags::detail::variant_index(nested) == 1U);
    CHECK(std::get<1>(nested.storage) == "nested");
}

TEST_CASE("custom variant traits decode an optional tagged alternative after a different tag") {
    using first   = std::tuple<tags::static_tag<1>, int>;
    using second  = std::tuple<tags::static_tag<100>, std::string>;
    using variant = variant_traits_test::manual_variant<first, std::optional<second>>;

    variant sent;
    sent.storage.emplace<1>(second{tags::static_tag<100>{}, "ccat"});
    std::vector<std::byte> bytes;
    REQUIRE(tags::make_encoder(bytes)(sent));

    variant received;
    REQUIRE(tags::make_decoder(bytes)(received));
    REQUIRE(received.selected() == 1);
    const auto &tagged = require_optional(std::get<1>(received.storage));
    CHECK(std::get<1>(tagged) == "ccat");
}

TEST_CASE("variant decoding preserves hard alternative failures") {
    const std::vector<std::byte> wrong_sized_bstr{std::byte{0x41}, std::byte{0xaa}};

    SUBCASE("std variant") {
        std::variant<std::uint64_t, std::array<std::byte, 2>> output{std::uint64_t{7}};
        auto                                                  dec    = tags::make_decoder(wrong_sized_bstr);
        const auto                                            result = dec(output);

        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), tags::status_code::unexpected_group_size);
        REQUIRE(output.index() == 0U);
        CHECK_EQ(std::get<0>(output), 7U);
    }

    SUBCASE("trait-backed variant") {
        using variant = variant_traits_test::manual_variant<std::uint64_t, std::array<std::byte, 2>>;

        variant    output{std::variant<std::uint64_t, std::array<std::byte, 2>>{std::uint64_t{7}}};
        auto       dec    = tags::make_decoder(wrong_sized_bstr);
        const auto result = dec(output);

        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), tags::status_code::unexpected_group_size);
        REQUIRE(tags::detail::variant_index(output) == 0U);
        CHECK_EQ(std::get<0>(output.storage), 7U);
    }
}

TEST_CASE("custom variant traits support comparison") {
    using variant = variant_traits_test::manual_variant<std::uint64_t, std::string, std::nullptr_t>;

    const variant number{std::variant<std::uint64_t, std::string, std::nullptr_t>{std::uint64_t{7}}};
    const variant text{std::variant<std::uint64_t, std::string, std::nullptr_t>{std::string{"aa"}}};
    const variant later_text{std::variant<std::uint64_t, std::string, std::nullptr_t>{std::string{"zz"}}};

    CHECK(tags::variant_comparator<>{}(number, text));
    CHECK(tags::variant_comparator<>{}(text, later_text));
}

TEST_CASE("custom variant traits render CDDL") {
    using variant = variant_traits_test::manual_variant<std::uint64_t, std::string>;

    std::string schema;
    tags::cddl::schema_to<variant>(schema, {.row_options = {.format_by_rows = false}});
    CHECK_EQ(schema, "root = uint / tstr");
}

TEST_CASE("custom codec variant serialization uses custom variant traits") {
    namespace compact = cbor::tags::custom_1;

    using variant = variant_traits_test::manual_variant<std::uint8_t, std::string>;

    std::vector<std::byte> compact_buffer;
    auto                   enc = tags::make_encoder<tags::codec::custom_1>(compact_buffer);
    variant                input{std::variant<std::uint8_t, std::string>{std::string{"hi"}}};
    REQUIRE(enc(compact::as_ref(tags::static_tag<77>{}, input)));

    auto    dec = tags::make_decoder<tags::codec::custom_1>(compact_buffer);
    variant output;
    REQUIRE(dec(compact::as_ref(tags::static_tag<77>{}, output)));

    REQUIRE(tags::detail::variant_index(output) == 1U);
    CHECK(std::get<1>(output.storage) == "hi");
}

TEST_CASE("custom variant traits work with unique pointer codec") {
    namespace smart = tags::smart_ptr;

    using variant = variant_traits_test::manual_variant<std::unique_ptr<std::uint64_t>, std::string>;

    {
        variant input{std::variant<std::unique_ptr<std::uint64_t>, std::string>{std::make_unique<std::uint64_t>(42U)}};

        std::vector<std::byte> buffer;
        auto                   enc = tags::make_encoder<tags::codec::unique_ptr>(buffer);
        REQUIRE(enc(input));
        CHECK_EQ(to_hex(buffer), "182a");

        variant output{std::variant<std::unique_ptr<std::uint64_t>, std::string>{std::string{"before"}}};
        auto    dec = tags::make_decoder<tags::codec::unique_ptr>(buffer);
        REQUIRE(dec(output));

        REQUIRE(tags::detail::variant_index(output) == 0U);
        const auto &ptr = std::get<0>(output.storage);
        REQUIRE(static_cast<bool>(ptr));
        CHECK_EQ(*ptr, 42U);
    }

    {
        variant input{std::variant<std::unique_ptr<std::uint64_t>, std::string>{std::unique_ptr<std::uint64_t>{}}};

        std::vector<std::byte> buffer;
        auto                   enc = tags::make_encoder<tags::codec::unique_ptr>(buffer);
        REQUIRE(enc(input));
        CHECK_EQ(to_hex(buffer), "f6");

        variant output{std::variant<std::unique_ptr<std::uint64_t>, std::string>{std::string{"before"}}};
        auto    dec = tags::make_decoder<tags::codec::unique_ptr>(buffer);
        REQUIRE(dec(output));

        REQUIRE(tags::detail::variant_index(output) == 0U);
        CHECK_FALSE(static_cast<bool>(std::get<0>(output.storage)));
    }

    {
        variant input{std::variant<std::unique_ptr<std::uint64_t>, std::string>{std::string{"ok"}}};

        std::vector<std::byte> buffer;
        auto                   enc = tags::make_encoder<tags::codec::unique_ptr>(buffer);
        REQUIRE(enc(input));
        CHECK_EQ(to_hex(buffer), "626f6b");

        variant output{std::variant<std::unique_ptr<std::uint64_t>, std::string>{std::unique_ptr<std::uint64_t>{}}};
        auto    dec = tags::make_decoder<tags::codec::unique_ptr>(buffer);
        REQUIRE(dec(output));

        REQUIRE(tags::detail::variant_index(output) == 1U);
        CHECK_EQ(std::get<1>(output.storage), "ok");
    }

    {
        using fixed_bstr_variant = variant_traits_test::manual_variant<std::unique_ptr<std::uint64_t>, std::array<std::byte, 2>>;

        const std::vector<std::byte> wrong_sized_bstr{std::byte{0x41}, std::byte{0xaa}};
        fixed_bstr_variant           output{
            std::variant<std::unique_ptr<std::uint64_t>, std::array<std::byte, 2>>{std::make_unique<std::uint64_t>(9U)}};
        auto dec    = tags::make_decoder<tags::codec::unique_ptr>(wrong_sized_bstr);
        auto result = dec(output);

        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), tags::status_code::unexpected_group_size);
        CHECK(tags::detail::variant_index(output) == 1U);
    }
}
