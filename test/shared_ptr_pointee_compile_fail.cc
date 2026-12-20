#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/codec/shared_ptr.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

struct empty {};

#if defined(CBOR_TAGS_EMPTY)
using pointee = empty;
#elif defined(CBOR_TAGS_TAG_HEADER)
using pointee = cbor::tags::static_tag<42>;
#elif defined(CBOR_TAGS_INLINE_EMPTY)
struct pointee {
    static constexpr std::uint64_t cbor_tag = 7;
};
#elif defined(CBOR_TAGS_TAGGED_EMPTY)
struct pointee {
    cbor::tags::static_tag<7> cbor_tag;
    empty                     missing;
};
#endif

int main() {
    std::vector<std::byte> bytes;

    auto value = std::make_shared<pointee>();
#if defined(CBOR_TAGS_DECODE)
    auto codec = cbor::tags::make_decoder<cbor::tags::codec::shared_ptr>(bytes);
#else
    auto codec = cbor::tags::make_encoder<cbor::tags::codec::shared_ptr>(bytes);
#endif
    return codec(value).has_value() ? 0 : 1;
}
