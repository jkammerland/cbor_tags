#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#if defined(CBOR_TAGS_SCHEMA_TEST)
#include <cbor_tags/extensions/cbor_visualization.h>
#endif
#include <cstddef>
#include <string>
#include <vector>

using namespace cbor::tags;

struct empty {};
struct record {
#if defined(CBOR_TAGS_DECODE) || defined(CBOR_TAGS_RESUMABLE_ENCODE)
    empty field;
#elif defined(CBOR_TAGS_CDDL_HEADER)
    static_tag<8> field;
#elif defined(CBOR_TAGS_CDDL_ARRAY)
    as_array field{1};
#elif defined(CBOR_TAGS_CDDL_MAP)
    as_map field{1};
#elif defined(CBOR_TAGS_CDDL_BREAK)
    indefinite_break field;
#endif
};

constexpr auto cbor_tag(const record &) { return static_tag<7>{}; }

int main() {
#if defined(CBOR_TAGS_SCHEMA_TEST)
    std::string schema;
    cddl::schema_to<record>(schema);
#else
    std::vector<std::byte> bytes;
    record                 value{};
#if defined(CBOR_TAGS_ENCODE)
    auto codec = make_encoder(bytes);
#elif defined(CBOR_TAGS_DECODE)
    auto codec = make_decoder(bytes);
#elif defined(CBOR_TAGS_RESUMABLE_ENCODE)
    auto codec = make_resumable_encoder(bytes);
#elif defined(CBOR_TAGS_RESUMABLE_DECODE)
    auto codec = make_resumable_decoder(bytes);
#endif
    auto result = codec(value);
    (void)result;
#endif
}
