#include "cwt_test_support.h"
#include "require_optional.h"
#include "test_util.h"

TEST_SUITE("cbor_wire/cwt") {
    TEST_CASE("cwt claims views borrow exact payload ranges and consume one item") {
        const auto  bytes = to_bytes("a3016269640261750742010209");
        claims_view claims;
        auto        dec    = make_decoder_with_options<consumed_bytes_decoder_options, codec::cwt>(bytes);
        const auto  result = dec(claims);
        REQUIRE(result);
        const auto &issuer  = require_optional(claims.issuer);
        const auto &subject = require_optional(claims.subject);
        const auto &id      = require_optional(claims.cwt_id);
        CHECK(issuer.data() == reinterpret_cast<const char *>(bytes.data() + 3));
        CHECK(subject.data() == reinterpret_cast<const char *>(bytes.data() + 7));
        CHECK(id.data() == bytes.data() + 10);
        CHECK(issuer.size() == 2);
        CHECK(id.size() == 2);
        CHECK(to_hex(*result) == "a30162696402617507420102");

        std::vector<std::byte> encoded;
        REQUIRE(make_encoder<codec::cwt>(encoded)(claims));
        CHECK(to_hex(encoded) == "a30162696402617507420102");
        int following{};
        REQUIRE(dec(following));
        CHECK(following == 9);
        CHECK(dec.tell() == bytes.end());
    }

    TEST_CASE("borrowed cose envelopes accept indefinite framing and definite fields") {
        for (const auto *wire : {"8441a0a104416b41614162", "9f41a0bf04416bff41614162ff"}) {
            CAPTURE(wire);
            const auto      bytes = to_bytes(std::string{wire} + "09");
            cose_sign1_view view;
            auto            dec = make_decoder<codec::cwt>(bytes);
            REQUIRE(dec(view));
            CHECK(to_hex(view.protected_header) == "a0");
            REQUIRE(view.unprotected.kid);
            CHECK(to_hex(*view.unprotected.kid) == "6b");
            REQUIRE(view.payload);
            CHECK(to_hex(*view.payload) == "61");
            CHECK(to_hex(view.signature) == "62");
            CHECK(view.protected_header.data() == bytes.data() + 2);
            CHECK(view.signature.data() == bytes.data() + bytes.size() - (wire[0] == '9' ? 3 : 2));
            int following{};
            REQUIRE(dec(following));
            CHECK(following == 9);
            CHECK(dec.tell() == bytes.end());
        }
    }

    TEST_CASE("borrowed cwt decoding rejects fragmented fields and noncontiguous input") {
        SUBCASE("indefinite text remains available through the owning model") {
            const auto  bytes = to_bytes("a1017f61616162ff");
            claims_view view{.issuer     = "retained",
                             .subject    = std::nullopt,
                             .audience   = std::nullopt,
                             .expiration = std::nullopt,
                             .not_before = std::nullopt,
                             .issued_at  = std::nullopt,
                             .cwt_id     = std::nullopt};
            auto        dec    = make_decoder<codec::cwt>(bytes);
            const auto  result = dec(view);
            REQUIRE_FALSE(result);
            CHECK(result.error() == status_code::no_match_for_tstr_on_buffer);
            CHECK(view.issuer == "retained");
            CHECK(dec.tell() == bytes.begin() + 3);
            claims_set owned;
            REQUIRE(make_decoder<codec::cwt>(bytes)(owned));
            CHECK(owned.issuer == "ab");
        }
        SUBCASE("indefinite bytes remain available through the owning model") {
            const auto      bytes = to_bytes("8440a05f41614162ff40");
            cose_sign1_view view;
            const auto      result = make_decoder<codec::cwt>(bytes)(view);
            REQUIRE_FALSE(result);
            CHECK(result.error() == status_code::no_match_for_bstr_on_buffer);
            cose_sign1 owned;
            REQUIRE(make_decoder<codec::cwt>(bytes)(owned));
            const auto &payload = require_optional(owned.payload);
            CHECK(to_hex(payload) == "6162");
        }
        SUBCASE("noncontiguous input reports the view boundary after its initial byte") {
            const auto                  bytes = to_bytes("a1016161");
            const std::deque<std::byte> chunks(bytes.begin(), bytes.end());
            claims_view                 view;
            auto                        dec    = make_decoder<codec::cwt>(chunks);
            const auto                  result = dec(view);
            REQUIRE_FALSE(result);
            CHECK(result.error() == status_code::contiguous_view_on_non_contiguous_data);
            CHECK(dec.tell() == chunks.begin() + 1);
            claims_set owned;
            REQUIRE(make_decoder<codec::cwt>(chunks)(owned));
            CHECK(owned.issuer == "a");
        }
    }

    TEST_CASE("borrowed cwt failures preserve the destination and successful decode clears it") {
        const auto bytes = to_bytes("a201616107420102");
        for (std::size_t length = 0; length < bytes.size(); ++length) {
            CAPTURE(length);
            const std::span<const std::byte> prefix{bytes.data(), length};
            claims_view                      view{.issuer     = "retained",
                                                  .subject    = "stale",
                                                  .audience   = std::nullopt,
                                                  .expiration = std::nullopt,
                                                  .not_before = std::nullopt,
                                                  .issued_at  = std::nullopt,
                                                  .cwt_id     = std::nullopt};
            const auto                       result = make_decoder<codec::cwt>(prefix)(view);
            REQUIRE_FALSE(result);
            CHECK(result.error() == status_code::incomplete);
            CHECK(view.issuer == "retained");
            CHECK(view.subject == "stale");
        }
        claims_view view{.issuer     = "retained",
                         .subject    = "stale",
                         .audience   = std::nullopt,
                         .expiration = std::nullopt,
                         .not_before = std::nullopt,
                         .issued_at  = std::nullopt,
                         .cwt_id     = std::nullopt};
        REQUIRE(make_decoder<codec::cwt>(bytes)(view));
        CHECK(view.issuer == "a");
        CHECK_FALSE(view.subject);
        REQUIRE(view.cwt_id);
        const auto empty = to_bytes("bfff");
        REQUIRE(make_decoder<codec::cwt>(empty)(view));
        CHECK_FALSE(view.issuer);
        CHECK_FALSE(view.cwt_id);

        const auto malformed = to_bytes("a2016161016162");
        view.issuer          = "unchanged";
        const auto result    = make_decoder<codec::cwt>(malformed)(view);
        REQUIRE_FALSE(result);
        CHECK(result.error() == status_code::error);
        CHECK(view.issuer == "unchanged");
    }
    TEST_CASE("cwt views skip text claim labels and reject their duplicates") {
        const auto  bytes = to_bytes("bf7f637072696476617465ff9f0102ff0163696470ff09");
        claims_view view;
        auto        dec    = make_decoder_with_options<consumed_bytes_decoder_options, codec::cwt>(bytes);
        const auto  result = dec(view);
        REQUIRE(result);
        const auto &issuer = require_optional(view.issuer);
        CHECK(issuer == "idp");
        CHECK(issuer.data() == reinterpret_cast<const char *>(bytes.data() + 18));
        CHECK(to_hex(*result) == "bf7f637072696476617465ff9f0102ff0163696470ff");
        int following{};
        REQUIRE(dec(following));
        CHECK(following == 9);
        CHECK(dec.tell() == bytes.end());

        const auto duplicate = to_bytes("a27f637072696476617465ff01677072697661746502");
        const auto rejected  = make_decoder<codec::cwt>(duplicate)(view);
        REQUIRE_FALSE(rejected);
        CHECK(rejected.error() == status_code::error);
        CHECK(view.issuer == "idp");
        const auto truncated  = to_bytes("a17f63707269");
        const auto incomplete = make_decoder<codec::cwt>(truncated)(view);
        REQUIRE_FALSE(incomplete);
        CHECK(incomplete.error() == status_code::incomplete);
        CHECK(view.issuer == "idp");
    }
    TEST_CASE("cwt audience views borrow array items with exact framing") {
        const auto  bytes = to_bytes("bf039f61616162ffff09");
        claims_view view;
        auto        dec    = make_decoder_with_options<consumed_bytes_decoder_options, codec::cwt>(bytes);
        const auto  result = dec(view);
        REQUIRE(result);
        const auto &audiences = std::get<std::vector<std::string_view>>(require_optional(view.audience));
        REQUIRE(audiences.size() == 2);
        CHECK(audiences[0] == "a");
        CHECK(audiences[1] == "b");
        CHECK(audiences[0].data() == reinterpret_cast<const char *>(bytes.data() + 4));
        CHECK(audiences[1].data() == reinterpret_cast<const char *>(bytes.data() + 6));
        CHECK(to_hex(*result) == "bf039f61616162ffff");

        std::vector<std::byte> encoded;
        REQUIRE(make_encoder<codec::cwt>(encoded)(view));
        CHECK(to_hex(encoded) == "a1038261616162");
        int following{};
        REQUIRE(dec(following));
        CHECK(following == 9);
        CHECK(dec.tell() == bytes.end());

        for (const auto *hex : {"a10380", "a1039fff"}) {
            const auto empty = to_bytes(hex);
            REQUIRE(make_decoder<codec::cwt>(empty)(view));
            const auto &audience = require_optional(view.audience);
            CHECK(std::get<std::vector<std::string_view>>(audience).empty());
        }
    }

    TEST_CASE("cwt audience views preserve their destination on malformed input") {
        for (const auto *hex : {"a103826576616c696401", "a1039f6161", "a103817f61616162ff"}) {
            CAPTURE(hex);
            const auto  bytes = to_bytes(hex);
            claims_view view{.issuer     = "retained",
                             .subject    = std::nullopt,
                             .audience   = std::string_view{"unchanged"},
                             .expiration = std::nullopt,
                             .not_before = std::nullopt,
                             .issued_at  = std::nullopt,
                             .cwt_id     = std::nullopt};
            const auto  result = make_decoder<codec::cwt>(bytes)(view);
            REQUIRE_FALSE(result);
            CHECK(view.issuer == "retained");
            REQUIRE(view.audience);
            CHECK(*view.audience == audience_view{std::string_view{"unchanged"}});
        }
        const auto fragmented = to_bytes("a103817f61616162ff");
        claims_set owned;
        REQUIRE(make_decoder<codec::cwt>(fragmented)(owned));
        const auto &audience = require_optional(owned.audience);
        CHECK(std::get<std::vector<std::string>>(audience) == std::vector<std::string>{"ab"});
    }
}
