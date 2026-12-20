#include <cbor_tags/cbor_reflection.h>
#include <tuple>

struct packet {
    int values[2];
};

int main() {
    // The source is gone before we inspect the owned field.
    constexpr auto owned = cbor::tags::to_tuple(packet{{1, 2}});
    static_assert(std::get<0>(owned)[0] == 1 && std::get<0>(owned)[1] == 2);

    packet source{{1, 2}};
    auto   borrowed          = cbor::tags::to_tuple(source);
    std::get<0>(borrowed)[1] = 3;
    return source.values[1] == 3 ? 0 : 1;
}
