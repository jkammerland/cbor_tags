#include <cbor_tags/cwt/countersignature_types.h>

#if __has_cpp_attribute(msvc::no_unique_address) || __has_cpp_attribute(no_unique_address)
namespace cwt = cbor::tags::cwt;

// Equal alignment keeps a small occupied extension from disappearing into tail padding.
struct alignas(cwt::header_map) Empty {};
struct alignas(cwt::header_map) Occupied {
    unsigned char value;
};

static_assert(sizeof(Empty) == sizeof(Occupied));
static_assert(sizeof(cwt::basic_header_map<false, Empty>) < sizeof(cwt::basic_header_map<false, Occupied>));
static_assert(sizeof(cwt::countersignature_headers<false, Empty>) < sizeof(cwt::countersignature_headers<false, Occupied>));
#endif
