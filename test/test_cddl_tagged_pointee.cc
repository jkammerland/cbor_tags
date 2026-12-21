#include <cbor_tags/codec/shared_ptr.h>
#include <cbor_tags/codec/unique_ptr.h>
#include <cbor_tags/extensions/cbor_visualization.h>
#include <memory>
#include <string>
#include <tuple>
#include <variant>

int main() {
    using namespace cbor::tags;

    // Discovering the tag must not require a constant expression of the payload.
    using tagged = std::tuple<static_tag<30>, std::shared_ptr<int>>;
    using choice = std::variant<std::unique_ptr<tagged>>;

    std::string schema;
    cddl::schema_to<choice>(schema);
    return schema == "root = #6.30(null / #6.28(int) / #6.29(uint)) / null" ? 0 : 1;
}
