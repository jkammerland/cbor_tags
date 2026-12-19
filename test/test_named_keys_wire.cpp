#include "test_util.h"

#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_resumable.h>

#if CBOR_TAGS_HAS_NAMED_REFLECTION

#include <algorithm>
#include <list>
#include <map>
#include <span>
#include <string>

using namespace cbor::tags;

namespace named_key_test {

using key_span = std::span<const char>;

struct compare_keys {
    bool operator()(key_span left, key_span right) const { return std::ranges::lexicographical_compare(left, right); }
};

struct extended {
    as_named_extension<std::map<key_span, unsigned, compare_keys>> extra;
};

struct record {
    unsigned id{};
};

template <typename Self> struct lowercase_id : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(std::string &key) {
        auto &dec          = static_cast<Self &>(*this);
        auto [major, info] = dec.read_initial_byte();
        std::string text;
        const auto  status = dec.decode(text, major, info);
        if (status == status_code::success)
            key = text == "ID" ? "id" : text;
        return status;
    }
};

} // namespace named_key_test

template <typename Self> struct cbor::tags::resumable_retry_traits<std::string, named_key_test::lowercase_id<Self>> {
    static constexpr bool decode = true;
};

TEST_SUITE("cbor_wire/resumable") {
    TEST_CASE("named extensions borrow span keys only from contiguous input") {
        const auto               wire = to_bytes("a1617801");
        named_key_test::extended view{};
        REQUIRE(make_decoder(wire)(as_named_map{view}));
        REQUIRE_EQ(view.extra.value_.size(), 1U);

        const auto &[key, value] = *view.extra.value_.begin();
        REQUIRE_EQ(key.size(), 1U);
        CHECK(key.data() == reinterpret_cast<const char *>(wire.data() + 2));
        CHECK_EQ(value, 1U);

        // A non-contiguous reader builds the key in temporary storage.
        std::list<std::byte>     input{wire.begin(), wire.end()};
        named_key_test::extended target{};
        auto                     result = make_decoder(input)(as_named_map{target});
        REQUIRE_FALSE(result);
        CHECK(result.error() == status_code::contiguous_view_on_non_contiguous_data);
        CHECK(target.extra.value_.empty());

        auto dec = make_resumable_decoder(input);
        auto op  = dec(as_named_map{target});
        REQUIRE(op.done());
        REQUIRE_FALSE(op.result());
        CHECK(op.result().error() == status_code::contiguous_view_on_non_contiguous_data);
        CHECK(target.extra.value_.empty());
    }

    TEST_CASE("first-byte string codecs see definite and indefinite named map keys") {
        for (const auto &wire : {to_bytes("a162494407"), to_bytes("bf62494407ff")}) {
            std::list<std::byte>   input{wire.begin(), wire.end()};
            named_key_test::record target{};
            REQUIRE(make_decoder<named_key_test::lowercase_id>(input)(as_named_map{target}));
            CHECK_EQ(target.id, 7U);

            for (std::size_t split = 0; split <= wire.size(); ++split) {
                CAPTURE(split);
                std::list<std::span<const std::byte>> chunks{std::span{wire}.first(split)};
                named_key_test::record                decoded{};
                auto                                  dec = make_resumable_decoder<named_key_test::lowercase_id>(chunks);
                auto                                  op  = dec(as_named_map{decoded});
                if (!op.done()) {
                    chunks.emplace_back(std::span{wire}.subspan(split));
                    op.resume();
                }

                REQUIRE(op.done());
                REQUIRE(op.result());
                CHECK_EQ(decoded.id, 7U);
            }
        }
    }
}

#endif
