#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"

#include <cstddef>
#include <string>
#include <vector>

using namespace cbor::tags;

struct Record {
    int id{};
    std::string name;
};

/**
record = [int, tstr]
*/
int main() {
    // Hold the encoded data that would normally be transferred to the receiver.
    std::vector<std::byte> buffer;

    Record source{.id = 42, .name = "ready"};

    // The two fields form an array in declaration order. A single field encodes directly.
    auto encoder = make_encoder(buffer);
    if (!encoder(source)) {
        return 1;
    }

    Record received;

    auto decoder = make_decoder(buffer);
    if (!decoder(received)) {
        return 1;
    }

    if (received.id != source.id || received.name != source.name ||
        decoder.tell() != buffer.end()) {
        return 2;
    }
    return 0;
}
