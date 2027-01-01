#include <cbor_tags/cbor.h>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_message.h>
#include <cbor_tags/cbor_reflection_config.h>
#include <cbor_tags/codec/typed_array.h>
#include <cbor_tags/cwt/cwt.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

#if !CBOR_TAGS_STL_ONLY
#include <cbor_tags/codec/custom_1.h>
#include <cbor_tags/extensions/cbor_visualization.h>
#include <fmt/format.h>
#endif

#if CBOR_TAGS_TEST_PACKAGE_HAS_CWT_OPENSSL
#include <cbor_tags/cwt/openssl_crypto.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/obj_mac.h>
#endif

#if CBOR_TAGS_USE_STD_EXPECTED
#include <expected>
#else
#include <cbor_tags/detail/expected.h>
#endif

enum class PackageColor : std::uint8_t { red = 1, blue = 2 };

#if CBOR_TAGS_USE_BOOST_PFR_NAMES
struct PackagePerson {
    std::uint8_t age;
    std::string  name;
};
#endif

int main() {
#if CBOR_TAGS_USE_STD_EXPECTED
    static_assert(std::is_same_v<cbor::tags::expected<void, cbor::tags::status_code>, std::expected<void, cbor::tags::status_code>>);
#else
    static_assert(std::is_same_v<cbor::tags::expected<void, cbor::tags::status_code>,
                                 cbor::tags::detail::expected_impl::expected<void, cbor::tags::status_code>>);
#endif

#if CBOR_TAGS_TEST_PACKAGE_HAS_CWT_OPENSSL
    {
        namespace cwt = cbor::tags::cwt;
        static_assert(cwt::openssl_esp256_backend::algorithm_id == cwt::algorithm::esp256);

        std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)> context{EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr), EVP_PKEY_CTX_free};
        if (!context || EVP_PKEY_keygen_init(context.get()) != 1 ||
            EVP_PKEY_CTX_set_ec_paramgen_curve_nid(context.get(), NID_X9_62_prime256v1) != 1) {
            return 15;
        }
        EVP_PKEY *generated{};
        if (EVP_PKEY_keygen(context.get(), &generated) != 1) {
            return 16;
        }
        std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key{generated, EVP_PKEY_free};
        const std::vector<std::byte>                        payload{std::byte{1}, std::byte{2}, std::byte{3}};
        auto                                                message = cwt::sign1<cwt::openssl_esp256_backend>(key.get(), {}, {}, payload);
        if (!message || !cwt::verify_sign1<cwt::openssl_esp256_backend>(key.get(), *message)) {
            return 17;
        }
        message->payload->front() ^= std::byte{1};
        if (cwt::verify_sign1<cwt::openssl_esp256_backend>(key.get(), *message)) {
            return 18;
        }
    }
#endif

    {
        std::vector<std::byte> bytes;
        const auto             written = cbor::tags::encode_to(bytes, 42U);
        if (!written || *written != 2 || bytes != std::vector{std::byte{0x18}, std::byte{0x2a}}) {
            return 19;
        }

        const auto value = cbor::tags::decode_from<unsigned>(bytes);
        if (!value || *value != 42U) {
            return 20;
        }
    }

    {
        std::vector<std::byte> bytes;
        auto                   enc = cbor::tags::make_encoder(bytes);
        if (!enc(std::uint64_t{42})) {
            return 1;
        }

        std::uint64_t decoded{};
        auto          dec = cbor::tags::make_decoder(bytes);
        if (!dec(decoded)) {
            return 2;
        }
        if (decoded != 42U) {
            return 3;
        }
    }

    {
        namespace cwt = cbor::tags::cwt;

        const cwt::claims_set  claims{.issuer = "issuer", .subject = "subject"};
        std::vector<std::byte> claims_bytes;
        if (!cbor::tags::encode_to<cbor::tags::codec::cwt>(claims_bytes, claims)) {
            return 11;
        }

        cwt::claims_set decoded;
        auto            dec = cbor::tags::make_decoder<cbor::tags::codec::cwt>(claims_bytes);
        if (!dec(decoded)) {
            return 12;
        }
        if (!decoded.issuer || *decoded.issuer != "issuer" || !decoded.subject || *decoded.subject != "subject") {
            return 13;
        }
        cwt::claims_view view;
        if (!cbor::tags::make_decoder<cbor::tags::codec::cwt>(claims_bytes)(view) || view.issuer != decoded.issuer ||
            view.subject != decoded.subject) {
            return 14;
        }
    }

    {
        namespace rfc8746 = cbor::tags::rfc8746;

        std::vector<std::byte>    bytes;
        std::vector<std::int32_t> values{1, -2, 3};
        auto                      enc = cbor::tags::make_encoder<cbor::tags::codec::typed_array>(bytes);
        if (!enc(rfc8746::as_typed_array(values))) {
            return 4;
        }

        rfc8746::typed_array<std::int32_t> decoded;
        auto                               dec = cbor::tags::make_decoder<cbor::tags::codec::typed_array>(bytes);
        if (!dec(decoded) || decoded.values() != values) {
            return 5;
        }

#if !CBOR_TAGS_STL_ONLY
        fmt::memory_buffer schema;
        cbor::tags::cddl::schema_to<rfc8746::typed_array<std::int32_t>>(schema, {.row_options = {.format_by_rows = false}});
        if (fmt::to_string(schema) != "root = #6.78(bstr)") {
            return 6;
        }
#endif
    }

#if !CBOR_TAGS_STL_ONLY
    {
        namespace compact = cbor::tags::custom_1;

        std::vector<std::byte>    compact_bytes;
        std::vector<std::int16_t> values{1, -2, 3};
        auto                      enc = cbor::tags::make_encoder<cbor::tags::codec::custom_1>(compact_bytes);
        if (!enc(compact::as_ref(cbor::tags::static_tag<17>{}, values))) {
            return 7;
        }

        std::vector<std::int16_t> decoded;
        auto                      dec = cbor::tags::make_decoder<cbor::tags::codec::custom_1>(compact_bytes);
        if (!dec(compact::as_ref(cbor::tags::static_tag<17>{}, decoded)) || decoded != values) {
            return 8;
        }
    }
#endif

#if CBOR_TAGS_USE_MAGIC_ENUM_NAMES
    {
        fmt::memory_buffer schema;
        cbor::tags::cddl::schema_to<PackageColor>(
            schema, {.row_options = {.format_by_rows = false}, .enum_mode = cbor::tags::cddl::enum_mode::named_values});
        const auto text = fmt::to_string(schema);
        if (text.find("red") == std::string::npos || text.find("blue") == std::string::npos) {
            return 9;
        }
    }
#endif

#if CBOR_TAGS_USE_BOOST_PFR_NAMES
    {
        static_assert(CBOR_TAGS_HAS_BOOST_PFR_NAMES == 1);

        fmt::memory_buffer schema;
        cbor::tags::cddl::schema_to<cbor::tags::as_named_map<PackagePerson>>(
            schema, {.row_options = {.format_by_rows = false}, .root_name = "person"});
        const auto text = fmt::to_string(schema);
        if (text.find("age: uint") == std::string::npos || text.find("name: tstr") == std::string::npos) {
            return 10;
        }
    }
#endif

    return 0;
}
