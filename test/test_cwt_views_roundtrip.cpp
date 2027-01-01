#include "cwt_test_support.h"
#include "require_optional.h"

#include <algorithm>
#include <cbor_tags/codec/unique_ptr.h>

namespace {
template <typename T>
concept CanProject = requires(T &&value) { as_view(std::forward<T>(value)); };
static_assert(CanProject<claims_set &> && CanProject<const claims_set &>);
static_assert(!CanProject<claims_set> && !CanProject<const claims_set>);
static_assert(!CanProject<header_map> && !CanProject<cose_sign1> && !CanProject<cose_sign>);
static_assert(!CanProject<cose_signature> && !CanProject<sig_structure>);
static_assert(std::is_aggregate_v<claims_set> && std::is_aggregate_v<claims_view>);

template <typename View, typename Owned, typename Inspect> void through_view(const Owned &source, Inspect inspect) {
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::cwt>(bytes)(source));

    View borrowed{};
    REQUIRE(make_decoder<codec::cwt>(bytes)(borrowed));
    inspect(borrowed);

    std::vector<std::byte> copied;
    REQUIRE(make_encoder<codec::cwt>(copied)(borrowed));

    Owned decoded{};
    REQUIRE(make_decoder<codec::cwt>(copied)(decoded));
    inspect(decoded);
}
} // namespace

TEST_SUITE("roundtrip/cwt") {
    TEST_CASE("cwt claims views roundtrip all registered fields") {
        const claims_set source{.issuer     = "issuer",
                                .subject    = "subject",
                                .audience   = "audience",
                                .expiration = std::int64_t{42},
                                .not_before = 1.5,
                                .issued_at  = std::int64_t{-7},
                                .cwt_id     = std::vector<std::byte>{std::byte{9}}};
        through_view<claims_view>(source, [&](const auto &decoded) {
            CHECK(decoded.issuer == source.issuer);
            CHECK(decoded.subject == source.subject);
            REQUIRE(decoded.audience);
            CHECK(std::get<0>(*decoded.audience) == std::get<0>(*source.audience));
            CHECK(decoded.expiration == source.expiration);
            CHECK(decoded.not_before == source.not_before);
            CHECK(decoded.issued_at == source.issued_at);
            REQUIRE(decoded.cwt_id);
            CHECK(std::ranges::equal(*decoded.cwt_id, *source.cwt_id));
        });
        auto        view     = as_view(source);
        const auto &issuer   = require_optional(view.issuer);
        const auto &subject  = require_optional(view.subject);
        const auto &audience = require_optional(view.audience);
        const auto &id       = require_optional(view.cwt_id);

        const auto &original_issuer   = require_optional(source.issuer);
        const auto &original_subject  = require_optional(source.subject);
        const auto &original_audience = require_optional(source.audience);
        const auto &original_id       = require_optional(source.cwt_id);

        CHECK(issuer.data() == original_issuer.data());
        CHECK(subject.data() == original_subject.data());
        CHECK(std::get<0>(audience).data() == std::get<0>(original_audience).data());
        CHECK(id.data() == original_id.data());
    }

    TEST_CASE("cwt audience views preserve array shape and borrow each string") {
        claims_set source;
        source.audience        = std::vector<std::string>{"first", "second"};
        const auto  projection = as_view(source);
        const auto &projected  = std::get<std::vector<std::string_view>>(require_optional(projection.audience));
        const auto &original   = std::get<std::vector<std::string>>(*source.audience);
        REQUIRE(projected.size() == 2);
        CHECK(projected[0].data() == original[0].data());
        CHECK(projected[1].data() == original[1].data());

        std::vector<std::byte> bytes;
        REQUIRE(make_encoder<codec::cwt>(bytes)(projection));

        claims_view decoded;
        REQUIRE(make_decoder<codec::cwt>(bytes)(decoded));
        const auto &received = require_optional(decoded.audience);
        CHECK(std::get<std::vector<std::string_view>>(received) == projected);

        std::vector<std::byte> reencoded;
        REQUIRE(make_encoder<codec::cwt>(reencoded)(decoded));

        claims_set restored;
        REQUIRE(make_decoder<codec::cwt>(reencoded)(restored));
        CHECK(restored.audience == source.audience);

        source.audience            = std::vector<std::string>{};
        const auto  empty          = as_view(source);
        const auto &empty_audience = require_optional(empty.audience);
        CHECK(std::get<std::vector<std::string_view>>(empty_audience).empty());

        std::vector<std::byte> empty_bytes;
        REQUIRE(make_encoder<codec::cwt>(empty_bytes)(empty));
        REQUIRE(make_decoder<codec::cwt>(empty_bytes)(decoded));
        const auto &decoded_empty = require_optional(decoded.audience);
        CHECK(std::get<std::vector<std::string_view>>(decoded_empty).empty());
        source.audience.reset();
        CHECK_FALSE(as_view(source).audience);
    }

    TEST_CASE("application data projects into cwt views") {
        struct application_token {
            struct identity {
                std::string provider;
                std::string user;
            } identity;
            std::array<std::byte, 2> nonce;
            std::int64_t             deadline;
        };
        const application_token token{.identity = {.provider = "provider", .user = "alice"},
                                      .nonce    = {std::byte{1}, std::byte{2}},
                                      .deadline = 123};
        const claims_view       view{.issuer     = token.identity.provider,
                                     .subject    = token.identity.user,
                                     .audience   = std::nullopt,
                                     .expiration = token.deadline,
                                     .not_before = std::nullopt,
                                     .issued_at  = std::nullopt,
                                     .cwt_id     = token.nonce};

        std::vector<std::byte> encoded;
        REQUIRE(make_encoder<codec::cwt>(encoded)(view));

        claims_set decoded;
        REQUIRE(make_decoder<codec::cwt>(encoded)(decoded));
        CHECK(decoded.issuer == token.identity.provider);
        CHECK(decoded.subject == token.identity.user);
        CHECK(decoded.expiration == numeric_date{token.deadline});
        const auto &id = require_optional(decoded.cwt_id);
        CHECK(std::ranges::equal(id, token.nonce));
    }

    TEST_CASE("cose headers and envelopes roundtrip through borrowed models") {
        const header_map header{.alg = algorithm::es256, .kid = std::vector<std::byte>{std::byte{7}}, .crit = {integer{1}, integer{4}}};
        through_view<header_map_view>(header, [&](const auto &decoded) {
            CHECK(decoded.alg == header.alg);
            REQUIRE(decoded.kid);
            CHECK(std::ranges::equal(*decoded.kid, *header.kid));
            REQUIRE(decoded.crit.size() == 2);
            CHECK(std::get<integer>(decoded.crit[0]) == integer{1});
            CHECK(std::get<integer>(decoded.crit[1]) == integer{4});
        });
        const cose_signature signature{.protected_header = {std::byte{5}}, .unprotected = header, .signature = {std::byte{6}}};
        through_view<cose_signature_view>(signature, [&](const auto &decoded) {
            CHECK(std::ranges::equal(decoded.protected_header, signature.protected_header));
            CHECK(std::ranges::equal(decoded.signature, signature.signature));
            CHECK(decoded.unprotected.alg == header.alg);
        });
        const cose_sign1 single{.protected_header = signature.protected_header,
                                .unprotected      = header,
                                .payload          = std::vector<std::byte>{std::byte{8}},
                                .signature        = signature.signature};
        through_view<cose_sign1_view>(single, [&](const auto &decoded) {
            CHECK(std::ranges::equal(decoded.protected_header, single.protected_header));
            CHECK(std::ranges::equal(decoded.signature, single.signature));
            REQUIRE(decoded.payload);
            CHECK(std::ranges::equal(*decoded.payload, *single.payload));
        });
        const cose_sign multiple{.protected_header = single.protected_header,
                                 .unprotected      = header,
                                 .payload          = single.payload,
                                 .signatures       = {signature, signature}};
        through_view<cose_sign_view>(multiple, [&](const auto &decoded) {
            CHECK(std::ranges::equal(decoded.protected_header, multiple.protected_header));
            REQUIRE(decoded.payload);
            CHECK(std::ranges::equal(*decoded.payload, *multiple.payload));
            REQUIRE(decoded.signatures.size() == 2);
            for (const auto &item : decoded.signatures)
                CHECK(std::ranges::equal(item.signature, signature.signature));
        });
        const auto borrowed = as_view(multiple);
        CHECK(borrowed.protected_header.data() == multiple.protected_header.data());
        const auto &payload          = require_optional(borrowed.payload);
        const auto &kid              = require_optional(borrowed.unprotected.kid);
        const auto &original_payload = require_optional(multiple.payload);
        const auto &original_kid     = require_optional(multiple.unprotected.kid);
        CHECK(payload.data() == original_payload.data());
        CHECK(kid.data() == original_kid.data());
        REQUIRE(borrowed.signatures.size() == 2);
        CHECK(borrowed.signatures[1].signature.data() == multiple.signatures[1].signature.data());

        const header_map text_label{.alg = std::nullopt, .kid = std::nullopt, .crit = {std::string{"application"}}};
        const auto       label_view = as_view(text_label);
        REQUIRE(label_view.crit.size() == 1);
        CHECK(std::get<std::string_view>(label_view.crit[0]).data() == std::get<std::string>(text_label.crit[0]).data());
    }

    TEST_CASE("sig structure views support four and five fields and replace stale state") {
        sig_structure      source{.context        = "Signature",
                                  .body_protected = {std::byte{1}},
                                  .sign_protected = std::vector<std::byte>{std::byte{2}},
                                  .external_aad   = {std::byte{3}},
                                  .payload        = {std::byte{4}}};
        sig_structure_view decoded = as_view(source);
        for (const bool with_signer : {true, false}) {
            if (!with_signer) {
                source.context = "Signature1";
                source.sign_protected.reset();
            }
            std::vector<std::byte> bytes;
            REQUIRE(make_encoder<codec::cwt>(bytes)(as_view(source)));
            REQUIRE(make_decoder<codec::cwt>(bytes)(decoded));
            CHECK(decoded.context == source.context);
            CHECK(decoded.sign_protected.has_value() == with_signer);
            if (with_signer) {
                const auto &received = require_optional(decoded.sign_protected);
                const auto &original = require_optional(source.sign_protected);
                CHECK(std::ranges::equal(received, original));
            }
            CHECK(std::ranges::equal(decoded.body_protected, source.body_protected));
            CHECK(std::ranges::equal(decoded.external_aad, source.external_aad));
            CHECK(std::ranges::equal(decoded.payload, source.payload));
        }
    }

    TEST_CASE("cwt codec composes with nested optionals and pointer codecs") {
        const claims_set source{.issuer     = "nested",
                                .subject    = std::nullopt,
                                .audience   = std::nullopt,
                                .expiration = std::nullopt,
                                .not_before = std::nullopt,
                                .issued_at  = std::nullopt,
                                .cwt_id     = std::nullopt};
        const auto       projection = as_view(source);

        std::vector<std::byte> bytes;
        REQUIRE(make_encoder<codec::cwt>(bytes)(std::optional<claims_view>{projection}));

        std::optional<claims_view> decoded;
        REQUIRE(make_decoder<codec::cwt>(bytes)(decoded));
        const auto &claims = require_optional(decoded);
        CHECK(claims.issuer == source.issuer);

        std::vector<std::byte> pointer_bytes;
        auto                   pointer = std::make_unique<claims_view>(projection);
        REQUIRE((make_encoder<codec::cwt, codec::unique_ptr>(pointer_bytes)(pointer)));
        std::unique_ptr<claims_view> pointer_result;
        REQUIRE((make_decoder<codec::cwt, codec::unique_ptr>(pointer_bytes)(pointer_result)));
        REQUIRE(pointer_result);
        CHECK(pointer_result->issuer == source.issuer);
    }
}
