# Item traversal and validation

```cpp
#include <array>
#include <cbor_tags/cbor_traversal.h>

using namespace cbor::tags;

int main() {
    const std::array<unsigned char, 3> buffer{0x82, 1, 2}; // [1, 2]
    auto decoder = make_decoder(buffer);
    if (!validate_item(decoder)) return 1;

    // Require exactly one item in this buffer.
    if (decoder.tell() != buffer.end()) return 2;
}
```

`validate_item` consumes one complete item and checks its structure, UTF-8
in each text chunk, and simple-value encodings. Omit the end check to
[read the next item](../examples/13_item_validation.cpp) with the same decoder.
Schema, tag semantics, map-key uniqueness, and deterministic encoding
require additional checks.

## Visit an item

```cpp
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/cbor_traversal.h"

#include <cassert>
#include <concepts>
#include <cstddef>
#include <type_traits>
#include <vector>

using namespace cbor::tags;

/**
arrays = [[int, int], [int]]
*/
int main() {
    std::vector<std::byte> buffer;
    std::vector<std::vector<int>> source{{1, 2}, {3}};
    auto encoder = make_encoder(buffer);
    if (!encoder(source)) {
        return 1;
    }

    std::size_t array_count = 0;
    auto count_arrays = [&array_count](const auto &value, const auto &context) {
        using value_type = std::remove_cvref_t<decltype(value)>;
        if constexpr (std::same_as<value_type, as_array_any>) {
            // Count each array on entry, excluding its leave event.
            if (context.kind == walk_event_kind::enter) {
                ++array_count;
            }
        }
    };

    auto decoder = make_decoder(buffer);
    auto result = walk_item(decoder, count_arrays);
    if (!result) {
        return 1;
    }

    assert(array_count == 3);
    assert(decoder.tell() == buffer.end());
    return 0;
}
```

`walk_item` consumes one complete item on success. Its visitor must accept
every event type. Return `void` or `status_code::success` to continue.
Any other status stops the walk.

| `context.kind` | Value | `context.source` |
| --- | --- | --- |
| `enter` | Array, map, string, or tag header | Encoded header |
| `value` | Scalar | Complete encoding |
| `value` | Borrowed text or byte view | Payload bytes |
| `leave` | Original header | Closing break or empty range |

The callback argument's type distinguishes a scalar from borrowed string
contents. For `[42, "hi"]`, the callbacks are:

```text
enter    array(size=2)
  value    42
  enter    text(size=2)
  value    "hi"
  leave    text(size=2)
leave    array(size=2)
```

The integer gets one callback. The string gets three because its header and
borrowed contents are delivered separately. An indefinite string adds an outer
boundary around its definite chunks:

```text
enter    indefinite text
  enter    text chunk
  value    chunk contents
  leave    text chunk
  ...more chunks...
leave    indefinite text
```

Byte strings follow the same pattern. Successful walks pair every `enter` with
a `leave`, including empty items with headers. Definite strings produce a
`value` event even when empty; an indefinite string with no chunks does not.
The walker consumes closing breaks internally.
`context.depth` starts at zero and increases for child items and chunks;
string-content and leave events use their header's depth.

Walking checks structure. Add strict text and simple-value validation with
`walk_item(decoder, visitor, {.strict_validation = true})`. Invalid payloads
are rejected before their value callback; a header callback may
already have run.

## Lifetime, limits, and errors

- Event values and contexts last for the callback. Payload views and source
  ranges borrow the input: keep it stable and do not advance the decoder from
  the visitor.
- Both helpers default to `max_depth = 64`. A header at that depth fails;
  arrays, maps, tags, strings, and string chunks count. Scalar leaves do not.
- Both return `expected<void, status_code>`. Truncation returns
  `incomplete`, invalid UTF-8 returns `invalid_utf8_sequence`, and the depth
  limit returns `size_limit_exceeded`. Visitor failure statuses propagate.
- Failure is terminal: consumed input and callback effects remain. Failed
  items may have no matching leave event.
