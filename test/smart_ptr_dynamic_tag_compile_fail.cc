#include <cbor_tags/codec/unique_ptr.h>
#if defined(SMART_PTR_CDDL)
#include <cbor_tags/extensions/cbor_visualization.h>
#endif
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

using namespace cbor::tags;
using dynamic_item = std::tuple<dynamic_tag<std::uint64_t>, int>;

#if defined(SMART_PTR_DECODE)
// A default-constructed dynamic tag competes with the exact tag zero.
using exact_item = std::tuple<static_tag<0>, int>;
#if defined(SMART_PTR_FIRST)
using choice = std::variant<std::unique_ptr<int>, dynamic_item, exact_item>;
#else
using choice = std::variant<std::unique_ptr<int>, exact_item, dynamic_item>;
#endif
#elif defined(SMART_PTR_CDDL)
// A one-member group leaves the dynamic tag visible alongside tags 28 and 29.
#if defined(SMART_PTR_FIRST)
using choice = std::variant<std::tuple<dynamic_item>, std::shared_ptr<int>>;
#else
using choice = std::variant<std::shared_ptr<int>, std::tuple<dynamic_item>>;
#endif
#endif

int main() {
#if defined(SMART_PTR_DECODE)
    std::vector<std::byte> bytes;
    choice                 value;
    return make_decoder<codec::unique_ptr>(bytes)(value) ? 0 : 1;
#elif defined(SMART_PTR_CDDL)
    std::string schema;
    cddl::schema_to<choice>(schema);
#endif
}
