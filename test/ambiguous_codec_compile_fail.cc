#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cstddef>
#include <vector>

// Each direction has three viable hooks. The member transcode overloads
// count as one customization for a given call.
struct record {
    int value{};

    template <typename Encoder> auto transcode(Encoder &encoder) const { return encoder(value); }
    template <typename Decoder> auto transcode(Decoder &decoder) { return decoder(value); }

    template <typename Encoder> auto encode(Encoder &encoder) const { return encoder(value); }
    template <typename Decoder> auto decode(Decoder &decoder) { return decoder(value); }
};

template <typename Encoder> auto encode(Encoder &encoder, const record &item) { return encoder(item.value); }
template <typename Decoder> auto decode(Decoder &decoder, record &&item) { return decoder(item.value); }

int main() {
    std::vector<std::byte> bytes;
    record                 item{};
#if defined(CBOR_TAGS_AMBIGUOUS_ENCODE)
    (void)cbor::tags::make_encoder(bytes)(item);
#elif defined(CBOR_TAGS_AMBIGUOUS_DECODE)
    (void)cbor::tags::make_decoder(bytes)(item);
#else
#error "select a codec direction"
#endif
}
