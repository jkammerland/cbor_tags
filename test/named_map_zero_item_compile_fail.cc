#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <vector>

using namespace cbor::tags;

struct empty {};
struct record {
    unsigned id;
    empty    value;
};

int main() {
    std::vector<std::byte> bytes;
    record                 value{};

#if defined(CBOR_TAGS_ENCODE)
    auto codec = make_encoder(bytes);
#elif defined(CBOR_TAGS_DECODE)
    auto codec = make_decoder(bytes);
#elif defined(CBOR_TAGS_RESUMABLE_ENCODE)
    auto codec = make_resumable_encoder(bytes);
#elif defined(CBOR_TAGS_RESUMABLE_DECODE)
    auto codec = make_resumable_decoder(bytes);
#endif
    auto result = codec(as_named_map{value});
    (void)result;
}
