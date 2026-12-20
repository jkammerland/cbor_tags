#include <cbor_tags/cbor_reflection.h>

struct record {
    int            id;
    const unsigned value : 3;
};

int main() {
    // A const bit-field can bind to a reference through a short-lived copy.
    (void)cbor::tags::to_tuple(record{11, 5});
}
