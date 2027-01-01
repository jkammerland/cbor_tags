#include <array>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/cwt.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <doctest/doctest.h>
#include <list>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <ostream>
#include <ranges>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#if __has_include(<boost/circular_buffer.hpp>)
#include <boost/circular_buffer.hpp>
#endif
#if __has_include(<flat_map>)
#include <flat_map>
#endif

using namespace cbor::tags;

namespace custom_field_test {
struct text {
    std::string value;
};
template <typename Encoder> auto encode(Encoder &enc, const text &value) { return enc(value.value); }
template <typename Decoder> auto decode(Decoder &dec, text &&value) { return dec(value.value); }
struct number {
    int value{};
};
struct marker {};
struct mutable_marker {};
struct tag_only {
    static_tag<42> cbor_tag;
};

// Ordinary mixins can define the entire item without inheriting a codec base.
template <typename Self> struct plain_marker {
    void encode(const marker &) { static_cast<Self &>(*this).encode(19U); }

    unsigned    observed{};
    status_code decode(marker &) { return static_cast<Self &>(*this).decode(observed); }

  private:
    friend Self;
    plain_marker() = default;
};

#if CBOR_TAGS_HAS_NAMED_REFLECTION
template <typename Field> struct named_record {
    Field member;
};

// Boost.PFR needs external linkage to look up field names on MSVC.
struct named_marker_record {
    marker                                            required;
    std::optional<marker>                             optional;
    as_named_group<named_record<marker>>              group;
    as_named_extension<std::map<std::string, marker>> extension;
};

template <typename Self> struct header_only : cbor::tags::codec::decoder_base<Self> {
    using cbor::tags::codec::decoder_base<Self>::decode;

    status_code decode(marker &, major_type major, std::byte info) {
        bool value{};
        return static_cast<Self &>(*this).decode(value, major, info);
    }
};
#endif

template <typename Self> struct codec : cbor::tags::codec::base<Self> {
    using cbor::tags::codec::base<Self>::encode;
    using cbor::tags::codec::base<Self>::decode;

    void encode(mutable_marker &) { static_cast<Self &>(*this).encode(7U); }
    void encode(tag_only &) { static_cast<Self &>(*this).encode(8U); }
    void encode(tag_only &&) { static_cast<Self &>(*this).encode(9U); }

    void        encode(const marker &) { static_cast<Self &>(*this).encode(true); }
    status_code decode(marker &) {
        bool       present{};
        const auto status = static_cast<Self &>(*this).decode(present);
        return status == status_code::success && !present ? status_code::error : status;
    }

    void        encode(const number &value) { static_cast<Self &>(*this).encode(value.value); }
    status_code decode(number &value) { return static_cast<Self &>(*this).decode(value.value); }
    status_code decode(number &value, major_type major, std::byte info) {
        return static_cast<Self &>(*this).decode(value.value, major, info);
    }

  private:
    friend Self;
    codec() = default;
};
} // namespace custom_field_test

namespace {
template <typename T>
concept CanBindTemporary = requires { cwt::field<1>(T{}); };
static_assert(!CanBindTemporary<std::string>);
using One  = decltype(cwt::field<1>(std::declval<int &>()));
using Same = decltype(cwt::field<1U>(std::declval<int &>()));
static_assert(!cwt::detail::unique_field_labels<One, Same>::value);

struct remainder_order {
    int  modulus{10};
    bool operator()(int left, int right) const { return left % modulus < right % modulus; }
};

struct remainder_hash {
    int         modulus{10};
    std::size_t operator()(int key) const { return std::hash<int>{}(key % modulus); }
};

struct remainder_equal {
    int  modulus{10};
    bool operator()(int left, int right) const { return left % modulus == right % modulus; }
};
} // namespace

TEST_SUITE("roundtrip/cwt") {
    TEST_CASE("skipping unknown fields preserves later shared pointer identities") {
        const auto hidden = std::make_shared<int>(1);
        const auto first  = std::make_shared<int>(2);
        const auto second = std::make_shared<int>(3);

        std::vector<std::byte> bytes;
        auto                   send = [&](const auto &unknown) {
            const auto sent = cwt::fields(cwt::field<1>(unknown), cwt::field<2>(first), cwt::field<3>(second), cwt::field<4>(first));
            REQUIRE(make_encoder<codec::cwt, codec::shared_ptr>(bytes)(sent));
        };
        SUBCASE("one shareable") { send(hidden); }
        SUBCASE("nested shareables") { send(std::vector{hidden, std::make_shared<int>(4)}); }

        std::shared_ptr<int> x, y, ref;
        auto                 received = cwt::fields(cwt::field<2>(x), cwt::field<3>(y), cwt::field<4>(ref));
        REQUIRE(make_decoder<codec::cwt, codec::shared_ptr>(bytes)(received));
        REQUIRE(x);
        REQUIRE(y);
        CHECK_EQ(*x, 2);
        CHECK_EQ(*y, 3);
        CHECK(ref == x);
        CHECK(ref != y);
    }

    TEST_CASE("a reference to a skipped shareable cannot resolve to a later object") {
        const auto             hidden = std::make_shared<int>(1);
        const auto             kept   = std::make_shared<int>(2);
        const auto             sent   = cwt::fields(cwt::field<1>(hidden), cwt::field<2>(kept), cwt::field<3>(hidden));
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder<codec::cwt, codec::shared_ptr>(bytes)(sent));

        std::shared_ptr<int> value, ref;
        auto                 received = cwt::fields(cwt::field<2>(value), cwt::field<3>(ref));
        const auto           result   = make_decoder<codec::cwt, codec::shared_ptr>(bytes)(received);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::error);
        REQUIRE(value);
        CHECK_EQ(*value, 2);
        CHECK_FALSE(ref);
    }

    TEST_CASE("custom fields allow an empty type with a single item codec") {
        using marker = custom_field_test::marker;
        const marker                required;
        const std::optional<marker> optional{std::in_place};
        const auto                  source = cwt::fields(cwt::field<1>(required), cwt::field<2>(optional));
        std::vector<std::byte>      buffer;
        REQUIRE(make_encoder<codec::cwt, custom_field_test::codec>(buffer)(source));

        marker                first;
        std::optional<marker> second;
        auto                  destination = cwt::fields(cwt::field<1>(first), cwt::field<2>(second));
        auto                  decoder     = make_decoder<codec::cwt, custom_field_test::codec>(buffer);
        REQUIRE(decoder(destination));
        CHECK(second.has_value());
        CHECK(decoder.tell() == buffer.end());
    }

    TEST_CASE("plain mixins supply complete items for empty field types") {
        const custom_field_test::marker sent;
        const auto                      source = cwt::fields(cwt::field<1>(sent));
        std::vector<std::byte>          bytes;
        REQUIRE(make_encoder<codec::cwt, custom_field_test::plain_marker>(bytes)(source));

        unsigned value{};
        auto     numeric = cwt::fields(cwt::field<1>(value));
        REQUIRE(make_decoder<codec::cwt>(bytes)(numeric));
        CHECK_EQ(value, 19U);

        custom_field_test::marker received;
        auto                      destination = cwt::fields(cwt::field<1>(received));
        auto                      decoder     = make_decoder<codec::cwt, custom_field_test::plain_marker>(bytes);
        REQUIRE(decoder(destination));
        CHECK_EQ(decoder.observed, 19U);
        CHECK(decoder.tell() == bytes.end());
    }

    TEST_CASE("field maps preserve mutable bindings and explicit array elements") {
        custom_field_test::mutable_marker                required;
        std::optional<custom_field_test::mutable_marker> optional{std::in_place};
        unsigned                                         x{12};
        auto                                             values = wrap_as_array{x};
        auto                                             empty  = wrap_as_array{};
        const auto source = cwt::fields(cwt::field<1>(required), cwt::field<2>(optional), cwt::field<3>(values), cwt::field<4>(empty));

        std::vector<std::byte> buffer;
        REQUIRE(make_encoder<codec::cwt, custom_field_test::codec>(buffer)(source));

        unsigned first{}, second{}, third{};
        auto     array       = wrap_as_array{third};
        auto     destination = cwt::fields(cwt::field<1>(first), cwt::field<2>(second), cwt::field<3>(array), cwt::field<4>(empty));
        REQUIRE(make_decoder<codec::cwt>(buffer)(destination));
        CHECK_EQ(first, 7U);
        CHECK_EQ(second, 7U);
        CHECK_EQ(third, 12U);
    }

    TEST_CASE("custom fields accept explicit ranges of complete items") {
        struct tagged {
            static_tag<42> cbor_tag;
            unsigned       value;
        };
        const std::array  items{tagged{.cbor_tag = {}, .value = 11}, tagged{.cbor_tag = {}, .value = 12}};
        const std::array  entries{std::pair{1, 7}, std::pair{2, 8}};
        std::vector<bool> flags{true, false};

        auto                   values = as_array_range(items);
        auto                   pairs  = as_map_range(entries);
        auto                   bits   = as_array_range(flags);
        auto                   source = cwt::fields(cwt::field<1>(values), cwt::field<2>(pairs), cwt::field<3>(bits));
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder<codec::cwt>(bytes)(source));

        std::vector<tagged> decoded;
        std::map<int, int>  mapped;
        std::vector<bool>   decoded_flags;
        auto                destination = cwt::fields(cwt::field<1>(decoded), cwt::field<2>(mapped), cwt::field<3>(decoded_flags));
        REQUIRE(make_decoder<codec::cwt>(bytes)(destination));
        REQUIRE(decoded.size() == items.size());
        CHECK(decoded[0].value == items[0].value);
        CHECK(decoded[1].value == items[1].value);
        CHECK(mapped == std::map<int, int>(entries.begin(), entries.end()));
        CHECK(decoded_flags == flags);
    }

    TEST_CASE("a group encodes a bound range through its const view") {
        struct projection {
            static_tag<42> operator()(int &) const { return {}; }
            int            operator()(const int &x) const { return x; }
        };
        auto                   items   = as_array_range(std::views::single(4) | std::views::transform(projection{}));
        auto                   wrapped = wrap_as_array{items};
        std::vector<std::byte> bytes;
        using encoder_type = decltype(make_encoder<codec::cwt>(bytes));

        // A direct field iterates the mutable view. A group reads each field as const.
        static_assert(!cwt::detail::field_encodes_one_item<encoder_type, decltype(items) &>());
        auto source = cwt::fields(cwt::field<1>(wrapped));
        REQUIRE(make_encoder<codec::cwt>(bytes)(source));

        std::vector<int> values;
        auto             array       = wrap_as_array{values};
        auto             destination = cwt::fields(cwt::field<1>(array));
        REQUIRE(make_decoder<codec::cwt>(bytes)(destination));
        CHECK(values == std::vector<int>{4});

        // A mutable-only codec cannot supply a payload for a const tag.
        auto tags    = as_array_range(std::views::single(custom_field_test::tag_only{}));
        auto nested  = wrap_as_array{tags};
        using custom = decltype(make_encoder<codec::cwt, custom_field_test::codec>(bytes));
        static_assert(cwt::detail::field_encodes_one_item<custom, decltype(tags) &>());
        static_assert(!cwt::detail::field_encodes_one_item<custom, decltype(nested) &>());
    }

    TEST_CASE("custom fields check the codec selected for each range argument") {
        using custom_field_test::tag_only;
        auto items   = as_array_range(std::views::single(1) | std::views::transform([](int) { return tag_only{}; }));
        auto entries = as_map_range(std::views::single(2) | std::views::transform([](int key) { return std::pair{key, tag_only{}}; }));
        auto source  = cwt::fields(cwt::field<1>(items), cwt::field<2>(entries));
        std::vector<std::byte> bytes;

        // The aggregate has no payload until a codec supplies one.
        using plain = decltype(make_encoder<codec::cwt>(bytes));
        static_assert(!cwt::detail::field_encodes_one_item<plain, decltype(items) &>());
        static_assert(!cwt::detail::field_encodes_one_item<plain, decltype(entries) &>());
        REQUIRE(make_encoder<codec::cwt, custom_field_test::codec>(bytes)(source));

        std::vector<unsigned>   decoded;
        std::map<int, unsigned> mapped;
        auto                    destination = cwt::fields(cwt::field<1>(decoded), cwt::field<2>(mapped));
        REQUIRE(make_decoder<codec::cwt>(bytes)(destination));
        CHECK(decoded == std::vector<unsigned>{9});
        CHECK(mapped == std::map<int, unsigned>{{2, 8}});
    }

    TEST_CASE("custom fields retain the active codec pack") {
        custom_field_test::number source{12};
        auto                      source_fields = cwt::fields(cwt::field<1>(source));
        std::vector<std::byte>    buffer;
        REQUIRE(make_encoder<codec::cwt, custom_field_test::codec>(buffer)(source_fields));

        custom_field_test::number received;
        auto                      destination = cwt::fields(cwt::field<1>(received));
        REQUIRE(make_decoder<codec::cwt, custom_field_test::codec>(buffer)(destination));
        CHECK(received.value == source.value);
    }

    TEST_CASE("custom fields preserve ordinary ADL value customization") {
        custom_field_test::text source{"custom"};
        auto                    source_fields = cwt::fields(cwt::field<"custom">(source));
        std::vector<std::byte>  buffer;
        REQUIRE(make_encoder<codec::cwt>(buffer)(source_fields));

        custom_field_test::text received;
        using Decoder = decltype(make_decoder<codec::cwt>(buffer));
        static_assert(IsClassWithDecodingOverload<Decoder, custom_field_test::text>);
        auto destination = cwt::fields(cwt::field<"custom">(received));
        REQUIRE(make_decoder<codec::cwt>(buffer)(destination));
        CHECK(received.value == source.value);
    }

    TEST_CASE("custom fields select layouts and borrow text") {
        const std::string                issuer = "sender";
        const std::optional<std::string> role   = "reader";
        auto                             source = cwt::fields(cwt::field<1>(issuer), cwt::fields(cwt::field<"role">(role)));

        std::vector<std::byte> buffer;
        REQUIRE(make_encoder<codec::cwt>(buffer)(source));

        std::string_view   received;
        std::optional<int> absent      = 42;
        auto               destination = cwt::fields(cwt::field<1>(received), cwt::field<-1>(absent));
        REQUIRE(make_decoder<codec::cwt>(buffer)(destination));
        CHECK(received == issuer);
        CHECK_FALSE(absent);
        CHECK(received.data() >= reinterpret_cast<const char *>(buffer.data()));
        CHECK(received.data() + received.size() <= reinterpret_cast<const char *>(buffer.data() + buffer.size()));
    }

    TEST_CASE("custom fields decode owning values from unsized noncontiguous input") {
        std::string            source         = "payload";
        auto                   encoded_fields = cwt::fields(cwt::field<-2>(source));
        std::vector<std::byte> buffer;
        REQUIRE(make_encoder<codec::cwt>(buffer)(encoded_fields));

        std::list<std::byte> storage(buffer.begin(), buffer.end());
        auto                 input =
            std::ranges::subrange<std::list<std::byte>::iterator, std::list<std::byte>::iterator, std::ranges::subrange_kind::unsized>{
                storage.begin(), storage.end()};
        std::string received;
        auto        decoded_fields = cwt::fields(cwt::field<-2>(received));
        REQUIRE(make_decoder<codec::cwt>(input)(decoded_fields));
        CHECK(received == source);
    }

    TEST_CASE("a missing required field leaves decoded fields updated and absent optionals untouched") {
        const std::string      source = "new";
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder<codec::cwt>(bytes)(cwt::fields(cwt::field<1>(source))));

        std::string        issuer = "old";
        std::string        subject;
        std::optional<int> optional = 42;
        auto               fields   = cwt::fields(cwt::field<1>(issuer), cwt::field<2>(subject), cwt::field<3>(optional));

        // The issuer is assigned before the decoder checks for the missing subject.
        const auto result = make_decoder<codec::cwt>(bytes)(fields);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::error);
        CHECK_EQ(issuer, "new");
        CHECK(optional == 42);
    }

    TEST_CASE("custom optional fields decode the underlying type") {
        std::optional<int>     source         = 7;
        auto                   encoded_fields = cwt::fields(cwt::field<1>(source));
        std::vector<std::byte> buffer;
        REQUIRE(make_encoder<codec::cwt>(buffer)(encoded_fields));

        std::optional<int> received;
        auto               decoded_fields = cwt::fields(cwt::field<1>(received));
        REQUIRE(make_decoder<codec::cwt>(buffer)(decoded_fields));
        CHECK(received == source);
    }

    TEST_CASE("custom fields fill a bound span") {
        const std::array       values{10, 20};
        auto                   source = cwt::fields(cwt::field<1>(values));
        std::vector<std::byte> buffer;
        REQUIRE(make_encoder<codec::cwt>(buffer)(source));

        std::array<int, 2> storage{};
        std::span<int>     received{storage};
        auto               destination = cwt::fields(cwt::field<1>(received));
        REQUIRE(make_decoder<codec::cwt>(buffer)(destination));
        CHECK(storage == values);
        CHECK(received.data() == storage.data());
    }

    TEST_CASE("custom fields keep map policies when replacing entries") {
        const std::map<int, int> values{{1, 100}, {11, 200}};
        auto                     source = cwt::fields(cwt::field<1>(values));
        std::vector<std::byte>   buffer;
        REQUIRE(make_encoder<codec::cwt>(buffer)(source));

        SUBCASE("ordered map comparator and allocator") {
            std::pmr::monotonic_buffer_resource      resource;
            std::pmr::map<int, int, remainder_order> received(remainder_order{100}, &resource);
            received.emplace(9, 900);
            auto destination = cwt::fields(cwt::field<1>(received));
            REQUIRE(make_decoder<codec::cwt>(buffer)(destination));

            CHECK(received.key_comp().modulus == 100);
            CHECK(received.get_allocator().resource() == &resource);
            REQUIRE(received.size() == 2);
            CHECK(received.at(1) == 100);
            CHECK(received.at(11) == 200);
        }

        SUBCASE("unordered map hash equality and load factor") {
            std::unordered_map<int, int, remainder_hash, remainder_equal> received(0, remainder_hash{100}, remainder_equal{100});
            received.max_load_factor(0.5F);
            received.emplace(9, 900);
            auto destination = cwt::fields(cwt::field<1>(received));
            REQUIRE(make_decoder<codec::cwt>(buffer)(destination));

            CHECK(received.hash_function().modulus == 100);
            CHECK(received.key_eq().modulus == 100);
            CHECK(received.max_load_factor() == 0.5F);
            REQUIRE(received.size() == 2);
            CHECK(received.at(1) == 100);
            CHECK(received.at(11) == 200);
        }
    }

#if CBOR_TAGS_HAS_NAMED_REFLECTION
    TEST_CASE("named maps require one item for each present field value") {
        using namespace custom_field_test;
        using buffer       = std::vector<std::byte>;
        using encoder_type = decltype(make_encoder<cbor::tags::codec::cwt>(std::declval<buffer &>()));
        using decoder_type = decltype(make_decoder<cbor::tags::codec::cwt>(std::declval<buffer &>()));

        const auto check_rejected = []<typename Field>() {
            using map = as_named_map<named_record<Field>>;
            CHECK_FALSE(cwt::detail::field_encodes_one_item<encoder_type, map &>());
            CHECK_FALSE(cwt::detail::field_encodes_one_item<decoder_type, map &>());
        };
        check_rejected.template operator()<std::optional<marker>>();
        check_rejected.template operator()<as_named_group<named_record<marker>>>();
        check_rejected.template operator()<as_named_extension<std::map<std::string, marker>>>();

        // Reading a named key leaves the entire value for its decoder.
        using header_decoder = decltype(make_decoder<cbor::tags::codec::cwt, header_only>(std::declval<buffer &>()));
        using optional_map   = as_named_map<named_record<std::optional<marker>>>;
        CHECK_FALSE(cwt::detail::field_encodes_one_item<header_decoder, optional_map &>());

        // An optional in an extension is an ordinary mapped value and reads its own null marker.
        using extension     = as_named_extension<std::map<std::string, std::optional<marker>>>;
        using extension_map = as_named_map<named_record<extension>>;
        CHECK(cwt::detail::field_encodes_one_item<header_decoder, extension_map &>());
    }

    TEST_CASE("named maps in custom fields dispatch each present value through the active codec") {
        using marker = custom_field_test::marker;
        using record = custom_field_test::named_marker_record;

        record sent{};
        sent.optional.emplace();
        sent.extension.value_.emplace("extra", marker{});

        auto                   source = as_named_map{sent};
        std::vector<std::byte> bytes;
        REQUIRE(make_encoder<codec::cwt, custom_field_test::codec>(bytes)(cwt::fields(cwt::field<1>(source))));

        // Check the emitted entries independently of named reflection and the marker decoder.
        std::map<std::string, bool> entries;
        auto                        plain = cwt::fields(cwt::field<1>(entries));
        REQUIRE(make_decoder<codec::cwt>(bytes)(plain));
        CHECK(entries == std::map<std::string, bool>{{"required", true}, {"optional", true}, {"member", true}, {"extra", true}});

        record received{};
        auto   target  = as_named_map{received};
        auto   fields  = cwt::fields(cwt::field<1>(target));
        auto   decoder = make_decoder<codec::cwt, custom_field_test::codec>(bytes);
        REQUIRE(decoder(fields));
        CHECK(received.optional.has_value());
        CHECK(received.extension.value_.contains("extra"));
        CHECK(decoder.tell() == bytes.end());
    }
#endif

#if __has_include(<boost/circular_buffer.hpp>)
    TEST_CASE("custom fields retain a circular buffer's configured capacity") {
        const std::array       values{7, 8};
        const auto             source = cwt::fields(cwt::field<1>(values));
        std::vector<std::byte> buffer;
        REQUIRE(make_encoder<codec::cwt>(buffer)(source));

        boost::circular_buffer<int> received(4);
        auto                        destination = cwt::fields(cwt::field<1>(received));
        REQUIRE(make_decoder<codec::cwt>(buffer)(destination));
        CHECK(received.capacity() == 4);
        CHECK(std::ranges::equal(received, values));
    }
#endif

#if defined(__cpp_lib_flat_map)
    TEST_CASE("custom fields use a flat map's configured storage allocators") {
        const std::map         values{std::pair{1, 100}, std::pair{11, 200}};
        const auto             source = cwt::fields(cwt::field<1>(values));
        std::vector<std::byte> buffer;
        REQUIRE(make_encoder<codec::cwt>(buffer)(source));

        std::pmr::monotonic_buffer_resource keys;
        std::pmr::monotonic_buffer_resource mapped;
        using map_type = std::flat_map<int, int, std::less<int>, std::pmr::vector<int>, std::pmr::vector<int>>;
        map_type received{std::pmr::vector<int>{&keys}, std::pmr::vector<int>{&mapped}};
        auto     destination = cwt::fields(cwt::field<1>(received));

        // Any scratch allocation must use the bound map's storage resources.
        const auto                                                            restore_default = &std::pmr::set_default_resource;
        std::unique_ptr<std::pmr::memory_resource, decltype(restore_default)> previous{
            std::pmr::set_default_resource(std::pmr::null_memory_resource()), restore_default};
        const auto decoded = make_decoder<codec::cwt>(buffer)(destination);
        previous.reset();

        REQUIRE(decoded);
        REQUIRE(received.size() == 2);
        CHECK(received.at(1) == 100);
        CHECK(received.at(11) == 200);
        CHECK(received.keys().get_allocator().resource() == &keys);
        CHECK(received.values().get_allocator().resource() == &mapped);
    }
#endif
}
