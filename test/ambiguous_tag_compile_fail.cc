#include <cbor_tags/cbor_resumable.h>
#if defined(CBOR_TAGS_AMBIGUOUS_TAG_CUSTOM_1)
#include <cbor_tags/codec/custom_1.h>
#elif defined(CBOR_TAGS_AMBIGUOUS_TAG_CDDL)
#include <cbor_tags/extensions/cbor_visualization.h>
#include <string>
#endif
#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

namespace ct = cbor::tags;

template <unsigned Sources> struct record {
    static constexpr std::uint64_t cbor_tag = 42;

    unsigned value{};

    template <typename Encoder> auto encode(Encoder &encoder) const { return encoder(value); }

    template <typename Decoder> auto decode(Decoder &decoder) { return decoder(value); }

    template <typename Encoder> ct::resumable<ct::status_code> resumable_encode(Encoder &encoder) const { return encoder(value); }

    template <typename Decoder> ct::resumable<ct::status_code> resumable_decode(Decoder &decoder) { return decoder(value); }
};

constexpr auto cbor_tag(const record<2> &) { return ct::static_tag<43>{}; }

constexpr auto cbor_tag(const record<3> &) { return ct::static_tag<43>{}; }

// No member to classify this record as tagged independently of its two external sources.
struct external_tags {
    unsigned value{};
};

constexpr auto cbor_tag(const external_tags &) { return ct::static_tag<43>{}; }

namespace cbor::tags {

template <> constexpr auto cbor_tag<external_tags>() { return static_tag<44>{}; }

template <> constexpr auto cbor_tag<record<3>>() { return static_tag<44>{}; }

} // namespace cbor::tags

struct reflected {
    ct::static_tag<42> cbor_tag;
    unsigned           value{};
};

constexpr auto cbor_tag(const reflected &) { return ct::static_tag<43>{}; }

int main() {
    std::vector<std::byte> bytes;

#if defined(CBOR_TAGS_AMBIGUOUS_TAG_ENCODE)
    (void)ct::make_encoder(bytes)(record<2>{});
#elif defined(CBOR_TAGS_AMBIGUOUS_TAG_DECODE)
    record<3> value;
    (void)ct::make_decoder(bytes)(value);
#elif defined(CBOR_TAGS_AMBIGUOUS_TAG_RESUMABLE_ENCODE)
    record<3> value;
    auto      encoder = ct::make_resumable_encoder(bytes);
    (void)encoder(value);
#elif defined(CBOR_TAGS_AMBIGUOUS_TAG_RESUMABLE_DECODE)
    record<2> value;
    auto      decoder = ct::make_resumable_decoder(bytes);
    (void)decoder(value);
#elif defined(CBOR_TAGS_AMBIGUOUS_TAG_REFLECTED)
    (void)ct::make_encoder(bytes)(reflected{});
#elif defined(CBOR_TAGS_AMBIGUOUS_TAG_VARIANT)
    using tagged = std::variant<unsigned, external_tags>;
    (void)ct::ValidConceptMapping<tagged>::number_of_tags;
#elif defined(CBOR_TAGS_AMBIGUOUS_TAG_CDDL)
    std::string schema;
    ct::cddl::schema_to<reflected>(schema);
#elif defined(CBOR_TAGS_AMBIGUOUS_TAG_CUSTOM_1)
    reflected value{};
    (void)ct::make_encoder<ct::codec::custom_1>(bytes)(ct::custom_1::as_ref(value));
#else
#error "select a tag metadata use"
#endif
}
