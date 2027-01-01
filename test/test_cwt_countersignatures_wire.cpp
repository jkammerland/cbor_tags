#include "cwt_openssl_test_support.h"

#include <cbor_tags/cwt/countersignatures.h>
#include <list>

namespace {

// Remembers what it was asked to sign. Its signature is the one byte 51
struct recording_es256_backend {
    static constexpr algorithm           algorithm_id = algorithm::es256;
    static inline std::vector<std::byte> signed_bytes;

    template <std::ranges::input_range Parts> static void record(Parts &&parts) {
        signed_bytes.clear();
        for (const auto &part : parts) {
            signed_bytes.insert(signed_bytes.end(), part.begin(), part.end());
        }
    }

    template <std::ranges::input_range Parts> static expected<std::vector<std::byte>, status_code> sign(void *, Parts &&parts) {
        record(parts);
        return std::vector<std::byte>{std::byte{0x51}};
    }

    template <std::ranges::input_range Parts>
    static expected<std::size_t, status_code> sign(void *, Parts &&parts, std::span<std::byte> output) {
        record(parts);
        if (output.empty()) {
            return cbor::tags::unexpected<status_code>{status_code::error};
        }
        output.front() = std::byte{0x51};
        return std::size_t{1};
    }
};

// [context, target protected, AAD, payload, [signature]] for an empty protected header
std::vector<std::byte> countersignature0_input(std::byte aad, std::byte payload, std::byte signature) {
    std::vector<std::byte> expected{std::byte{0x85}, std::byte{0x73}};
    for (char c : std::string_view{"CounterSignature0V2"}) {
        expected.push_back(std::byte(c));
    }
    expected.insert(expected.end(),
                    {std::byte{0x40}, std::byte{0x41}, aad, std::byte{0x41}, payload, std::byte{0x81}, std::byte{0x41}, signature});
    return expected;
}

} // namespace

TEST_SUITE("cbor_wire/cwt/countersignatures") {
    TEST_CASE("an abbreviated countersignature keeps AAD and caller storage apart") {
        // Detached, so the payload is an argument of its own
        cose_sign1             target{.protected_header = {}, .unprotected = {}, .payload = std::nullopt, .signature = {std::byte{0x02}}};
        std::vector<std::byte> aad{std::byte{0x03}};
        std::vector<std::byte> payload{std::byte{0x01}};

        SUBCASE("a container that is not written to is the AAD") {
            auto signature = countersign0<recording_es256_backend>(nullptr, target, std::as_const(aad), payload);
            static_assert(std::same_as<decltype(signature), expected<std::vector<std::byte>, status_code>>);

            REQUIRE(signature);
            CHECK(*signature == std::vector<std::byte>{std::byte{0x51}});
            CHECK(aad == std::vector<std::byte>{std::byte{0x03}});
            CHECK(recording_es256_backend::signed_bytes == countersignature0_input(std::byte{0x03}, std::byte{0x01}, std::byte{0x02}));
        }

        SUBCASE("a std::span<std::byte> is storage for the signature") {
            std::array<std::byte, 4> storage{};

            auto written = countersign0<recording_es256_backend>(nullptr, target, std::span<std::byte>{storage}, aad, payload);
            static_assert(std::same_as<decltype(written), expected<std::size_t, status_code>>);

            REQUIRE(written);
            CHECK(*written == 1);
            CHECK(storage.front() == std::byte{0x51});
            CHECK(aad == std::vector<std::byte>{std::byte{0x03}});
            CHECK(recording_es256_backend::signed_bytes == countersignature0_input(std::byte{0x03}, std::byte{0x01}, std::byte{0x02}));
        }
    }

    TEST_CASE("countersignature signature input includes independent framing and original signature") {
        cose_sign1       target{.protected_header = {std::byte{0xa0}},
                                .unprotected      = {},
                                .payload          = std::vector<std::byte>{std::byte{0x01}},
                                .signature        = {std::byte{0x02}}};
        cose_signature   countersignature{.protected_header = {std::byte{0xa0}}, .unprotected = {}, .signature = {}};
        const std::array aad{std::byte{0x03}};
        auto             input = make_countersign_tbs(target, countersignature, aad);
        REQUIRE(input);

        // [context, target protected, countersignature protected, AAD, payload, [signature]].
        std::vector<std::byte> expected{std::byte{0x86}, std::byte{0x72}};
        for (char c : std::string_view{"CounterSignatureV2"}) {
            expected.push_back(std::byte(c));
        }
        const std::vector<std::byte> suffix{std::byte{0x41}, std::byte{0xa0}, std::byte{0x41}, std::byte{0xa0},
                                            std::byte{0x41}, std::byte{0x03}, std::byte{0x41}, std::byte{0x01},
                                            std::byte{0x81}, std::byte{0x41}, std::byte{0x02}};
        expected.insert(expected.end(), suffix.begin(), suffix.end());
        CHECK(input->flatten() == expected);

        bool original_signature_borrowed = false;
        for (const auto &part : *input) {
            original_signature_borrowed |= part.is_borrowed() && part.bytes().data() == target.signature.data();
        }
        CHECK(original_signature_borrowed);
    }

    TEST_CASE("signature target uses the original context and no additional fields") {
        cose_signature target{.protected_header = {}, .unprotected = {}, .signature = {std::byte{0x02}}};
        auto           input = make_countersign0_tbs(target);
        REQUIRE(input);

        std::vector<std::byte> expected{std::byte{0x84}, std::byte{0x71}};
        for (char c : std::string_view{"CounterSignature0"}) {
            expected.push_back(std::byte(c));
        }
        expected.insert(expected.end(), {std::byte{0x40}, std::byte{0x40}, std::byte{0x41}, std::byte{0x02}});
        CHECK(input->flatten() == expected);
    }

    TEST_CASE("full countersignature collections accept singleton and list and reject empty or malformed arrays") {
        const std::vector<std::vector<std::byte>> valid{
            {std::byte{0x83}, std::byte{0x40}, std::byte{0xa0}, std::byte{0x41}, std::byte{0x01}},
            {std::byte{0x81}, std::byte{0x83}, std::byte{0x40}, std::byte{0xa0}, std::byte{0x41}, std::byte{0x01}},
            {std::byte{0x9f}, std::byte{0x40}, std::byte{0xa0}, std::byte{0x41}, std::byte{0x01}, std::byte{0xff}}};
        for (auto bytes : valid) {
            countersignature_collection<cose_signature> result;
            REQUIRE(make_decoder<codec::cwt>(bytes)(result));
            REQUIRE(result.signatures.size() == 1);
            CHECK(result.signatures.front().signature == std::vector<std::byte>{std::byte{1}});
        }

        const std::vector<std::vector<std::byte>> invalid{
            {std::byte{0x80}},
            {std::byte{0x9f}, std::byte{0xff}},
            {std::byte{0x82}, std::byte{0x40}, std::byte{0xa0}},
            {std::byte{0x83}, std::byte{0x40}, std::byte{0xa0}},
            {std::byte{0x84}, std::byte{0x40}, std::byte{0xa0}, std::byte{0x40}, std::byte{0x00}}};
        for (auto bytes : invalid) {
            countersignature_collection<cose_signature> result;
            CHECK_FALSE(make_decoder<codec::cwt>(bytes)(result));
        }

        countersignature_collection<cose_signature, true> legacy;
        auto                                              bytes = valid.front();
        REQUIRE(make_decoder<codec::cwt>(bytes)(legacy));

        std::vector<std::byte> legacy_bytes;
        const auto             legacy_result = make_encoder<codec::cwt>(legacy_bytes)(legacy);
        REQUIRE_FALSE(legacy_result);
        CHECK_EQ(legacy_result.error(), status_code::error);

        std::vector<std::byte> empty_bytes;
        const auto             empty_result = make_encoder<codec::cwt>(empty_bytes)(countersignature_collection<cose_signature>{});
        REQUIRE_FALSE(empty_result);
        CHECK_EQ(empty_result.error(), status_code::error);
    }

    TEST_CASE("countersignature collections decode once from unsized noncontiguous input") {
        std::list<std::byte> bytes{std::byte{0x83}, std::byte{0x40}, std::byte{0xa0}, std::byte{0x41}, std::byte{0x01}};
        std::ranges::subrange<decltype(bytes.cbegin()), decltype(bytes.cend()), std::ranges::subrange_kind::unsized> input{bytes.cbegin(),
                                                                                                                           bytes.cend()};
        static_assert(!std::ranges::sized_range<decltype(input)>);
        countersignature_collection<cose_signature> owned;
        auto                                        decoder = make_decoder<codec::cwt>(input);
        REQUIRE(decoder(owned));
        CHECK(decoder.tell() == bytes.end());
        CHECK(owned.signatures.front().signature == std::vector<std::byte>{std::byte{1}});

        countersignature_collection<cose_signature_view> borrowed;
        auto                                             unavailable = make_decoder<codec::cwt>(input)(borrowed);
        REQUIRE_FALSE(unavailable);
        CHECK(unavailable.error() == status_code::contiguous_view_on_non_contiguous_data);
    }

    TEST_CASE("direct countersignature dispatch returns incomplete for a truncated byte-string length") {
        std::vector<std::byte>                      bytes{std::byte{0x83}, std::byte{0x58}};
        countersignature_collection<cose_signature> result;
        auto                                        decoder = make_decoder<codec::cwt>(bytes);
        auto                                        status  = status_code::success;
        CHECK_NOTHROW(status = decoder.decode(result));
        CHECK(status == status_code::incomplete);
        CHECK(decoder.tell() == bytes.end());
        CHECK(result.signatures.empty());
    }

    TEST_CASE("standalone countersignature uses tag nineteen") {
        auto wrapped = as_countersignature(cose_signature{});

        std::vector<std::byte> bytes;
        REQUIRE(make_encoder<codec::cwt>(bytes)(wrapped));
        const std::vector<std::byte> expected{std::byte{0xd3}, std::byte{0x83}, std::byte{0x40}, std::byte{0xa0}, std::byte{0x40}};
        CHECK(bytes == expected);
    }
#if CBOR_TAGS_TEST_HAS_CWT_OPENSSL
    TEST_CASE("legacy full verification is explicit and preserves its historical sign1 coverage") {
        auto           key = cwt_test::make_p256_key();
        cose_sign1     target{.protected_header = {},
                              .unprotected      = {},
                              .payload          = std::vector<std::byte>{std::byte{1}},
                              .signature        = {std::byte{2}}};
        cose_signature countersignature{.protected_header = {std::byte{0xa1}, std::byte{1}, std::byte{0x28}},
                                        .unprotected      = {},
                                        .signature        = {}};

        std::vector<std::byte> input{std::byte{0x85}, std::byte{0x70}};
        for (char c : std::string_view{"CounterSignature"}) {
            input.push_back(std::byte(c));
        }
        input.insert(input.end(), {std::byte{0x40}, std::byte{0x43}, std::byte{0xa1}, std::byte{1}, std::byte{0x28}, std::byte{0x40},
                                   std::byte{0x41}, std::byte{1}});
        const std::array parts{std::span<const std::byte>{input}};
        auto             signature = openssl_esp256_backend::sign(key.get(), parts);
        REQUIRE(signature);
        countersignature.signature = *signature;

        REQUIRE(verify_legacy_countersignature<openssl_esp256_backend>(key.get(), target, countersignature));
        CHECK_FALSE(verify_countersignature<openssl_esp256_backend>(key.get(), target, countersignature));
        target.signature.front() ^= std::byte{1};
        CHECK(verify_legacy_countersignature<openssl_esp256_backend>(key.get(), target, countersignature));
    }
#endif
}
