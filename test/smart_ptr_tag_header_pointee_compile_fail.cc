#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/codec/shared_ptr.h"

#include <cstddef>
#include <memory>
#include <vector>

int main() {
    std::vector<std::byte> bytes;

    auto value = std::make_shared<cbor::tags::static_tag<42>>();
#if defined(CBOR_TAGS_DECODE)
    auto codec = cbor::tags::make_decoder<cbor::tags::codec::shared_ptr>(bytes);
#else
    auto codec = cbor::tags::make_encoder<cbor::tags::codec::shared_ptr>(bytes);
#endif
    return codec(value).has_value() ? 0 : 1;
}
