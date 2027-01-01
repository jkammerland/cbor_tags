#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

using namespace cbor::tags;

struct Record {
    static constexpr std::uint64_t cbor_tag = 1001;

    int id{};
    std::string name;
};

/**
record = #6.1001([int, tstr])
*/
int main() {
    // Hold the encoded data that would normally be transferred to the receiver.
    std::vector<std::byte> buffer;

    Record source{.id = 42, .name = "ready"};

    // The static tag precedes the array. Only id and name count as elements.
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
