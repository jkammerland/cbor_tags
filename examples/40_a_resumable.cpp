#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/cbor_resumable.h"
#include "example_support.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ct = cbor::tags;

struct Message {
    std::string name;
    std::vector<std::uint32_t> values;
};

/**
message = [tstr, [* uint]]
*/
int main() {
    Message m{};
    std::vector<std::byte> buffer{example::to_bytes("826773746174696f6e8301")};
    /*
    82                   # array(2)
       67                #   text(7)
          73746174696f6e #     "station"
       83                #   array(3), only the first element is present
          01             #     unsigned(1)
    */

    // The ordinary decoder reports incomplete and cannot resume.
    {
        auto dec = ct::make_decoder(buffer);
        auto result = dec(m);
        assert(!result && result.error() == ct::status_code::incomplete);
    }

    // A failed decode can leave partial results in m (see doc/status_errors.md).
    // Reset it before starting a resumable decode from the beginning.
    m = Message{};
    auto resumable_dec = ct::make_resumable_decoder(buffer);
    auto session = resumable_dec(m);
    assert(!session.done());
    assert(m.name == "station");
    assert(m.values.size() == 1);

    // Append the missing integers without another array header.
    // Example 41 covers resumable encoding.
    auto enc = ct::make_encoder(buffer);
    const auto encode_result = enc(10u, 1000u);
    assert(encode_result);

    // The session continues after the first element.
    const auto state = session.resume();
    assert(state == ct::resume_state::done);
    const auto result = session.result();
    assert(result);
    assert(*result == buffer.size());

    assert(m.name == "station");
    assert(m.values.size() == 3);
    assert(m.values[0] == 1);
    assert(m.values[1] == 10);
    assert(m.values[2] == 1000);

    return 0;
}
