#if defined(SMART_PTR_CDDL)
#include "cbor_tags/extensions/cbor_visualization.h"
#else
#include "cbor_tags/codec/unique_ptr.h"
#endif

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <variant>
#include <vector>

using namespace cbor::tags;

using nested = std::variant<std::unique_ptr<std::uint64_t>, std::string>;

#if defined(SMART_PTR_NULL)
using overlap = std::nullptr_t;
#elif defined(SMART_PTR_UINT)
using overlap = std::uint64_t;
#else
#error Select the overlapping type.
#endif

#if defined(SMART_PTR_FIRST)
using choice = std::variant<nested, overlap>;
#elif defined(SMART_PTR_LAST)
using choice = std::variant<overlap, nested>;
#else
#error Select the nested alternative.
#endif

int main() {
#if defined(SMART_PTR_CDDL)
    std::string schema;
    cddl::schema_to<choice>(schema);
#elif defined(SMART_PTR_DECODE)
    std::vector<std::byte> bytes;
    choice                 value;
    return make_decoder<codec::unique_ptr>(bytes)(value) ? 0 : 1;
#else
#error Select an operation.
#endif
}
