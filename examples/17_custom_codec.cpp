#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/codec.h"

#include <cstddef>
#include <vector>

using namespace cbor::tags;

namespace app {

struct Temperature {
    int degrees{};
};

namespace codec {

// The application protocol identifies a temperature with tag 60017.
template <typename Self> struct temperature : cbor::tags::codec::base<Self> {
    using base = cbor::tags::codec::base<Self>;
    using base::decode;
    using base::encode;

    void encode(const Temperature &value) {
        auto &encoder = static_cast<Self &>(*this);
        encoder.encode(static_tag<60017>{});
        encoder.encode(value.degrees);
    }

    // Take the whole item so a direct call checks the tag before reading the field.
    status_code decode(Temperature &value) {
        auto &decoder = static_cast<Self &>(*this);
        const auto status = decoder.decode(static_tag<60017>{});
        if (status != status_code::success) {
            return status;
        }

        return decoder.decode(value.degrees);
    }
};

}
}

/**
temperature = #6.60017(int)
*/
int main() {
    // Hold the encoded data that would normally be transferred to the receiver.
    std::vector<std::byte> buffer;

    // Define an application temperature value.
    app::Temperature source{.degrees = 21};

    // Install the application codec explicitly on the encoder.
    auto encoder = make_encoder<app::codec::temperature>(buffer);
    if (!encoder(source)) {
        return 1;
    }

    // Read the tag and integer with the ordinary decoder.
    int decoded_integer{};
    auto ordinary = make_decoder(buffer);
    if (!ordinary(static_tag<60017>{}, decoded_integer)) {
        return 1;
    }

    // Check the payload and complete consumption independently of the mixin.
    if (decoded_integer != source.degrees || ordinary.tell() != buffer.end()) {
        return 2;
    }

    // Let the application codec decode the same item into Temperature.
    app::Temperature received;
    auto decoder = make_decoder<app::codec::temperature>(buffer);
    if (!decoder(received)) {
        return 1;
    }

    // Check the reconstructed value and complete consumption.
    if (received.degrees != source.degrees || decoder.tell() != buffer.end()) {
        return 2;
    }

    // Write the same integer without a tag using the ordinary encoder.
    std::vector<std::byte> untagged;
    auto ordinary_encoder = make_encoder(untagged);
    if (!ordinary_encoder(source.degrees)) {
        return 1;
    }

    // The application codec requires the tag even for a direct call.
    auto untagged_decoder = make_decoder<app::codec::temperature>(untagged);
    auto result = untagged_decoder(received);
    if (result || result.error() != status_code::no_match_for_tag_on_buffer) {
        return 2;
    }
    return 0;
}
