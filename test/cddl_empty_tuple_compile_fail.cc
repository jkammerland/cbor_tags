#include <cbor_tags/extensions/cbor_visualization.h>
#include <string>
#include <tuple>

int main() {
    std::string schema;
    cbor::tags::cddl::schema_to<std::tuple<>>(schema);
}
