#include <cbor_tags/extensions/cbor_visualization.h>
#include <doctest/doctest.h>
#include <fmt/format.h>

namespace wire_schema_test {

struct leaf {
    int value{};
};

struct model {
    leaf first;
    leaf second;
};

struct wrapper {};

struct bstr {};

enum class enum_wrapper { value };

} // namespace wire_schema_test

namespace cbor::tags::cddl {

template <> struct wire_type<wire_schema_test::wrapper> {
    using type = wire_schema_test::model;
};

template <> struct wire_type<wire_schema_test::bstr> {
    using type = int;
};

template <> struct wire_type<wire_schema_test::enum_wrapper> {
    using type = int;
};

} // namespace cbor::tags::cddl

TEST_CASE("CDDL wire roots preserve dependent definitions and their order") {
    fmt::memory_buffer schema;
    cbor::tags::cddl::schema_to<wire_schema_test::wrapper>(schema, {.row_options = {.format_by_rows = false}, .root_name = "item"});
    CHECK(fmt::to_string(schema) == "item = model\nleaf = int\nmodel = [leaf, leaf]");

    schema.clear();
    cbor::tags::cddl::schema_to<wire_schema_test::wrapper>(
        schema, {.row_options = {.format_by_rows = false}, .always_inline = true, .root_name = "item"});
    CHECK(fmt::to_string(schema) == "item = [int, int]");
}

TEST_CASE("generated cddl wire roots avoid prelude names") {
    fmt::memory_buffer schema;
    cbor::tags::cddl::schema_to<wire_schema_test::bstr>(schema);
    CHECK(fmt::to_string(schema) == "cddl_root_bstr = int");
}

TEST_CASE("CDDL wire roots take precedence over enum naming") {
    fmt::memory_buffer schema;
    cbor::tags::cddl::schema_to<wire_schema_test::enum_wrapper>(
        schema, {.row_options = {.format_by_rows = false}, .root_name = "item", .enum_mode = cbor::tags::cddl::enum_mode::named_values});
    CHECK(fmt::to_string(schema) == "item = int");
}
