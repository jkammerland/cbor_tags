#include "cbor_tags/cbor.h"
#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_concepts_checking.h"
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_detail.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/cbor_integer.h"
#include "cbor_tags/cbor_reflection.h"
#include "cbor_tags/cbor_reflection_impl.h"
#include "cbor_tags/cbor_simple.h"
#include "cbor_tags/cbor_tags_config.h"
#include "cbor_tags/float16_ieee754.h"
#include "character_traits.h"
#include "test_util.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <doctest/doctest.h>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <forward_list>
#include <iterator>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <nameof.hpp>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/types.h>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>
using namespace cbor::tags;

template <typename R>
concept CanInstantiateTextView = requires { typename tstr_view<R>; };

template <typename R>
concept CanInstantiateBinaryView = requires { typename bstr_view<R>; };

TEST_CASE("CMake std reflection option enables native reflection") {
#if CBOR_TAGS_USE_STD_REFLECTION == 1
    static_assert(CBOR_TAGS_HAS_STD_REFLECTION == 1);
    static_assert(CBOR_TAGS_HAS_NAMED_REFLECTION == 1);
#endif
    CHECK(true);
}

TEST_CASE("CMake Boost.PFR names option enables named reflection") {
#if CBOR_TAGS_USE_BOOST_PFR_NAMES == 1
    static_assert(CBOR_TAGS_HAS_BOOST_PFR_NAMES == 1);
    static_assert(CBOR_TAGS_HAS_NAMED_REFLECTION == 1);
#endif
    CHECK(true);
}

TEST_CASE("to_tuple owns value members of rvalue aggregates") {
    struct MoveOnlyAggregate {
        std::unique_ptr<int> value;
    };

    auto tuple = to_tuple(MoveOnlyAggregate{.value = std::make_unique<int>(42)});
    static_assert(!std::is_reference_v<std::tuple_element_t<0, decltype(tuple)>>);
    static_assert(noexcept(to_tuple(std::declval<MoveOnlyAggregate &&>())));
    REQUIRE(std::get<0>(tuple) != nullptr);
    CHECK_EQ(*std::get<0>(tuple), 42);

    struct CopyableAggregate {
        std::string value;
    };

    // A const rvalue requests an owning tuple but its string can only be copied.
    const CopyableAggregate source{.value = "copy"};
    auto                    copy = to_tuple(static_cast<const CopyableAggregate &&>(source));
    static_assert(std::same_as<decltype(copy), std::tuple<std::string>>);
    static_assert(!noexcept(to_tuple(std::declval<const CopyableAggregate &&>())));
    CHECK_EQ(std::get<0>(copy), source.value);
}

TEST_CASE("to_tuple borrows a field or moves it exactly once") {
    struct Field {
        int &moves;

        explicit Field(int &count) : moves(count) {}
        Field(const Field &) = delete;
        Field(Field &&other) noexcept : moves(other.moves) { ++moves; }
    };
    struct Record {
        Field field;
    };

    int    moves = 0;
    Record record{Field{moves}};

    auto borrowed = to_tuple(record);
    CHECK_EQ(&std::get<0>(borrowed), &record.field);
    CHECK_EQ(moves, 0);

    auto owned = to_tuple(std::move(record));
    static_assert(std::same_as<decltype(owned), std::tuple<Field>>);
    CHECK_EQ(&std::get<0>(owned).moves, &moves);
    CHECK_EQ(moves, 1);
}

TEST_CASE("to_tuple owns rvalue reference members of temporary aggregates") {
    struct Record {
        int &&value;
    };

    auto fields = to_tuple(Record{42});
    static_assert(std::same_as<decltype(fields), std::tuple<int>>);
    CHECK_EQ(std::get<0>(fields), 42);
}

TEST_CASE("to_tuple accepts addressable fields with a deleted address operator") {
    struct Field {
        int  value;
        void operator&() const = delete;
    };
    struct Record {
        Field field;
    };

    const Record record{{7}};
    const auto   fields = to_tuple(record);
    CHECK_EQ(std::addressof(std::get<0>(fields)), std::addressof(record.field));
}

TEST_CASE("to_tuple propagates exceptions from moving rvalue members") {
    struct ThrowingMove {
        ThrowingMove() = default;
        ThrowingMove(ThrowingMove &&) noexcept(false) { throw std::runtime_error("throwing move"); }
        ThrowingMove(const ThrowingMove &)                                = delete;
        auto operator=(ThrowingMove &&) noexcept(false) -> ThrowingMove & = default;
        auto operator=(const ThrowingMove &) -> ThrowingMove &            = delete;
    };
    struct ThrowingMoveAggregate {
        ThrowingMove value;
    };

    static_assert(noexcept(to_tuple(std::declval<ThrowingMoveAggregate &>())));
    static_assert(!noexcept(to_tuple(ThrowingMoveAggregate{})));
    CHECK_THROWS_AS(to_tuple(ThrowingMoveAggregate{}), std::runtime_error);
}

TEST_CASE("to_tuple borrows mutable and const lvalue members") {
    struct Record {
        int value;
    };

    Record record{1};
    auto   fields = to_tuple(record);
    static_assert(std::same_as<decltype(fields), std::tuple<int &>>);
    static_assert(noexcept(to_tuple(record)));
    std::get<0>(fields) = 2;
    CHECK_EQ(record.value, 2);

    auto read_only = to_tuple(std::as_const(record));
    static_assert(std::same_as<decltype(read_only), std::tuple<const int &>>);
    CHECK_EQ(&std::get<0>(read_only), &record.value);
}

TEST_CASE("Test IsUnsigned concept") {
    static_assert(IsUnsigned<std::uint8_t>);
    static_assert(IsUnsigned<std::uint16_t>);
    static_assert(!IsUnsigned<int>);
}

TEST_CASE("Test IsSigned concept") {
    static_assert(IsSigned<char> == std::is_signed_v<char>);
    static_assert(IsSigned<signed char>);
    static_assert(IsSigned<int>);
    static_assert(IsSigned<std::int8_t>);
    static_assert(IsSigned<std::int16_t>);
    static_assert(!IsSigned<std::uint8_t>);
}

TEST_CASE("Test IsTextString concept") {
    using non_common_char_range = std::ranges::istream_view<char>;

    static_assert(IsTextString<std::string>);
    static_assert(IsTextString<std::string_view>);
    static_assert(IsTextString<std::basic_string_view<char>>);
    static_assert(IsConstTextView<tstr_view<std::deque<uint8_t>>>);
    static_assert(IsTextString<tstr_view<std::deque<std::byte>>>);
    static_assert(std::ranges::input_range<non_common_char_range>);
    static_assert(!std::ranges::common_range<non_common_char_range>);
    static_assert(!CanInstantiateTextView<non_common_char_range>);
    static_assert(!IsTextString<test_util::basic_string_view<std::byte>>);
    static_assert(!IsTextString<std::vector<char>>);
    static_assert(!IsTextString<std::span<char>>);
    static_assert(!IsTextString<std::span<const std::byte>>);
}

TEST_CASE("Test IsBinaryString concept") {
    using non_common_char_range = std::ranges::istream_view<char>;

    static_assert(IsBinaryString<test_util::basic_string<std::byte>>);
    static_assert(IsBinaryString<test_util::basic_string_view<std::byte>>);
    static_assert(IsBinaryString<std::vector<std::byte>>);
    static_assert(IsBinaryString<std::array<std::byte, 5>>);
    static_assert(IsBinaryString<std::span<const std::byte>>);
    static_assert(IsBinaryString<std::span<std::byte>>);
    static_assert(IsConstBinaryView<bstr_view<std::list<char>>>);
    static_assert(IsBinaryString<bstr_view<std::vector<char>>>);
    static_assert(!CanInstantiateBinaryView<non_common_char_range>);
    static_assert(!IsBinaryString<std::vector<uint8_t>>);
    static_assert(!IsBinaryString<std::span<const uint8_t>>);
    static_assert(!IsBinaryString<test_util::basic_string_view<uint8_t>>);
    static_assert(!IsBinaryString<std::string>);
    static_assert(!IsBinaryString<std::string_view>);
    static_assert(!IsRangeOfCborValues<std::array<std::byte, 5>>);
    static_assert(!IsRangeOfCborValues<std::vector<std::byte>>);
}

TEST_CASE("Test IsMap concept with std::map") {
    using map_1 = std::map<int, int>;
    static_assert(IsMap<map_1>);
    static_assert(IsRangeOfCborValues<map_1>);
    static_assert(!IsFixedArray<map_1>);
    static_assert(!IsTuple<map_1>);
    static_assert(!IsArray<map_1>);
    static_assert(!IsOptional<map_1>);
}

TEST_CASE("Test IsMap concept with std::unordered_map") {
    using map_2 = std::unordered_map<int, int>;
    static_assert(IsMap<map_2>);
    static_assert(!IsFixedArray<map_2>);
    static_assert(!IsTuple<map_2>);
}

TEST_CASE("Test IsOptional concept") {
    using opt_1 = std::optional<int>;
    static_assert(IsOptional<opt_1>);
    static_assert(!IsFixedArray<opt_1>);
    static_assert(!IsMap<opt_1>);
    static_assert(!IsTuple<opt_1>);
    static_assert(!IsTextString<opt_1>);
    static_assert(!IsBinaryString<opt_1>);
}

enum class E { A, B, C, D };

struct TEST0 {
    static constexpr std::size_t cbor_tag = 0x01;
    E                            e;
    double                       d;
};

TEST_CASE_TEMPLATE("Test IsOptional concept with std::optional", T, std::optional<int>, std::optional<std::string>,
                   std::optional<std::byte>, std::optional<E>, std::optional<std::variant<E, std::string>>, std::optional<TEST0>) {
    static_assert(IsOptional<T>);
}

TEST_CASE("Test IsRangeOfCborValues concept") {
    using array_1 = std::array<int, 5>;
    static_assert(IsFixedArray<array_1>);
    static_assert(IsRangeOfCborValues<array_1>);
    static_assert(!IsMap<array_1>);
    static_assert(!IsTuple<array_1>);
    static_assert(!IsOptional<array_1>);

    using array_2 = std::vector<std::byte>;
    static_assert(!IsRangeOfCborValues<array_2>);
}

TEST_CASE_TEMPLATE("Test IsArray", T, std::vector<int>, std::deque<int>, std::list<int>, std::array<int, 5>) {
    static_assert(IsArray<T>);
    static_assert(IsRangeOfCborValues<T>);
    static_assert(!IsArray<std::array<std::byte, 5>>);
    static_assert(!IsMap<T>);
    static_assert(!IsAggregate<T>);
}

TEST_CASE("Test HasCborTag and IsTagged concepts") {
    struct CBOR1 {
        std::uint64_t cbor_tag = 1;
    };

    static_assert(HasInlineTag<CBOR1>);
    static_assert(IsTag<CBOR1>);
    static_assert(!IsTaggedTuple<CBOR1>);

    struct CBOR2 {
        std::uint64_t cbor_ = 2;
    };

    static_assert(!HasStaticTag<CBOR2>);
    static_assert(!IsTag<CBOR2>);
}

TEST_CASE("Test IsTuple concept") {
    using tuple_1 = std::tuple<int, std::optional<int>>;
    static_assert(IsTuple<tuple_1>);
    static_assert(!IsRangeOfCborValues<tuple_1>);
    static_assert(!IsFixedArray<tuple_1>);
    static_assert(!IsMap<tuple_1>);
    static_assert(!IsOptional<tuple_1>);
}

TEST_CASE_TEMPLATE("IsTag T", T, static_tag<1>, dynamic_tag<std::uint64_t>) { static_assert(IsTag<T>); }

TEST_CASE("Test IsTagged concept with tagged tuples") {
    auto tagged = std::make_tuple(static_tag<1>{}, 1);
    static_assert(IsTag<decltype(tagged)>);

    auto tagged_tuple = std::make_tuple(static_tag<1>{}, std::make_tuple(1, 2));
    static_assert(IsTag<decltype(tagged_tuple)>);

    auto tagged_tuple_2 = std::make_pair(static_tag<1>{}, std::make_tuple(1, 2));
    static_assert(IsTag<decltype(tagged_tuple_2)>);
    static_assert(!IsVariant<decltype(tagged_tuple_2)>);
    static_assert(!IsOptional<decltype(tagged_tuple_2)>);
    static_assert(!IsFixedArray<decltype(tagged_tuple_2)>);
    static_assert(!IsMap<decltype(tagged_tuple_2)>);

    auto tagged_tuple_3 = std::tuple(static_tag<1>{}, std::make_tuple(1, 2), std::make_tuple(3, 4));
    static_assert(IsTag<decltype(tagged_tuple_3)>);

    auto tagged_tuple_4 = std::tuple(1, static_tag<1>{});
    static_assert(!IsTag<decltype(tagged_tuple_4)>);
}

struct DefCbor {
    static constexpr std::uint64_t cbor_tag = 1;
};

// Specialize std::hash for DefCbor
namespace std {
template <> struct hash<DefCbor> {
    size_t operator()(const DefCbor &) const { return std::hash<std::uint64_t>{}(DefCbor::cbor_tag); }
};
} // namespace std

struct NotCbor {};

TEST_CASE_TEMPLATE("IsCborMajor Positive", T, std::uint8_t, int, double, std::string, std::vector<int>, std::map<int, int>,
                   tagged_object<static_tag<5>, int>, std::variant<int, double, DefCbor, tagged_object<static_tag<2>, NotCbor>>,
                   std::optional<int>, std::optional<std::string>, std::optional<std::byte>,
                   std::optional<std::variant<int, double, DefCbor, std::variant<std::string, std::vector<std::byte>>>>,
                   std::map<int, DefCbor>, std::unordered_map<DefCbor, int>, std::optional<TEST0>) {
    static_assert(IsCborMajor<T>);
}

TEST_CASE_TEMPLATE("IsCborMajor negative", T, NotCbor, std::variant<int, NotCbor>, std::optional<NotCbor>,
                   std::optional<std::variant<int, NotCbor>>, std::tuple<int, NotCbor>, std::pair<int, NotCbor>, std::vector<NotCbor>,
                   std::map<NotCbor, int>, std::unordered_map<int, NotCbor>, std::tuple<std::uint64_t, int>) {
    static_assert(!IsCborMajor<T>);
}

TEST_CASE_TEMPLATE("Test IsTextString concept with various string types", string_1, std::string, std::string_view) {
    static_assert(IsTextString<string_1>);
    static_assert(!IsRangeOfCborValues<string_1>);
    static_assert(!IsBinaryString<string_1>);
    static_assert(!IsFixedArray<string_1>);
    static_assert(!IsMap<string_1>);
    static_assert(!IsOptional<string_1>);
    static_assert(!IsTuple<string_1>);
}

TEST_CASE("Test IsTextString concept with string views") {
    using string_1 = std::string_view;
    static_assert(IsTextString<string_1>);

    using string_2 = std::basic_string_view<char>;
    static_assert(IsTextString<string_2>);

    using string_3 = test_util::basic_string_view<std::byte>;
    static_assert(!IsTextString<string_3>);

    using string_4 = std::vector<char>;
    static_assert(!IsTextString<string_4>);
}

TEST_CASE("Test IsBinaryString concept with various binary string types") {
    using bstring_1 = test_util::basic_string<std::byte>;
    using bstring_2 = std::vector<std::byte>;
    using bstring_3 = test_util::basic_string_view<std::byte>;
    using bstring_4 = std::array<std::byte, 5>;
    static_assert(IsBinaryString<bstring_1>);
    static_assert(IsBinaryString<bstring_2>);
    static_assert(IsBinaryString<bstring_3>);
    static_assert(IsBinaryString<bstring_4>);
    static_assert(!IsAggregate<bstring_4>);
    static_assert(!IsRangeOfCborValues<bstring_1>);
    static_assert(!IsTextString<bstring_1>);
    static_assert(!IsTextString<bstring_2>);
    static_assert(!IsTextString<bstring_3>);
    static_assert(!IsFixedArray<bstring_1>);
}

TEST_CASE("Test IsRangeOfCborValues and IsContiguous concepts with containers") {
    using container = std::vector<int>;
    static_assert(IsRangeOfCborValues<container>);
    static_assert(IsContiguous<container>);
}

TEST_CASE("Test IsRangeOfCborValues and IsContiguous concepts with non-contiguous containers") {
    using container = std::list<int>;
    static_assert(IsRangeOfCborValues<container>);
    static_assert(!IsContiguous<container>);
}

TEST_CASE("Test IsRangeOfCborValues and IsContiguous concepts with deque") {
    using container = std::deque<int>;
    static_assert(IsRangeOfCborValues<container>);
    static_assert(!IsContiguous<container>);
}

TEST_CASE("Test IsRangeOfCborValues and IsContiguous concepts with array") {
    using container = std::array<int, 5>;
    static_assert(IsRangeOfCborValues<container>);
    static_assert(IsContiguous<container>);
}

TEST_CASE_TEMPLATE("Test simple concepts positive", T, bool, std::nullptr_t, float, double, float16_t, simple) {
    static_assert(IsSimple<T>);
    static_assert(!IsAggregate<T>);
    static_assert(!IsOptional<T>);
    static_assert(!IsVariant<T>);
    static_assert(!IsFixedArray<T>);
    static_assert(!IsMap<T>);
    static_assert(!IsTuple<T>);
    static_assert(!IsTextString<T>);
    static_assert(!IsBinaryString<T>);
}

TEST_CASE_TEMPLATE("Test simple concepts negative", T, std::string, std::vector<int>, std::map<int, int>, std::tuple<int, int>, int,
                   uint8_t, std::uint64_t, char, std::nullopt_t, integer, negative) {
    static_assert(!IsSimple<T>);
}

TEST_CASE("Test non aggregates, to_tuple(Type) will not work for Type that does not meet IsAggregate<Type>") {
    {
        using var = std::variant<int, double>;
        using opt = std::optional<var>;
        static_assert(IsOptional<opt>);
        static_assert(!IsAggregate<opt>);
        static_assert(!IsVariant<opt>);
    }
    {
        static_assert(!IsAggregate<std::vector<int>>);
        static_assert(!IsAggregate<std::map<int, int>>);
        static_assert(!IsAggregate<std::tuple<int, int>>);
        static_assert(!IsAggregate<negative>);
        static_assert(!IsAggregate<integer>);
        static_assert(!IsAggregate<simple>);
    }

    {
        using opt = std::optional<std::string>;
        using var = std::variant<int, opt>;
        static_assert(IsVariant<var>);
        static_assert(!IsOptional<var>);
        static_assert(!IsAggregate<var>);
        static_assert(!IsAggregate<std::vector<var>>);
        static_assert(!IsTuple<var>);
    }
}

TEST_CASE_TEMPLATE("Test IsVariant", T, std::variant<int, double>, std::variant<int, std::optional<int>>) {
    static_assert(IsVariant<T>);
    static_assert(!IsOptional<T>);
}

TEST_CASE_TEMPLATE("Test IsVariant negative", T, std::tuple<int, double>, std::map<int, double>, std::optional<int>) {
    static_assert(!IsVariant<T>);
}

TEST_CASE_TEMPLATE("Test IsStrictVariant", T, std::variant<int, double>, std::variant<int, bool>, std::variant<std::int64_t, bool>,
                   std::variant<positive, negative>, std::variant<std::string, negative, positive>, std::variant<std::string, bool>,
                   std::variant<int64_t, bool>, std::variant<negative, bool>, std::variant<positive, bool>, std::variant<double, float>) {
    static_assert(IsStrictVariant<T>);
}

TEST_CASE_TEMPLATE("Test IsStrictVariant negative", T, std::variant<int, negative>, std::variant<int, positive>,
                   std::variant<std::string, int, negative>, std::variant<std::string, int, positive>) {
    static_assert(!IsStrictVariant<T>);
}

TEST_CASE_TEMPLATE("Not IsAggregate<T>", T, std::vector<int>, std::map<int, int>, std::tuple<int, int>, std::pair<static_tag<1>, int>,
                   std::optional<int>, float, double, std::string, std::string_view, std::byte, std::uint8_t, std::int8_t, std::uint64_t,
                   std::int64_t, std::nullptr_t) {
    static_assert(!IsAggregate<T>);
}

TEST_CASE("IsAggregate<T>") {
    struct A {};
    struct B {
        A a;
    };
    struct C {
        A a;
        B b;
    };
    struct D {
        A a;
        B b;
        C c;
    };
    struct E {
        A                            a;
        B                            b;
        C                            c;
        D                            d;
        std::variant<int, double, A> v;
    };

    static_assert(IsAggregate<A>);
    static_assert(IsAggregate<B>);
    static_assert(IsAggregate<C>);
    static_assert(IsAggregate<D>);
    static_assert(IsAggregate<E>);

    [[maybe_unused]] auto a = to_tuple(A{});
    [[maybe_unused]] auto b = to_tuple(B{});
    [[maybe_unused]] auto c = to_tuple(C{});
    [[maybe_unused]] auto d = to_tuple(D{});
    [[maybe_unused]] auto e = to_tuple(E{});
}

TEST_CASE_TEMPLATE("Is View positive", T, std::string_view, std::span<char>, tstr_view<std::deque<char>>, bstr_view<std::vector<std::byte>>,
                   std::span<double>) {
    CHECK(IsView<T>);
}

TEST_CASE_TEMPLATE("Is View negative", T, int, double, std::vector<char>, std::deque<std::byte>, std::string) { CHECK(!IsView<T>); }

struct TAGMAJORTYPE {
    static constexpr std::uint64_t cbor_tag = 123;
    int                            a;
};

struct NONMAJORTYPE {
    int a;
};

template <typename Byte, typename... Types> auto collect_concept_types() {
    auto log_type = []<typename Type>() {
        CBOR_TAGS_TEST_LOG("Types: {}, value: <{}>\n", nameof::nameof_type<Type>(), static_cast<int>(ConceptType<Byte, Type>::value));
    };
    (log_type.template operator()<Types>(), ...);
    return std::set<Byte>{ConceptType<Byte, Types>::value...};
}

TEST_CASE_TEMPLATE("Test which concept type major type", T, std::byte, char, uint8_t) {
    auto set = collect_concept_types<T, std::uint8_t, double, float, negative, std::int8_t, std::map<int, std::string>,
                                     std::array<uint8_t, 5>, std::string, std::vector<std::byte>, TAGMAJORTYPE, NONMAJORTYPE>();

    CBOR_TAGS_TEST_LOG("Set contains: [{}], size of set is <{}>\n", fmt::join(set, ", "), set.size());
    CHECK_EQ(set.size(), 9);
}

template <typename Byte, typename... T> bool wrapper(Byte b, const std::variant<T...> &) { return is_valid_major<Byte, T...>(b); }

TEST_CASE_TEMPLATE("Test variants in any concept for major type", T, std::byte, char, uint8_t) {
    using var1 = std::variant<double, int, std::vector<std::byte>>;
    using var2 = std::variant<std::uint64_t, negative, std::span<const std::byte>, std::string_view, std::optional<uint8_t>>;
    CHECK(wrapper(static_cast<T>(0), var1{})); // 0 is Unsigned, thus int will not match
    CHECK(wrapper(static_cast<T>(0), var2{}));

    CHECK(wrapper(static_cast<T>(1), var1{}));
    CHECK(wrapper(static_cast<T>(1), var2{}));

    CHECK(wrapper(static_cast<T>(2), var1{}));
    CHECK(wrapper(static_cast<T>(2), var2{}));

    // CHECK(!wrapper(static_cast<T>(3), var1{}));
}

TEST_CASE_TEMPLATE("CBOR input buffer concept", T, std::byte, std::uint8_t, char, signed char, unsigned char) {
    CBOR_TAGS_TEST_LOG("Testing concept with T: {}\n", nameof::nameof_type<T>());
    CHECK(CborInputBuffer<std::array<T, 5>>);
    CHECK(CborInputBuffer<std::vector<T>>);
    CHECK(CborInputBuffer<std::list<T>>);
    CHECK(CborInputBuffer<std::deque<T>>);
    CHECK(!CborInputBuffer<std::forward_list<T>>);
}

TEST_CASE("CBOR input buffer concept rejects non-byte storage") {
    static_assert(!CborInputBuffer<std::vector<int>>);
    static_assert(!CborInputBuffer<std::array<std::uint16_t, 5>>);
    static_assert(!CborInputBuffer<std::deque<float>>);
    static_assert(!CborInputBuffer<std::list<double>>);
    static_assert(!CborInputBuffer<std::vector<bool>>);
    static_assert(!CborInputBuffer<std::array<bool, 5>>);
}

namespace {

template <typename Buffer>
concept CanMakeEncoder = requires(Buffer &buffer) { make_encoder(buffer); };

template <typename Buffer>
concept CanMakeDecoder = requires(Buffer &buffer) { make_decoder(buffer); };

} // namespace

TEST_CASE("CBOR input and output buffer concepts are split") {
    using byte_vector       = std::vector<std::byte>;
    using byte_subrange     = std::ranges::subrange<byte_vector::const_iterator>;
    using mutable_subrange  = std::ranges::subrange<byte_vector::iterator>;
    using const_byte_span   = std::span<const std::byte>;
    using mutable_byte_span = std::span<std::byte>;

    static_assert(CborInputBuffer<byte_vector>);
    static_assert(CborInputBuffer<const_byte_span>);
    static_assert(CborInputBuffer<byte_subrange>);
    static_assert(CborInputBuffer<mutable_subrange>);

    using vector_encoder = decltype(make_encoder(std::declval<byte_vector &>()));
    static_assert(std::same_as<vector_encoder::iterator_type, byte_vector::const_iterator>);
    static_assert(std::same_as<vector_encoder::subrange, byte_subrange>);

    static_assert(CborOutputBuffer<byte_vector>);
    static_assert(CborOutputBuffer<std::vector<std::uint8_t>>);
    static_assert(CborOutputBuffer<std::array<std::byte, 8>>);
    static_assert(CborOutputBuffer<mutable_byte_span>);
    static_assert(!CborOutputBuffer<const byte_vector>);
    static_assert(!CborOutputBuffer<const_byte_span>);
    static_assert(!CborOutputBuffer<std::string_view>);
    static_assert(!CborOutputBuffer<byte_subrange>);
    static_assert(!CborOutputBuffer<mutable_subrange>);

    static_assert(std::ranges::output_range<mutable_subrange, std::byte>);
    static_assert(!CanMakeEncoder<mutable_subrange>);
    static_assert(CanMakeDecoder<mutable_subrange>);
}

TEST_CASE("Contiguous range concept") {
    CHECK(IsContiguous<std::array<std::byte, 5>>);
    CHECK(IsContiguous<std::vector<std::byte>>);
    CHECK(!IsContiguous<std::list<std::byte>>);
    CHECK(!IsContiguous<std::deque<std::byte>>);
}

TEST_CASE("Non-contiguous variant ranges expose implemented alternatives") {
    using non_contiguous_variant = variant_t<std::list<std::byte>>;
    using contiguous_variant     = variant_t<std::vector<std::byte>>;
    static_assert(std::variant_size_v<non_contiguous_variant> == 9);
    static_assert(std::variant_size_v<contiguous_variant> == 12);
}

struct AllCborMajorsExample {
    bool is_contiguous;

    template <typename T>
        requires IsContiguous<T>
    AllCborMajorsExample(const T &) : is_contiguous(true) {
        CBOR_TAGS_TEST_LOG("A() contiguous\n");
    }

    template <typename T>
        requires(!IsContiguous<T>)
    AllCborMajorsExample(const T &) : is_contiguous(false) {
        CBOR_TAGS_TEST_LOG("A() not contiguous\n");
    }
};

TEST_CASE("Concept sfinae") {
    AllCborMajorsExample a(std::array<std::byte, 5>{});
    AllCborMajorsExample b(std::vector<std::byte>{});
    AllCborMajorsExample c(std::list<std::byte>{});
    AllCborMajorsExample d(std::deque<std::byte>{});

    CHECK(a.is_contiguous);
    CHECK(b.is_contiguous);
    CHECK(!c.is_contiguous);
    CHECK(!d.is_contiguous);
}

TEST_CASE("Test iterator concepts") {
    CHECK(std::input_or_output_iterator<std::vector<uint8_t>::iterator>);
    CHECK(std::forward_iterator<std::vector<uint8_t>::iterator>);
    CHECK(std::random_access_iterator<std::deque<uint8_t>::iterator>);
    CHECK(std::bidirectional_iterator<std::list<uint8_t>::iterator>);
}

TEST_CASE_TEMPLATE("Cbor stream", T, std::vector<uint8_t>, const std::vector<uint8_t>) {
    T          buffer;
    CborStream stream(buffer);

    CBOR_TAGS_TEST_LOG("name: {}\n", nameof::nameof_full_type<decltype(stream.buffer)>());
    if constexpr (std::is_const_v<T>) {
        CHECK(std::is_reference_v<decltype(stream.buffer)>);
        CHECK(std::is_const_v<std::remove_reference_t<decltype(stream.buffer)>>);
    } else {
        CHECK(std::is_reference_v<decltype(stream.buffer)>);
        CHECK(!std::is_const_v<std::remove_reference_t<decltype(stream.buffer)>>);
    }
}

TEST_CASE("Count struct members") {
    struct A {
        int    a;
        double b;
        char   c;
    };

    auto t = std::tuple<int, double, char, A>{};

    CHECK_EQ(detail::aggregate_binding_count<A>, 3);
    CHECK_EQ(detail::aggregate_binding_count<decltype(t)>, 4);

    struct B {};
    CHECK_EQ(detail::aggregate_binding_count<B>, 0);

    struct Eleven {
        int a;
        int b;
        int c;
        int d;
        int e;
        int f;
        struct C {
            int g;
            int h;
        };
        C   c1;
        int h;
        int i;
        int j;
        int k;
    };
    CHECK_EQ(detail::aggregate_binding_count<Eleven>, 11);
}

void test_ref(int &a) { a = 42; }

TEST_CASE("Reflection into tuple") {
    struct A {
        int    a;
        double b;
        char   c;
    };

    A a{.a = 1, .b = 3.14, .c = 'a'};

    auto &&t = to_tuple(a);

    CHECK_EQ(std::get<0>(t), 1);
    CHECK_EQ(std::get<1>(t), 3.14);
    CHECK_EQ(std::get<2>(t), 'a');

    CHECK_LT(detail::MAX_REFLECTION_MEMBERS, std::numeric_limits<size_t>::max());

    struct Eleven {
        int           a;
        int           b;
        char          c;
        std::uint16_t d;
        int           e;
        int           f;
        struct C {
            int g;
            int h;
        };
        C            c1;
        int          h;
        std::uint8_t i;
        int          j;
        std::string  k;
    };

    Eleven e{.a = 1, .b = 2, .c = 3, .d = 4, .e = 5, .f = 6, .c1 = {.g = 7, .h = 8}, .h = 9, .i = 10, .j = 11, .k = "12"};

    auto &&t2 = to_tuple(e);
    CHECK_EQ(std::get<0>(t2), 1);
    CHECK_EQ(std::get<1>(t2), 2);
    CHECK_EQ(std::get<2>(t2), 3);
    CHECK_EQ(std::get<3>(t2), 4);
    CHECK_EQ(std::get<4>(t2), 5);
    CHECK_EQ(std::get<5>(t2), 6);
    auto &&[c, d] = std::get<6>(t2);
    CHECK_EQ(c, 7);
    CHECK_EQ(d, 8);
    CHECK_EQ(std::get<7>(t2), 9);
    CHECK_EQ(std::get<8>(t2), 10);
    CHECK_EQ(std::get<9>(t2), 11);
    CHECK_EQ(std::get<10>(t2), "12");

    c = 44;
    CHECK_EQ(std::get<6>(t2).g, 44);
    d = 55;
    CHECK_EQ(std::get<6>(t2).h, 55);

    auto &ref = std::get<9>(t2);
    test_ref(ref);
    CHECK_EQ(std::get<9>(t2), 42);
}

TEST_CASE("to_tupple address") {

    {
        struct A {
            int    a;
            double b;
            char   c;
        };

        A a{.a = 1, .b = 3.14, .c = 'a'};

        auto t = to_tuple(a);

        CHECK_EQ(&std::get<0>(t), &a.a);
        CHECK_EQ(&std::get<1>(t), &a.b);
        CHECK_EQ(&std::get<2>(t), &a.c);
    }

    {
        auto t           = std::make_tuple(1, 3.14, 'a');
        auto &&[a, b, c] = t;

        CHECK_EQ(&a, &std::get<0>(t));
        CHECK_EQ(&b, &std::get<1>(t));
        CHECK_EQ(&c, &std::get<2>(t));
    }

    {
        auto t          = std::make_tuple(1, 3.14, 'a');
        auto &[a, b, c] = t;

        CHECK_EQ(&a, &std::get<0>(t));
        CHECK_EQ(&b, &std::get<1>(t));
        CHECK_EQ(&c, &std::get<2>(t));
    }
}

// Example function that uses tags
template <std::uint64_t N> void process_tag(static_tag<N>) { CBOR_TAGS_TEST_LOG("Processing tag value: 0x{:x} ({})\n", N, N); }

TEST_CASE("Literals") {
    using namespace cbor::tags::literals;

    // Using hex tags
    process_tag(0xFF_hex_tag);   // Will print: Processing tag value: 0xff (255)
    process_tag(0xDEAD_hex_tag); // Will print: Processing tag value: 0xdead (57005)

    static_assert(decltype(255_tag)::cbor_tag == 255);
    static_assert(decltype(0xFF_hex_tag)::cbor_tag == 255);
    static_assert(decltype(0xABC_hex_tag)::cbor_tag == 2748);
}

enum class E1 { A, B, C, D };

struct A2 {
    static constexpr std::uint64_t cbor_tag = 1;
    E1                             e;
    double                         d;
};

struct B2 {
    static constexpr std::uint64_t cbor_tag = 2;
    E1                             e;
    double                         d;
};

TEST_CASE_TEMPLATE(
    "ValidConceptMapping test positive", T, std::variant<int, double>, std::variant<double, std::string, std::vector<std::byte>>,
    std::variant<int, float, std::string, std::vector<std::byte>, std::vector<uint16_t>, static_tag<2>, std::map<int, std::string>>,
    std::variant<uint64_t, negative>, std::variant<static_tag<1>, static_tag<2>, static_tag<3>>, std::variant<static_tag<1>, E1>,
    std::variant<static_tag<1>, E1, B2>,
    std::variant<float16_t, float, double, bool, std::nullptr_t, simple, int, std::string, std::span<const std::byte>, B2, A2,
                 std::array<int, 5>, std::map<int, std::string>>,
    std::variant<float16_t, float, double, bool, std::nullptr_t, simple, int, std::string, std::span<const std::byte>, B2, A2,
                 std::vector<int>, std::map<int, std::string>>,
    std::variant<int, as_text_any, as_bstr_any, as_array_any, as_map_any, as_tag_any, double, float, std::nullptr_t, simple, bool>) {

    // Use lambdas to wrap concepts

    auto result    = valid_concept_mapping_v<T>;
    auto array     = valid_concept_mapping_array_v<T>;
    auto unmatched = valid_concept_mapping_n_unmatched_v<T>;
    CBOR_TAGS_TEST_LOG("Array: {}, Expecting <true>: Got: <{}>\n", array, result);

    CHECK(result);
    CHECK_EQ(unmatched, 0);
}

TEST_CASE_TEMPLATE("ValidConceptMapping test negative", T, std::variant<int, negative>, std::variant<int, positive>, std::variant<E1, int>,
                   std::variant<E1, negative>, std::variant<E1, positive>, std::variant<std::string, std::string_view>,
                   std::variant<std::vector<std::byte>, std::span<const std::byte>>, std::variant<std::byte, std::uint8_t>,
                   std::variant<static_tag<1>, dynamic_tag<uint64_t>>,
                   std::variant<std::map<int, std::string>, std::unordered_map<int, double>>, std::variant<double, float, double>,
                   std::variant<float, double, float>, std::variant<bool, std::nullptr_t, bool>, std::variant<simple, int, simple>,
                   std::variant<std::nullptr_t, bool, std::nullptr_t>, std::variant<static_tag<1>, static_tag<2>, static_tag<1>>,
                   std::variant<as_tag_any, static_tag<1>>, std::variant<static_tag<2>, E1, B2>,
                   std::variant<float16_t, float, double, bool, std::nullptr_t, simple, int, std::string_view, std::span<const std::byte>,
                                B2, A2, std::array<int, 5>, std::map<int, std::string>, std::optional<E1>>,
                   std::variant<as_array_any, std::vector<int>>, std::variant<as_map_any, std::map<int, int>>,
                   std::variant<as_bstr_any, std::span<const std::byte>>, std::variant<as_text_any, std::string>,
                   std::variant<std::vector<int>, as_indefinite<std::vector<int>>>,
                   std::variant<std::map<int, int>, as_indefinite<std::map<int, int>>>,
                   std::variant<std::string, as_indefinite<std::string>>,
                   std::variant<std::vector<std::byte>, as_indefinite<std::vector<std::byte>>>) {

    auto result    = valid_concept_mapping_v<T>;
    auto array     = valid_concept_mapping_array_v<T>;
    auto unmatched = valid_concept_mapping_n_unmatched_v<T>;
    CBOR_TAGS_TEST_LOG("Array: {}, Expecting <false>: Got: <{}>\n", array, result);

    CHECK(!result);
    CHECK_EQ(unmatched, 0);
}

struct VA1 {
    static constexpr std::uint64_t cbor_tag = 1;
    E1                             e1;
};

struct VA2 {
    static constexpr std::uint64_t cbor_tag = 2;
    E1                             e1;
};

struct VA3 {
    static constexpr std::uint64_t cbor_tag = 3;
    E1                             e1;
};

struct VA4 {
    static constexpr std::uint64_t cbor_tag = 4;
    E1                             e1;
};

TEST_CASE_TEMPLATE("Nested variants positive", T, std::variant<std::variant<VA1, VA2>, std::variant<VA3, VA4>>,
                   std::variant<std::variant<double, std::nullptr_t>, std::variant<bool, float>>) {
    auto result    = valid_concept_mapping_v<T>;
    auto array     = valid_concept_mapping_array_v<T>;
    auto unmatched = valid_concept_mapping_n_unmatched_v<T>;
    CBOR_TAGS_TEST_LOG("Array: {}, Expecting <true>: Got: <{}>\n", array, result);

    CHECK(result);
    CHECK_EQ(unmatched, 0);
}

TEST_CASE_TEMPLATE("Nested variants negative", T, std::variant<std::variant<VA1, VA2>, std::variant<VA3, static_tag<1>>>,
                   std::variant<std::variant<double, float>, std::variant<bool, float>>) {
    auto result    = valid_concept_mapping_v<T>;
    auto array     = valid_concept_mapping_array_v<T>;
    auto unmatched = valid_concept_mapping_n_unmatched_v<T>;
    CBOR_TAGS_TEST_LOG("Array: {}, Expecting <false>: Got: <{}>\n", array, result);

    CHECK(!result);
    CHECK_EQ(unmatched, 0);
}

TEST_CASE_TEMPLATE("Multimaps concept matching", T, std::multimap<int, std::string>, std::unordered_multimap<int, std::string>) {
    static_assert(IsMap<T>);
    static_assert(IsMultiMap<T>);
    static_assert(IsRangeOfCborValues<T>);
    static_assert(!IsFixedArray<T>);
}

TEST_CASE_TEMPLATE("Not multimap concept matching", T, std::map<int, std::string>, std::unordered_map<int, std::string>) {
    static_assert(IsMap<T>);
    static_assert(!IsMultiMap<T>);
    static_assert(IsRangeOfCborValues<T>);
    static_assert(!IsFixedArray<T>);
}

TEST_CASE_TEMPLATE("Is header concept", T, as_array_any, as_map_any, as_tag_any, as_bstr_any, as_text_any) {
    static_assert(IsAnyHeader<T>);
}

TEST_CASE_TEMPLATE("Tuple Aggregate concepts research", T, std::tuple<int, double>, std::tuple<static_tag<1>, int>) {
    CHECK(IsTuple<T>);
    CHECK(!IsAggregate<T>);
}

struct ATAG {
    static_tag<1> cbor_tag{};
    int           a{1};
};

struct ANOTAG {
    int a{2};
};

struct INLINEMEEEEE {
    static constexpr std::uint64_t cbor_tag = 31;
    int                            a;
    double                         b;
    char                           c;
};

TEST_CASE_TEMPLATE("Aggregate to tuple research", T, ATAG, ANOTAG) {
    T a;

    CHECK(!IsTuple<T>);
    CHECK(IsAggregate<T>);

    auto &&t = to_tuple(a);
    CHECK(IsTuple<decltype(t)>);
    CHECK(!IsAggregate<decltype(t)>);

    if constexpr (IsTag<T>) {
        CHECK(IsTaggedTuple<decltype(t)>);
    } else {
        CHECK(IsUntaggedTuple<decltype(t)>);
    }
}

TEST_CASE_TEMPLATE("Count tags in variant", T, void) {
    CHECK_EQ(ValidConceptMapping<std::variant<int, static_tag<1>>>::tags_size_outer(), 1);
    CHECK_EQ(ValidConceptMapping<std::variant<int, static_tag<1>, static_tag<2>>>::tags_size_outer(), 2);
    CHECK_EQ(ValidConceptMapping<std::variant<ANOTAG, static_tag<1>, static_tag<2>, static_tag<3>>>::tags_size_outer(), 3);
    CHECK_EQ(ValidConceptMapping<std::variant<ATAG, static_tag<1000>, INLINEMEEEEE, static_tag<3>, static_tag<4>>>::tags_size_outer(), 5);

    struct Z {
        static_tag<12313> cbor_tag;
        int               a;
        struct F {
            static_tag<777> cbor_tag;
            int             b;
        } f;
    };
    static_assert(IsTag<Z>);

    constexpr auto tags      = ValidConceptMapping<std::variant<ATAG, static_tag<1000>, INLINEMEEEEE, Z, static_tag<4>>>::tags;
    constexpr auto tags_size = ValidConceptMapping<std::variant<ATAG, static_tag<1000>, INLINEMEEEEE, Z, static_tag<4>>>::tags_size_outer();

    for (size_t i = 0; i < tags_size; ++i) {
        CBOR_TAGS_TEST_LOG("Tag: {}\n", tags[i]);
    }

    static_assert(tags_size == 5);
    static_assert(tags[0] == 1);
    static_assert(tags[1] == 1000);
    static_assert(tags[2] == 31);
    static_assert(tags[3] == 12313);
    static_assert(tags[4] == 4);
}

struct struct1 {
    int    a;
    double b;

    template <typename T> constexpr auto decode([[maybe_unused]] T &decoder) { return /* void */; }
};

struct struct2 {
    int    a;
    double b;

    template <typename T> constexpr auto decode([[maybe_unused]] T &decoder) { return /* void */; }
};

// Also works
template <typename T> constexpr auto transcode([[maybe_unused]] T &transcoder, [[maybe_unused]] struct2 &&obj) {
    return expected<void, status_code>{};
}
template <typename T> constexpr auto encode([[maybe_unused]] T &encoder, [[maybe_unused]] const struct1 &obj) {
    return expected<void, status_code>{};
}

struct incompatible_free_codec {};

template <typename T> constexpr auto transcode([[maybe_unused]] T &transcoder, [[maybe_unused]] incompatible_free_codec &&obj) {
    return expected<void, int>{};
}

template <typename T> constexpr auto encode([[maybe_unused]] T &encoder, [[maybe_unused]] const incompatible_free_codec &obj) {
    return expected<void, int>{};
}

template <typename T> constexpr auto decode([[maybe_unused]] T &decoder, [[maybe_unused]] incompatible_free_codec &&obj) {
    return expected<void, int>{};
}

namespace cbor::tags {
template <> constexpr auto cbor_tag(const struct1 &) { return 2000u; }
} // namespace cbor::tags

TEST_SUITE("Classes") {
    struct class1 {
        class1() = default;

      private:
        friend cbor::tags::Access;
        template <typename T> constexpr auto transcode([[maybe_unused]] T &transcoder) { return expected<void, status_code>{}; }
        template <typename T> constexpr auto encode([[maybe_unused]] T &encoder) { return expected<void, status_code>{}; }
        template <typename T> constexpr auto decode([[maybe_unused]] T &decoder) { return expected<void, status_code>{}; }
    };

    struct incompatible_member_codec {
      private:
        friend cbor::tags::Access;
        template <typename T> constexpr auto transcode([[maybe_unused]] T &transcoder) { return expected<void, int>{}; }
        template <typename T> constexpr auto encode([[maybe_unused]] T &encoder) { return expected<void, int>{}; }
        template <typename T> constexpr auto decode([[maybe_unused]] T &decoder) { return expected<void, int>{}; }
    };

    TEST_CASE("HasTranscodeFreeFunction") {
        auto                  buffer  = std::vector<uint8_t>{};
        [[maybe_unused]] auto encoder = make_encoder(buffer);
        [[maybe_unused]] auto decoder = make_decoder(buffer);
        static_assert(!HasTranscodeFreeFunction<decltype(encoder), class1>);

        struct2 a;
        REQUIRE(transcode(encoder, std::forward<struct2>(a)));
        static_assert(HasTranscodeFreeFunction<decltype(encoder), struct2>);

        static_assert(HasEncodeFreeFunction<decltype(encoder), struct1>);
        static_assert(!HasTranscodeFreeFunction<decltype(encoder), incompatible_free_codec>);
        static_assert(!HasEncodeFreeFunction<decltype(encoder), incompatible_free_codec>);
        static_assert(!HasDecodeFreeFunction<decltype(decoder), incompatible_free_codec>);
        static_assert(HasRawTranscodeFreeFunction<decltype(encoder), incompatible_free_codec>);
        static_assert(HasRawEncodeFreeFunction<decltype(encoder), incompatible_free_codec>);
        static_assert(HasRawDecodeFreeFunction<decltype(decoder), incompatible_free_codec>);
        static_assert(HasIncompatibleEncodingCustomization<decltype(encoder), incompatible_free_codec>);
        static_assert(HasIncompatibleDecodingCustomization<decltype(decoder), incompatible_free_codec>);
        static_assert(!HasIncompatibleEncodingCustomization<decltype(encoder), decltype(encoder)>);
        static_assert(!HasIncompatibleDecodingCustomization<decltype(decoder), decltype(decoder)>);
    }

    TEST_CASE("IsClass") {
        auto                  buffer  = std::vector<uint8_t>{};
        [[maybe_unused]] auto encoder = make_encoder(buffer);
        [[maybe_unused]] auto decoder = make_decoder(buffer);

        using Encoder = decltype(encoder);
        using Decoder = decltype(decoder);

        static_assert(IsClassWithEncodingOverload<Encoder, class1>);
        static_assert(!IsClassWithDecodingOverload<Decoder, struct1>); // Returns void, so not a valid overload.
        static_assert(!IsAggregate<class1>);
        static_assert(IsAggregate<struct1>);
    }

    TEST_CASE("has transcode encode decode") {
        [[maybe_unused]] Access accessor;
        [[maybe_unused]] auto   buffer  = std::vector<uint8_t>{};
        [[maybe_unused]] auto   encoder = make_encoder(buffer);
        [[maybe_unused]] auto   decoder = make_decoder(buffer);

        [[maybe_unused]] auto result = accessor.transcode(encoder, class1{});

        static_assert(HasTranscodeMethod<decltype(encoder), class1>);
        static_assert(HasEncodeMethod<decltype(encoder), class1>);
        static_assert(HasDecodeMethod<decltype(decoder), class1>);
        static_assert(!HasTranscodeMethod<decltype(encoder), struct1>);
        static_assert(HasEncodeFreeFunction<decltype(encoder), struct1>);
        static_assert(!HasDecodeMethod<decltype(decoder), struct1>); // Should not work, returns void
        static_assert(!HasTranscodeMethod<decltype(encoder), incompatible_member_codec>);
        static_assert(!HasEncodeMethod<decltype(encoder), incompatible_member_codec>);
        static_assert(!HasDecodeMethod<decltype(decoder), incompatible_member_codec>);
        static_assert(HasRawTranscodeMethod<decltype(encoder), incompatible_member_codec>);
        static_assert(HasRawEncodeMethod<decltype(encoder), incompatible_member_codec>);
        static_assert(HasRawDecodeMethod<decltype(decoder), incompatible_member_codec>);
        static_assert(HasIncompatibleEncodingCustomization<decltype(encoder), incompatible_member_codec>);
        static_assert(HasIncompatibleDecodingCustomization<decltype(decoder), incompatible_member_codec>);
    }

    struct TrulyTagged0 {
        static constexpr std::uint64_t cbor_tag{123};
    };

    struct TrulyTagged1 {
        constexpr TrulyTagged1() = default;

      private:
        friend cbor::tags::Access;
        static_tag<555> cbor_tag;
    };

    struct TrulyTagged2 {
      private:
        friend cbor::tags::Access;
        dynamic_tag<uint16_t> cbor_tag{512};
    };

    struct TrulyTagged3 {};
    constexpr auto cbor_tag(const TrulyTagged3 &) { return 5u; }

    TEST_CASE("IsClassWithTagOverload") {
        static_assert(!IsClassWithTagOverload<class1>);
        static_assert(IsClassWithTagOverload<TrulyTagged0>);
        static_assert(IsClassWithTagOverload<TrulyTagged1>);
        static_assert(IsClassWithTagOverload<TrulyTagged2>);
        static_assert(IsClassWithTagOverload<TrulyTagged3>);
        static_assert(IsClassWithTagOverload<struct1>);
        static_assert(!HasTagMember<class1>);
        static_assert(!HasTagMember<struct1>);
        static_assert(!HasTagFreeFunction<class1>);
    }
}

struct TrulyTagged4 {
    static constexpr uint64_t cbor_tag = 5u;
};

struct external_tags {};

constexpr auto cbor_tag(const external_tags &) { return static_tag<5>{}; }

struct three_tags {
    static constexpr std::uint64_t cbor_tag = 5;
};

constexpr auto cbor_tag(const three_tags &) { return static_tag<6>{}; }

namespace cbor::tags {

template <> constexpr auto cbor_tag<TrulyTagged4>() { return static_tag<5u>{}; }

template <> constexpr auto cbor_tag<external_tags>() { return static_tag<6>{}; }

template <> constexpr auto cbor_tag<three_tags>() { return static_tag<7>{}; }

} // namespace cbor::tags

TEST_CASE("multiple tag sources are ambiguous even when the numbers agree") {
    static_assert(HasTagMember<TrulyTagged4> && HasTagNonConstructible<TrulyTagged4> && !HasTagFreeFunction<TrulyTagged4>);
    static_assert(!IsClassWithTagOverload<TrulyTagged4>);
    static_assert(!IsClassWithTagOverload<const TrulyTagged4>);

    static_assert(!HasTagMember<external_tags> && HasTagFreeFunction<external_tags> && HasTagNonConstructible<external_tags>);
    static_assert(!IsClassWithTagOverload<external_tags>);

    static_assert(HasTagMember<three_tags> && HasTagFreeFunction<three_tags> && HasTagNonConstructible<three_tags>);
    static_assert(!IsClassWithTagOverload<three_tags>);
}
