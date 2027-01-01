#include "cwt_test_support.h"
#include "require_optional.h"

#include <exception>
#include <new>

namespace {
template <typename Encoder, typename Exception> struct failing_header_codec {
    void encode(std::nullptr_t) = delete;

  private:
    friend Encoder;
    failing_header_codec() { throw Exception{}; }
};

template <typename Encoder> using allocation_failure = failing_header_codec<Encoder, std::bad_alloc>;
template <typename Encoder> using other_failure      = failing_header_codec<Encoder, std::exception>;
} // namespace

TEST_SUITE("roundtrip/cwt") {

    TEST_CASE("CWT registered claims roundtrip typed values") {
        claims_set claims{
            .issuer     = "coap://as.example.com",
            .subject    = "erikw",
            .audience   = "coap://light.example.com",
            .expiration = std::int64_t{1444064944},
            .not_before = std::int64_t{1443944944},
            .issued_at  = std::int64_t{1443944944},
            .cwt_id     = std::vector<std::byte>{std::byte{0x0b}, std::byte{0x71}},
        };

        std::vector<std::byte> encoded;
        auto                   enc = make_encoder<codec::cwt>(encoded);
        REQUIRE(enc(claims));

        claims_set decoded;
        auto       dec = make_decoder<codec::cwt>(encoded);
        REQUIRE(dec(decoded));
        CHECK_EQ(decoded.issuer, claims.issuer);
        CHECK_EQ(decoded.subject, claims.subject);
        CHECK_EQ(decoded.audience, claims.audience);
        CHECK_EQ(decoded.expiration, claims.expiration);
        CHECK_EQ(decoded.not_before, claims.not_before);
        CHECK_EQ(decoded.issued_at, claims.issued_at);
        CHECK_EQ(decoded.cwt_id, claims.cwt_id);
    }

    TEST_CASE("CWT NumericDate encoding rejects non-finite typed values") {
        for (const auto value : {std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
                                 std::numeric_limits<double>::quiet_NaN()}) {
            claims_set claims;
            claims.expiration = value;

            std::vector<std::byte> output;
            auto                   result = make_encoder<codec::cwt>(output)(claims);
            REQUIRE_FALSE(result);
            CHECK_EQ(result.error(), status_code::error);
            CHECK(output.empty());
        }
    }

    TEST_CASE("COSE typed header rejects an absent critical target") {
        SUBCASE("typed header omits a critical target") {
            auto encoded = encode_protected_header(header_map{.alg = std::nullopt, .kid = std::nullopt, .crit = {integer{1}}});
            REQUIRE_FALSE(encoded);
            CHECK_EQ(encoded.error(), status_code::error);
        }
    }

    TEST_CASE("COSE decoders atomically replace signing state") {
        SUBCASE("cose_signature and cose_sign replace preseeded containers") {
            const cose_signature signature_source{};

            std::vector<std::byte> signature_bytes;
            REQUIRE(make_encoder<codec::cwt>(signature_bytes)(signature_source));

            cose_signature decoded_signature{
                .protected_header = std::vector<std::byte>{std::byte{0x10}},
                .unprotected      = header_map{.alg = std::nullopt, .kid = std::vector<std::byte>{std::byte{0x11}}, .crit = {}},
                .signature        = std::vector<std::byte>{std::byte{0x12}},
            };
            REQUIRE(make_decoder<codec::cwt>(signature_bytes)(decoded_signature));
            CHECK(decoded_signature.protected_header.empty());
            CHECK(decoded_signature.unprotected.empty());
            CHECK(decoded_signature.signature.empty());

            const cose_sign source{
                .protected_header = {},
                .unprotected      = {},
                .payload          = std::vector<std::byte>{std::byte{0x21}},
                .signatures       = {signature_source},
            };

            std::vector<std::byte> sign_bytes;
            REQUIRE(make_encoder<codec::cwt>(sign_bytes)(source));

            cose_sign decoded_sign{
                .protected_header = std::vector<std::byte>{std::byte{0x22}},
                .unprotected      = header_map{.alg = std::nullopt, .kid = std::vector<std::byte>{std::byte{0x23}}, .crit = {}},
                .payload          = std::vector<std::byte>{std::byte{0x24}},
                .signatures       = {cose_signature{
                    .protected_header = std::vector<std::byte>{std::byte{0x25}},
                    .unprotected      = header_map{.alg = std::nullopt, .kid = std::vector<std::byte>{std::byte{0x26}}, .crit = {}},
                    .signature        = std::vector<std::byte>{std::byte{0x27}},
                }},
            };
            REQUIRE(make_decoder<codec::cwt>(sign_bytes)(decoded_sign));
            CHECK(decoded_sign.protected_header.empty());
            CHECK(decoded_sign.unprotected.empty());
            CHECK_EQ(decoded_sign.payload, source.payload);
            REQUIRE_EQ(decoded_sign.signatures.size(), 1U);
            CHECK(decoded_sign.signatures.front().protected_header.empty());
            CHECK(decoded_sign.signatures.front().unprotected.empty());
            CHECK(decoded_sign.signatures.front().signature.empty());
        }

        SUBCASE("cose_sign1 clears authentication bytes absent from the new message") {
            const std::vector<std::byte> payload{std::byte{0x31}};
            cose_sign1                   decoded{.protected_header = std::vector<std::byte>{std::byte{0x30}},
                                                 .unprotected      = {},
                                                 .payload          = payload,
                                                 .signature        = std::vector<std::byte>{std::byte{0x01}}};
            decoded.unprotected.kid = std::vector<std::byte>{std::byte{0x32}};

            const cose_sign1 source{
                .protected_header = {},
                .unprotected      = {},
                .payload          = payload,
                .signature        = {},
            };

            std::vector<std::byte> encoded;
            REQUIRE(make_encoder<codec::cwt>(encoded)(source));
            REQUIRE(make_decoder<codec::cwt>(encoded)(decoded));

            CHECK(decoded.protected_header.empty());
            CHECK(decoded.unprotected.empty());
            CHECK_EQ(decoded.payload, source.payload);
            CHECK(decoded.signature.empty());
        }

        SUBCASE("sig_structure switches cleanly between four and five element forms") {
            const sig_structure five{
                .context        = "Signature",
                .body_protected = std::vector<std::byte>{std::byte{0x61}},
                .sign_protected = std::vector<std::byte>{std::byte{0x62}},
                .external_aad   = std::vector<std::byte>{std::byte{0x63}},
                .payload        = std::vector<std::byte>{std::byte{0x64}},
            };

            std::vector<std::byte> five_bytes;
            REQUIRE(make_encoder<codec::cwt>(five_bytes)(five));

            sig_structure decoded{
                .context        = "old",
                .body_protected = std::vector<std::byte>{std::byte{0x71}},
                .sign_protected = std::vector<std::byte>{std::byte{0x72}},
                .external_aad   = std::vector<std::byte>{std::byte{0x73}},
                .payload        = std::vector<std::byte>{std::byte{0x74}},
            };
            REQUIRE(make_decoder<codec::cwt>(five_bytes)(decoded));
            CHECK_EQ(decoded.context, five.context);
            CHECK_EQ(decoded.body_protected, five.body_protected);
            CHECK_EQ(decoded.sign_protected, five.sign_protected);
            CHECK_EQ(decoded.external_aad, five.external_aad);
            CHECK_EQ(decoded.payload, five.payload);

            const sig_structure four{
                .context        = "Signature1",
                .body_protected = std::vector<std::byte>{std::byte{0x81}},
                .sign_protected = std::nullopt,
                .external_aad   = std::vector<std::byte>{std::byte{0x82}},
                .payload        = std::vector<std::byte>{std::byte{0x83}},
            };

            std::vector<std::byte> four_bytes;
            REQUIRE(make_encoder<codec::cwt>(four_bytes)(four));
            REQUIRE(make_decoder<codec::cwt>(four_bytes)(decoded));
            CHECK_EQ(decoded.context, four.context);
            CHECK_EQ(decoded.body_protected, four.body_protected);
            CHECK_FALSE(decoded.sign_protected);
            CHECK_EQ(decoded.external_aad, four.external_aad);
            CHECK_EQ(decoded.payload, four.payload);
        }
    }

    TEST_CASE("COSE Sign encoding requires at least one signature") {
        cose_sign empty{
            .protected_header = {},
            .unprotected      = {},
            .payload          = std::vector<std::byte>{std::byte{0x01}},
            .signatures       = {},
        };
        std::vector<std::byte> encoded;
        auto                   encode_result = make_encoder<codec::cwt>(encoded)(empty);
        REQUIRE_FALSE(encode_result);
        CHECK_EQ(encode_result.error(), status_code::unexpected_group_size);
        CHECK(encoded.empty());
    }

    TEST_CASE("COSE protected headers report codec construction failures") {
        const header_map header{.alg = algorithm::es256};
        const auto       allocation = encode_protected_header<allocation_failure>(header);
        REQUIRE_FALSE(allocation);
        CHECK_EQ(allocation.error(), status_code::out_of_memory);

        const auto other = encode_protected_header<other_failure>(header);
        REQUIRE_FALSE(other);
        CHECK_EQ(other.error(), status_code::error);
    }

    TEST_CASE("COSE protected headers roundtrip supported critical labels") {
        header_map input{
            .alg  = algorithm::es256,
            .kid  = std::vector<std::byte>{std::byte{0x01}},
            .crit = {integer{1}, integer{4}},
        };

        auto encoded = encode_protected_header(input);
        REQUIRE(encoded);

        auto decoded = decode_protected_header(*encoded);
        REQUIRE(decoded);
        CHECK_EQ(decoded->alg, input.alg);
        CHECK_EQ(decoded->kid, input.kid);
        CHECK(decoded->crit == input.crit);
    }

    TEST_CASE("COSE signing structs decode from arrays and CWT tagged wrappers") {
        const auto sign1_protected = encode_protected_header(header_map{.alg = algorithm::es256, .kid = std::nullopt, .crit = {}});
        REQUIRE(sign1_protected);
        cose_sign1 sign1_message{
            .protected_header = *sign1_protected,
            .unprotected      = header_map{.alg = std::nullopt, .kid = std::vector<std::byte>{std::byte{0x01}}, .crit = {}},
            .payload          = std::vector<std::byte>{std::byte{0x01}, std::byte{0x02}},
            .signature        = std::vector<std::byte>(64, std::byte{0xA5}),
        };

        std::vector<std::byte> encoded_sign1;
        auto                   sign1_enc = make_encoder<codec::cwt>(encoded_sign1);
        REQUIRE(sign1_enc(as_cwt(as_cose_sign1(sign1_message))));

        cose_sign1 decoded_sign1;
        auto       sign1_decoded_tag = make_tag_pair(cose_sign1_tag{}, decoded_sign1);
        auto       sign1_decoded_cwt = make_tag_pair(cwt_tag{}, sign1_decoded_tag);
        auto       sign1_dec         = make_decoder<codec::cwt>(encoded_sign1);
        REQUIRE(sign1_dec(sign1_decoded_cwt));
        CHECK_EQ(decoded_sign1.protected_header, sign1_message.protected_header);
        CHECK_EQ(decoded_sign1.unprotected.kid, sign1_message.unprotected.kid);
        CHECK_EQ(decoded_sign1.payload, sign1_message.payload);
        CHECK_EQ(decoded_sign1.signature, sign1_message.signature);

        const auto signature_protected =
            encode_protected_header(header_map{.alg = std::nullopt, .kid = std::vector<std::byte>{std::byte{0x02}}, .crit = {}});
        REQUIRE(signature_protected);
        cose_signature signature{
            .protected_header = *signature_protected,
            .unprotected      = {},
            .signature        = std::vector<std::byte>(64, std::byte{0x5A}),
        };

        std::vector<std::byte> encoded_signature;
        auto                   signature_enc = make_encoder<codec::cwt>(encoded_signature);
        REQUIRE(signature_enc(signature));

        cose_signature decoded_signature;
        auto           signature_dec = make_decoder<codec::cwt>(encoded_signature);
        REQUIRE(signature_dec(decoded_signature));
        CHECK_EQ(decoded_signature.protected_header, signature.protected_header);
        CHECK_EQ(decoded_signature.unprotected.kid, signature.unprotected.kid);
        CHECK_EQ(decoded_signature.signature, signature.signature);

        cose_sign sign_message{
            .protected_header = *sign1_protected,
            .unprotected      = {},
            .payload          = std::vector<std::byte>{std::byte{0x03}, std::byte{0x04}},
            .signatures       = {signature},
        };

        std::vector<std::byte> encoded_sign;
        auto                   sign_enc = make_encoder<codec::cwt>(encoded_sign);
        REQUIRE(sign_enc(as_cwt(as_cose_sign(sign_message))));

        cose_sign decoded_sign;
        auto      sign_decoded_tag = make_tag_pair(cose_sign_tag{}, decoded_sign);
        auto      sign_decoded_cwt = make_tag_pair(cwt_tag{}, sign_decoded_tag);
        auto      sign_dec         = make_decoder<codec::cwt>(encoded_sign);
        REQUIRE(sign_dec(sign_decoded_cwt));
        CHECK_EQ(decoded_sign.protected_header, sign_message.protected_header);
        CHECK_EQ(decoded_sign.payload, sign_message.payload);
        REQUIRE_EQ(decoded_sign.signatures.size(), 1U);
        CHECK_EQ(decoded_sign.signatures.front().protected_header, signature.protected_header);
        CHECK_EQ(decoded_sign.signatures.front().signature, signature.signature);
    }

    TEST_CASE("CWT claims roundtrip array-valued audience") {
        claims_set claims;
        claims.audience = std::vector<std::string>{"coap://light.example.com", "coap://sensor.example.com"};

        std::vector<std::byte> encoded;
        auto                   enc = make_encoder<codec::cwt>(encoded);
        REQUIRE(enc(claims));

        claims_set decoded;
        auto       dec = make_decoder<codec::cwt>(encoded);
        REQUIRE(dec(decoded));
        const auto &audience = require_optional(decoded.audience);
        REQUIRE(std::holds_alternative<std::vector<std::string>>(audience));
        CHECK_EQ(std::get<std::vector<std::string>>(audience), std::get<std::vector<std::string>>(*claims.audience));
    }

    TEST_CASE("CWT claims roundtrip an empty audience array") {
        claims_set claims;
        claims.audience = std::vector<std::string>{};

        std::vector<std::byte> encoded;
        auto                   enc = make_encoder<codec::cwt>(encoded);
        REQUIRE(enc(claims));

        claims_set decoded;
        REQUIRE(make_decoder<codec::cwt>(encoded)(decoded));
        const auto &audience = require_optional(decoded.audience);
        REQUIRE(std::holds_alternative<std::vector<std::string>>(audience));
        CHECK(std::get<std::vector<std::string>>(audience).empty());
    }

} // TEST_SUITE("roundtrip/cwt")
