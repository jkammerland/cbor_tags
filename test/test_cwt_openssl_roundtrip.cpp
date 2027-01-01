#include "cwt_openssl_test_support.h"
#include "require_optional.h"

#include <algorithm>
#include <array>
#include <sstream>

#if CBOR_TAGS_TEST_HAS_CWT_OPENSSL
#include <cbor_tags/cwt/openssl_keys.h>
#include <openssl/err.h>
#endif

using namespace cwt_test;

TEST_SUITE("roundtrip/cwt") {

#if CBOR_TAGS_TEST_HAS_CWT_OPENSSL
    TEST_CASE("cryptographically valid algless Sign1 requires an explicit implicit profile") {
        auto       key = make_p256_key();
        cose_sign1 message{.protected_header = {},
                           .unprotected      = {},
                           .payload          = std::vector<std::byte>{std::byte{1}, std::byte{2}},
                           .signature        = {}};

        // Profiles that omit alg issue signatures through the low-level input/backend API.
        auto input = make_sign1_tbs(message);
        REQUIRE(input);
        auto signature = crypto_esp256_backend::sign(key.get(), cbor::tags::cwt::detail::signature_parts(*input));
        REQUIRE(signature);
        message.signature = std::move(*signature);
        REQUIRE(crypto_esp256_backend::verify(key.get(), cbor::tags::cwt::detail::signature_parts(*input), message.signature));
        CHECK_FALSE(verify_sign1<crypto_esp256_backend>(key.get(), message));
        REQUIRE(verify_sign1<crypto_esp256_backend>(key.get(), message, implicit_algorithm_profile));

        std::vector<std::byte> encoded;
        REQUIRE(make_encoder<codec::cwt>(encoded)(message));

        cose_sign1_view view;
        REQUIRE(make_decoder<codec::cwt>(encoded)(view));
        CHECK_FALSE(verify_sign1<crypto_esp256_backend>(key.get(), view));
        REQUIRE(verify_sign1<crypto_esp256_backend>(key.get(), view, implicit_algorithm_profile));

        message.payload->front() ^= std::byte{1};
        CHECK_FALSE(verify_sign1<crypto_esp256_backend>(key.get(), message, implicit_algorithm_profile));
    }

    TEST_CASE("CWT crypto backend signs and verifies COSE Sign1 ESP256") {
        auto key = make_p256_key();

        const std::vector<std::byte> payload{std::byte{0xA1}, std::byte{0x01}, std::byte{0x02}};
        auto                         message = sign1<crypto_esp256_backend>(
            key.get(), header_map{.alg = std::nullopt, .kid = std::vector<std::byte>{std::byte{0x01}, std::byte{0x02}}, .crit = {}}, {},
            payload);

        REQUIRE(message);
        CHECK_EQ(message->signature.size(), 64U);
        auto protected_header = decode_protected_header(message->protected_header);
        REQUIRE(protected_header);
        CHECK(protected_header->alg == algorithm::esp256);
        CHECK_FALSE(verify_sign1<openssl_es256_verifier>(key.get(), *message));
        REQUIRE(verify_sign1<crypto_esp256_backend>(key.get(), *message));

        auto &embedded = require_optional(message->payload);
        REQUIRE_EQ(embedded, payload);
        embedded.front()     = std::byte{0xA2};
        auto verify_tampered = verify_sign1<crypto_esp256_backend>(key.get(), *message);
        REQUIRE_FALSE(verify_tampered);
        CHECK_EQ(verify_tampered.error(), status_code::error);
    }
#endif

#if CBOR_TAGS_TEST_HAS_CWT_OPENSSL
    TEST_CASE("CWT crypto backend signs and verifies COSE Sign ESP256") {
        auto key = make_p256_key();

        const std::vector<std::byte> payload{std::byte{0xA1}, std::byte{0x01}, std::byte{0x02}};
        auto                         message = sign<crypto_esp256_backend>(
            key.get(), {}, {}, payload,
            header_map{.alg = std::nullopt, .kid = std::vector<std::byte>{std::byte{0x01}, std::byte{0x02}}, .crit = {}});

        REQUIRE(message);
        REQUIRE_EQ(message->signatures.size(), 1U);
        CHECK_EQ(message->signatures.front().signature.size(), 64U);
        REQUIRE(verify_sign<crypto_esp256_backend>(key.get(), *message));

        auto &embedded = require_optional(message->payload);
        REQUIRE_EQ(embedded, payload);
        embedded.front()     = std::byte{0xA2};
        auto verify_tampered = verify_sign<crypto_esp256_backend>(key.get(), *message);
        REQUIRE_FALSE(verify_tampered);
        CHECK_EQ(verify_tampered.error(), status_code::error);
    }
#endif

#if CBOR_TAGS_TEST_HAS_CWT_OPENSSL
    TEST_CASE("CWT OpenSSL ESP256 backend rejects incompatible key types and curves") {
        auto p256      = make_p256_key();
        auto secp256k1 = make_ec_key(NID_secp256k1);
        auto rsa       = make_rsa_key();

        const std::vector<std::byte> payload{std::byte{0x01}};
        auto                         message = sign1<crypto_esp256_backend>(p256.get(), {}, {}, payload);
        REQUIRE(message);
        REQUIRE(verify_sign1<crypto_esp256_backend>(p256.get(), *message));

        for (auto *incompatible_key : {secp256k1.get(), rsa.get()}) {
            auto sign_result = sign1<crypto_esp256_backend>(incompatible_key, {}, {}, payload);
            REQUIRE_FALSE(sign_result);
            CHECK_EQ(sign_result.error(), status_code::error);

            auto verify_result = verify_sign1<crypto_esp256_backend>(incompatible_key, *message);
            REQUIRE_FALSE(verify_result);
            CHECK_EQ(verify_result.error(), status_code::error);
        }
    }
#endif

#if CBOR_TAGS_TEST_HAS_CWT_OPENSSL
    TEST_CASE("real esp256 verification accepts decoded sign1 and sign views") {
        auto                         key = make_p256_key();
        const std::vector<std::byte> payload{std::byte{1}, std::byte{2}, std::byte{3}};
        const std::vector<std::byte> aad{std::byte{4}};
        auto                         single = sign1<crypto_esp256_backend>(key.get(), {}, {}, payload, aad);
        REQUIRE(single);

        std::vector<std::byte> encoded;
        REQUIRE(make_encoder<codec::cwt>(encoded)(*single));

        cose_sign1_view view;
        REQUIRE(make_decoder<codec::cwt>(encoded)(view));
        REQUIRE(verify_sign1<crypto_esp256_backend>(key.get(), view, aad));

        // Mutate the original buffer to prove that verification still reads the borrowed bytes.
        const auto &embedded = require_optional(view.payload);
        const auto  first    = std::ranges::find_if(encoded, [&](const std::byte &b) { return &b == embedded.data(); });
        REQUIRE(first != encoded.end());
        REQUIRE(std::ranges::equal(embedded, payload));
        *first ^= std::byte{1};
        CHECK_FALSE(verify_sign1<crypto_esp256_backend>(key.get(), view, aad));

        auto multiple = sign<crypto_esp256_backend>(key.get(), {}, {}, payload, {}, {}, aad);
        REQUIRE(multiple);
        REQUIRE(add_signature<crypto_esp256_backend>(key.get(), *multiple, {}, {}, aad));

        std::vector<std::byte> multi_bytes;
        REQUIRE(make_encoder<codec::cwt>(multi_bytes)(*multiple));

        cose_sign_view multi_view;
        REQUIRE(make_decoder<codec::cwt>(multi_bytes)(multi_view));
        REQUIRE(multi_view.signatures.size() == 2);
        REQUIRE(verify_sign<crypto_esp256_backend>(key.get(), multi_view, aad));
        REQUIRE(verify_sign<crypto_esp256_backend>(key.get(), multi_view, std::size_t{1}, aad));
        REQUIRE(verify_signature<crypto_esp256_backend>(key.get(), multi_view, multiple->signatures[0], aad));
        multi_view.payload.reset();
        CHECK_FALSE(verify_sign<crypto_esp256_backend>(key.get(), multi_view, aad));
        REQUIRE(verify_sign<crypto_esp256_backend>(key.get(), multi_view, aad, std::span<const std::byte>{payload}));
        view.payload.reset();
        REQUIRE(verify_sign1<crypto_esp256_backend>(key.get(), view, aad, std::span<const std::byte>{payload}));
    }
#endif

} // TEST_SUITE("roundtrip/cwt")

#if CBOR_TAGS_TEST_HAS_CWT_OPENSSL
TEST_SUITE("roundtrip/cwt") {
    TEST_CASE("openssl diagnostics preserve a caller's error mark") {
        auto                         key = make_p256_key();
        const std::vector<std::byte> payload{std::byte{0x01}};
        auto                         message = sign1<crypto_esp256_backend>(key.get(), {}, {}, payload);
        REQUIRE(message);

        // One bit of r: still two numbers of the right size, not this signature
        message->signature.front() ^= std::byte{0x01};

        // A point that is not on P-256
        cwt::ec2_public_key off_curve;
        off_curve.x.assign(32, std::byte{0xff});
        off_curve.y = std::vector<std::byte>(32, std::byte{0xff});

        SUBCASE("an empty queue stays empty") {
            ERR_clear_error();

            CHECK_FALSE(verify_sign1<crypto_esp256_backend>(key.get(), *message));
            CHECK(ERR_peek_error() == 0UL);

            CHECK_FALSE(cwt::import_p256_public_key(off_curve));
            CHECK(ERR_peek_error() == 0UL);
        }

        SUBCASE("a caller's entry and its mark survive") {
            ERR_clear_error();
#if OPENSSL_VERSION_NUMBER >= 0x30000000L && !defined(LIBRESSL_VERSION_NUMBER)
            ERR_raise(ERR_LIB_USER, 1);
#else
            ERR_put_error(ERR_LIB_USER, 0, 1, __FILE__, __LINE__);
#endif
            const auto queued = ERR_peek_error();
            REQUIRE(ERR_set_mark() == 1);

            CHECK_FALSE(verify_sign1<crypto_esp256_backend>(key.get(), *message));
            CHECK_FALSE(cwt::import_p256_public_key(off_curve));

#if OPENSSL_VERSION_NUMBER >= 0x30000000L && !defined(LIBRESSL_VERSION_NUMBER)
            // Counted marks also allow the backend to clean up its own entries.
            CHECK(ERR_peek_last_error() == queued);
#else
            CHECK(ERR_peek_error() == queued);
#endif
            CHECK(ERR_pop_to_mark() == 1);
            const auto entry = ERR_get_error();
            CHECK(ERR_GET_LIB(entry) == ERR_LIB_USER);
            CHECK(ERR_GET_REASON(entry) == 1);
            CHECK(ERR_peek_error() == 0UL);
        }
    }

    TEST_CASE("openssl consumes single pass signature input") {
        auto                                            key = make_p256_key();
        const std::vector<std::byte>                    bytes(1024, std::byte{7});
        const std::array<std::span<const std::byte>, 4> spans{std::span<const std::byte>{}, std::span<const std::byte>{bytes}.first(33),
                                                              std::span<const std::byte>{bytes}.subspan(33), std::span<const std::byte>{}};
        std::istringstream                              order{"0 1 2 3"};
        auto parts = std::ranges::istream_view<std::size_t>(order) | std::views::transform([&](std::size_t index) { return spans[index]; });
        static_assert(!std::ranges::forward_range<decltype(parts)>);

        auto signature = crypto_esp256_backend::sign(key.get(), parts);
        REQUIRE(signature);
        const std::array contiguous{std::span<const std::byte>{bytes}};
        REQUIRE(crypto_esp256_backend::verify(key.get(), contiguous, *signature));

        std::istringstream verification_order{"0 1 2 3"};
        auto               verification_parts = std::ranges::istream_view<std::size_t>(verification_order) |
                                                std::views::transform([&](std::size_t index) { return spans[index]; });
        REQUIRE(crypto_esp256_backend::verify(key.get(), verification_parts, *signature));
    }
}
#endif
