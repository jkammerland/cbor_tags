#if defined(SMART_PTR_CDDL)
#include "cbor_tags/extensions/cbor_visualization.h"
#else
#include "cbor_tags/codec/unique_ptr.h"
#endif

#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

using namespace cbor::tags;

struct box {
    std::optional<int> item;
};

#if defined(SMART_PTR_AGGREGATE)
using value_type = std::unique_ptr<box>;
#elif defined(SMART_PTR_TUPLE)
using value_type = std::unique_ptr<std::tuple<std::optional<int>>>;
#elif defined(SMART_PTR_OPTIONAL)
using value_type = std::optional<std::tuple<std::unique_ptr<int>>>;
#elif defined(SMART_PTR_VARIANT)
// The alternatives overlap only on null, since the non-null values are int and bool.
struct wrapper {
    std::optional<bool> item;
};
using value_type = std::variant<std::unique_ptr<int>, wrapper>;
#else
#error Select a transparent group.
#endif

int main() {
#if defined(SMART_PTR_CDDL)
    std::string schema;
    cddl::schema_to<value_type>(schema);
#else
    std::vector<std::byte> bytes;
    value_type             value;
#if defined(SMART_PTR_ENCODE)
    return make_encoder<codec::unique_ptr>(bytes)(value) ? 0 : 1;
#elif defined(SMART_PTR_DECODE)
    return make_decoder<codec::unique_ptr>(bytes)(value) ? 0 : 1;
#else
#error Select an operation.
#endif
#endif
}
