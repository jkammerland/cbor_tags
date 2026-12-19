#include <cbor_tags/cbor_resumable.h>
#include <cstddef>
#include <variant>
#include <vector>

enum class flag : bool { off, on };

int main() {
    std::vector<std::byte>   input;
    std::variant<flag, bool> value;

#if defined(CBOR_TAGS_VARIANT_ONE_SHOT)
    auto decoder = cbor::tags::make_decoder(input);
#elif defined(CBOR_TAGS_VARIANT_RESUMABLE)
    auto decoder = cbor::tags::make_resumable_decoder(input);
#endif
    (void)decoder(value);
}
