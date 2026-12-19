#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <cstddef>
#include <memory>
#include <vector>

struct empty {};
struct record {
    int   id{};
    empty missing;
};

int main() {
    using namespace cbor::tags;

    std::vector<std::byte> bytes;
    auto                   value = std::make_shared<record>();
    return make_encoder<codec::shared_ptr>(bytes)(value).has_value() ? 0 : 1;
}
