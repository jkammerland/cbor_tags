# A C++20 CBOR Library with Automatic Reflection

[![macOS CI](https://github.com/jkammerland/cbor_tags/actions/workflows/macos.yml/badge.svg)](https://github.com/jkammerland/cbor_tags/actions/workflows/macos.yml)
[![Ubuntu CI](https://github.com/jkammerland/cbor_tags/actions/workflows/ubuntu.yml/badge.svg)](https://github.com/jkammerland/cbor_tags/actions/workflows/ubuntu.yml)
[![Windows CI](https://github.com/jkammerland/cbor_tags/actions/workflows/windows.yml/badge.svg)](https://github.com/jkammerland/cbor_tags/actions/workflows/windows.yml)
[![Quality CI](https://github.com/jkammerland/cbor_tags/actions/workflows/quality.yml/badge.svg)](https://github.com/jkammerland/cbor_tags/actions/workflows/quality.yml)

This is a library for encoding and decoding Concise Binary Object Representation (CBOR) data. CBOR is a data format designed for small encoded sizes and extensibility without version negotiation. As an information model, CBOR is a superset of JSON, supporting additional data types and custom type definitions via tags 🏷️. Some good examples of different binary formats can be found here [rfc8949-name-conciseness-on-the-wire](https://www.rfc-editor.org/rfc/rfc8949.html#name-conciseness-on-the-wire). Also obligatory [xkcd/927](https://xkcd.com/927/). 

The primary advantage of using this library is the ability to define your own data structures and encode/decode them in a way that is both efficient and easy to distribute. All another party needs is to know the tag number and the Concise Data Definition of the object. If using this library on both ends, just the struct definition is enough to encode/decode the data.

See standard specifications for more information:

- CDDL [RFC8610](https://datatracker.ietf.org/doc/html/rfc8610) (Concise Data Definition Language)
- CBOR [RFC8949](https://datatracker.ietf.org/doc/html/rfc8949) (Concise Binary Object Representation)
- CBOR Typed Arrays [RFC8746](https://datatracker.ietf.org/doc/html/rfc8746)
- [experimental] [CBOR Web Token support](doc/experimental_cwt.md)

See [CBOR Conformance](doc/conformance.md) for the library's interoperability
profile, intentional permissive behavior, and validation boundaries.

The library design is inspired by [zpp_bits](https://github.com/eyalz800/zpp_bits) and [bitsery](https://github.com/fraillt/bitsery), but uses the CBOR standard as binary format instead of a custom one. It also provides intuitive error handling and gives full control over memory layouts and buffer management. By supporting all standard containers and abstractions, the API for handling the data before/after encoding/decoding should be familiar without requiring detailed knowledge of the CBOR format.


# Index

- [🎯 Key Features](#-key-features)
- [🔧 Quick Start](#-quick-start)
  - [Install and link](#install-and-link)
  - [Tagged record round trip](#tagged-record-round-trip)
  - [Contracts at a glance](#contracts-at-a-glance)
  - [Advanced Type Support](#advanced-type-support)
  - [Version Handling with Variants](#version-handling-with-variants)
  - [Manual Tag Parsing](#manual-tag-parsing)
  - [Private class members or explicit overloading](#private-class-members-or-explicit-overloading)
- [🎨 Custom Tag Handling](#-custom-tag-handling)
- [🔄 Automatic Reflection](#-automatic-reflection)
- [🏷️ Annotating buffers and Diagnostic notation](#️-annotating-cbor-buffers)
- [🤝 CDDL Schema Generation](#-cddl-schema-generation)
- [Smart Pointer Codecs](#smart-pointer-codecs)
- [✅ Requirements](#-requirements)
- [📦 Installation](#-installation)
  - [Release Artifacts](#release-artifacts)
  - [Install a CMake Package](#install-a-cmake-package)
- [💡 CMake Integration](#-cmake-integration)
- [Project Status](#project-status)
- [CWT and COSE extensions](#cwt-and-cose-extensions)
- [📚 Documentation](#-documentation)
  - [IANA Tag Registry](#iana-tag-registry)
- [ Testing Performance and Benchmarks](#testing-performance-and-benchmarks)
- [Resumable codecs](#resumable-codecs)
- [📄 License](#-license)


---

## 🎯 Key Features

- Support for both contiguous and non-contiguous buffers.
- Buffer-backed decode views (zero-copy) for contiguous and non-contiguous inputs.
- Flexible tag handling for structs and tuples, can be completely non-invasive on your code.
- Support for many (almost arbitrary) containers and nesting.
- noexcept API (encode/decode), with status return values using the built-in C++20 `expected<void, status_code>` by default or `std::expected<void, status_code>` with C++23 opt-in.
- Opt-in [RFC 8746 typed-array](doc/rfc8746_typed_arrays.md) codec for homogeneous numeric payloads.
- CDDL support for schema and custom data definitions.
- C++26 STL-only mode provides the complete feature set with no third-party consumer dependencies.

## 🔧 Quick Start
Work through the [numbered examples](examples/README.md) for a gradual introduction to values, receiver layouts, containers and codecs.

### Install and link

Use the source tree containing this README for the quick start.
[Install the full CMake package](#install-a-cmake-package), then save this
`CMakeLists.txt` beside `main.cpp`.

```cmake
cmake_minimum_required(VERSION 3.25)
project(cbor_message LANGUAGES CXX)
find_package(cbor_tags CONFIG REQUIRED)
add_executable(cbor_message main.cpp)
target_compile_features(cbor_message PRIVATE cxx_std_20)
target_link_libraries(cbor_message PRIVATE cbor::tags)
```

After saving both files, configure with
`cmake -S . -B build -DCMAKE_PREFIX_PATH=/path/to/install` and build with
`cmake --build build`. The [FetchContent project](#-installation) builds
the same `main.cpp` directly against the source tree.

### Tagged record round trip

Save the following program as `main.cpp`. It encodes a tagged record as
one CBOR item and checks that decoding recovers the original message.

```cpp
#include <cbor_tags/cbor_message.h>
#include <cassert>
#include <cstdint>
#include <string>

namespace ct = cbor::tags;

struct message {
    static constexpr std::uint64_t cbor_tag = 321;
    int sequence{};
    std::string text;
    bool operator==(const message &) const = default;
};

int main() {
    const message sent{.sequence = 42, .text = "ready"};
    const auto wire = ct::encode_to_bytes(sent);
    if (!wire) return 1;

    const auto received = ct::decode_exact<message>(*wire);
    if (!received) return 1;
    assert(*received == sent);
}
```

The wire shape is `#6.321([int, tstr])`: tag 321 identifies the application
payload, followed by the reflected fields. Applications communicating with
other CBOR implementations agree on that tag and schema.

The [message helpers](doc/options.md#message-helpers) return owned bytes or a
fresh value on success. Use `decode_exact<T>` for a complete buffer and
`decode_prefix<T>` for the first value and its byte count.

For caller-owned storage, use `ct::make_encoder(buffer)` and
`ct::make_decoder(buffer)`. Passing the fields separately with
`encoder(sent.sequence, sent.text)` writes two consecutive items. Use
`ct::wrap_as_array{sent.sequence, sent.text}` for one untagged array. To embed
the sequence in a byte string, encode the items into a byte buffer first,
then encode that buffer.

### Contracts at a glance

| Concern | Ordinary API contract |
| --- | --- |
| Destinations | Growable owning strings and sequences append. Maps use `insert_or_assign` when available for the decoded entry and `insert` otherwise. Fixed destinations assign elements, and typed-array destination wrappers replace contents. See [destination rules](doc/decoder_resource_limits.md#decoder-contract) and [typed arrays](doc/rfc8746_typed_arrays.md). |
| Trailing bytes | `decode_exact<T>` rejects unread bytes. A decoder from `make_decoder` leaves them for the next call. |
| Numeric conversion | Default integer decoding permits narrowing; [strict integer options](doc/options.md#strict-integer-decode) require representability. Floating-point destinations require the matching wire width. |
| Validation | Typed decoding is distinct from [structural/text validation](doc/traversal.md). Neither implies an application profile or duplicate-key rejection. |
| Failure | Check every result. A failed encoder or decoder is terminal and can leave partial output in caller-owned storage. See [status errors](doc/status_errors.md). |
| Borrowing | Views borrow caller-owned input. Keep their backing bytes alive and stable for the entire borrow; see [borrowed views](doc/experimental_ranges.md). |

Choose the next example by task:

| Task | Guide |
| --- | --- |
| Fixed storage or bounded destinations | [Decoder resource limits](doc/decoder_resource_limits.md) |
| Borrow a view | [Byte-view example](examples/20_experimental_byte_view.cpp) |
| Process consecutive items | [Basic values](examples/01_basic_values.cpp) and [per-call byte counts](doc/options.md#return-byte-counts) |
| Handle input or output in chunks | [Resumable encoding and decoding](doc/resumable.md) |
| Add a custom codec | [Codec extensions](doc/codec_extensions.md) |

### Advanced Type Support
This can be taken further to any number of members or nesting, e.g a struct with all CBOR major types (and more):
```cpp
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

using namespace cbor::tags;

/* Below is some example mappings of STL types to cbor major types */
struct AllCborMajorsExample {
    static constexpr std::uint64_t cbor_tag = 3333; //Major type 6 (tag)
    positive                   a0; // Major type 0 (unsigned integer)
    negative                   a1; // Major type 1 (negative integer)
    int                        a;  // Major type 0 or 1 (unsigned or negative integer)
    std::string                b;  // Major type 3 (text string)
    std::vector<std::byte>     c;  // Major type 2 (byte string)
    std::vector<int>           d;  // Major type 4 (array)
    std::map<int, std::string> e;  // Major type 5 (map)
    struct B {
        static_tag<123123> cbor_tag; // Major type 6 (tag)
        bool             a;        // Major type 7 (simple value)
    } f;
    double g;                      // Major type 7 (float)

    // More advanced types
    std::variant<int, std::string, std::vector<int>> h; // Major type 0, 1, 3 or 4
    std::unordered_multimap<std::string, std::variant<int, std::map<std::string, double>, std::vector<float>>> i; // Major type 5 (map) ...
    std::optional<std::map<int, std::string>> j; // Major type 5 (map) or 7 (simple value std::nullopt)
};

int main() {
    // Declare data
    auto data = std::vector<std::byte>{};

    auto obj1 = AllCborMajorsExample{
        .a0 = 42,  // +42
        .a1 = 42,  // -42 (implicit conversion to negative)
        .a  = -42, // -42 (integer could be +/-)
        .b  = "Hello, World!",
        .c  = {std::byte{0x00}, std::byte{0x01}, std::byte{0x02}, std::byte{0x03}},
        .d  = {1, 2, 3, 4, 5},
        .e  = {{1, "one"}, {2, "two"}, {3, "three"}},
        .f  = {.cbor_tag = {}, .a = true},
        .g  = 3.14,
        .h  = "Hello, World!",
        .i  = {{"one", 1}, {"two", std::map<std::string, double>({{"0", 1.0}, {"1", 1.1}})}, {"one", std::vector<float>{0.0f, 1.0f, 2.0f}}},
        .j  = std::nullopt};

    // Encoding
    auto enc  = make_encoder(data);
    auto result = enc(obj1);
    if (!result) {
        std::cerr << "Failed to encode A" << status_message(result.error()) << std::endl;
        return 1;
    }

    // Decoding
    auto                 dec = make_decoder(data);
    AllCborMajorsExample obj2;
    result = dec(obj2);
    if (!result) {
        std::cerr << "Failed to decode A: " << status_message(result.error()) << std::endl;
        return 1;
    }

    assert(obj1.a0 == obj2.a0);
    assert(obj1.a1 == obj2.a1);
    assert(obj1.a == obj2.a);
    assert(obj1.b == obj2.b);
    assert(obj1.c == obj2.c);
    assert(obj1.d == obj2.d);
    assert(obj1.e == obj2.e);
    assert(obj1.f.a == obj2.f.a);
    assert(obj1.g == obj2.g);
    assert(obj1.h == obj2.h);
    assert(obj1.i == obj2.i);
    assert(obj1.j == obj2.j);
    return 0;
}
```
> [!NOTE]
> By default, a reflected struct with multiple payload members encodes those members as a CBOR array in declaration order. The decoder uses the receiver's member types and order; decode errors are reported through `result.error()`, including `status_code::incomplete` for missing input. A failed decode call is terminal. The [resumable encoder and decoder](doc/resumable.md) bind caller-owned storage once and continue with argument-free `resume()` as more input or output capacity becomes available.

### Version Handling with Variants
The example below show how cbor tags can be utilized for version handling. There is no explicit version handling in the protocol, instead a tag can represent a new object, which *you* the application developer can, by your definition, decide to be a new version of an object.
```cpp
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <variant>
#include <string>
#include <type_traits>
#include <vector>

enum class roles : std::uint8_t {
    admin,
    user,
    guest
};

namespace v1 {
struct UserProfile {
    static constexpr std::uint64_t cbor_tag = 140; // Inline tag
    std::string name;
    int64_t age;
};
}

namespace v2 {
struct UserProfile {
    static constexpr std::uint64_t cbor_tag = 141; // Inline tag
    std::string name;
    int64_t age;
    roles role;
};
}

int main() {
    using namespace cbor::tags;

    // Encoding
    auto data          = std::vector<std::byte>{};
    auto enc           = make_encoder(data);
    auto encode_status = enc(v2::UserProfile{.name = "John Doe", .age = 30, .role = roles::admin});
    if (!encode_status) {
        std::cerr << "Encoding status: " << status_message(encode_status.error()) << std::endl;
        return 1;
    }
    // ...

    // Decoding - supporting multiple versions
    using variant = std::variant<v1::UserProfile, v2::UserProfile>;
    variant user;
    auto dec           = make_decoder(data);
    auto decode_status = dec(user);
    if (!decode_status) {
        std::cerr << "Decoding status: " << status_message(decode_status.error()) << std::endl;
        return 1;
    }
    // should now hold a v2::UserProfile
    // ...

    assert(std::holds_alternative<v2::UserProfile>(user));
    auto &user_v2 = std::get<v2::UserProfile>(user);
    std::cout << "Name: " << user_v2.name << std::endl;
    std::cout << "Age:  " << user_v2.age << std::endl;
    std::cout << "Role: " << static_cast<int>(user_v2.role) << std::endl;

    return 0;
}
```

### Manual Tag Parsing

Use `as_tag_any` to read the tag number and choose how to decode its payload.

```cpp
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>

#include <cstddef>
#include <iostream>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

// Example API structures
struct Api1 {
    int a;
    int b;
};

struct Api2 {
    std::string a;
    std::string b;
};

int main() {
    using namespace cbor::tags;
    auto data = std::vector<std::byte>{};
    auto enc = make_encoder(data);

    // Write two tagged items with an empty byte string between them.
    if (!enc(make_tag_pair(static_tag<0x10>{}, Api1{.a = 42, .b = 43}),
             std::vector<std::byte>{},
             make_tag_pair(static_tag<0x20>{}, Api2{"hello", "world"}))) return 1;

    // Decoding - accept bstr and any tagged value
    auto dec = make_decoder(data);
    std::variant<std::vector<std::byte>, as_tag_any> value;

    auto visitor = [&dec](auto&& value) {
        if constexpr (std::is_same_v<std::remove_cvref_t<decltype(value)>, as_tag_any>) {
            if (value.tag == 0x10) {
                Api1 item;
                if (!dec(item)) return false;
                std::cout << "Api1: a=" << item.a << ", b=" << item.b << "\n";
            } else if (value.tag == 0x20) {
                Api2 item;
                if (!dec(item)) return false;
                std::cout << "Api2: a=" << item.a << ", b=" << item.b << "\n";
            } else {
                std::cerr << "Unknown tag: " << value.tag << "\n";
                return false;
            }
        } else {
            std::cout << "Binary data received (aka bstr)\n";
        }
        return true;
    };

    for (int i = 0; i < 3; ++i) {
        if (!dec(value) || !std::visit(visitor, value)) return 1;
    }

    return 0;
}
```

### Header-only traversal

The `as_array_any`, `as_map_any`, `as_text_any`, and `as_bstr_any` descriptors
read a header and leave its contents for the caller. Each has a `size` and an
`indefinite` flag. When definite, `size` counts array elements, map pairs, or
string bytes. When indefinite, no length was declared and `size` is zero.
`as_tag_any` leaves the tagged value unread. A visitor can use the decode-only
`indefinite_break` token to recognize an indefinite container's closing delimiter.

```cpp
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"

#include <cassert>
#include <cstddef>
#include <variant>
#include <vector>

using namespace cbor::tags;

int main() {
    // Encode an array whose length is not included in its header.
    std::vector<int> source{1, 2, 3};
    std::vector<std::byte> buffer;
    auto encoder = make_encoder(buffer);
    if (!encoder(as_indefinite{source})) {
        return 1;
    }

    // Read only the array header. Its elements are still unread.
    auto decoder = make_decoder(buffer);
    as_array_any header;
    if (!decoder(header)) {
        return 1;
    }
    assert(header.indefinite);

    // Read integers until the closing break token ends the array.
    std::vector<int> decoded_values;
    while (true) {
        std::variant<int, indefinite_break> item;
        if (!decoder(item)) {
            return 1;
        }

        if (std::holds_alternative<indefinite_break>(item)) {
            break;
        }
        decoded_values.push_back(std::get<int>(item));
    }

    assert(decoded_values == source);
    assert(decoder.tell() == buffer.end());
    return 0;
}
```

For mixed scalar inputs, decode into `variant_t<decltype(buffer)>`. Unsigned
integers select `positive`, negative integers select `negative`, and string
views borrow from the input. With contiguous input the variant also accepts
`as_array_any`, `as_map_any` and `as_tag_any`. Read the children separately.

Use `walk_item` (below) to check legal break placement, map key/value pairing,
string chunk types, and nesting limits. A header decode succeeds when the
header is complete even if its children or payload are missing; later content
decoding reports truncation. Text and byte-string headers leave payloads unread;
decode the payload separately. See the
[header descriptor contract](doc/decoder_resource_limits.md#header-descriptors).

### Item traversal and validation

Include `<cbor_tags/cbor_traversal.h>` to process one complete item with a
callable, without constructing a variant or manually consuming its children:

```cpp
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/cbor_traversal.h"

#include <cassert>
#include <concepts>
#include <cstddef>
#include <type_traits>
#include <vector>

using namespace cbor::tags;

int main() {
    // Encode one outer array containing two inner arrays.
    std::vector<std::vector<int>> source{{1, 2}, {3}};
    std::vector<std::byte> buffer;
    auto encoder = make_encoder(buffer);
    if (!encoder(source)) {
        return 1;
    }

    std::size_t array_count = 0;
    auto count_arrays = [&array_count](const auto &value, const auto &context) {
        using value_type = std::remove_cvref_t<decltype(value)>;
        if constexpr (std::same_as<value_type, as_array_any>) {
            // An array has enter and leave events. Count it only on entry.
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

On a successful walk, `enter` and `leave` surround each array, map, tag and
string. Both scalars and borrowed string contents arrive as `value` events.
The callback argument type distinguishes them. The decoder stops at the
next item.

`validate_item(decoder)` checks one item's structure, simple-value encodings,
and text UTF-8 without producing events for the caller. Ordinary walking keeps
the library's permissive profile; pass `{.strict_validation = true}` to combine
strict checks with callbacks in the same walk. See [Item traversal and
validation](doc/traversal.md) for callback types, depth limits, and failure
semantics.

### Private Class Members or explicit overloading
Should the need arise for overloading, or encoding private members, you have two options. The first is to use the `Access` friend class as shown in the example above. This will allow you to access private members of your class for encoding/decoding purposes.

```cpp
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"

#include <cassert>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace cbor::tags;

class PrivateDataClass {
public:
    PrivateDataClass() = default;
    explicit PrivateDataClass(int id, std::string name) 
        : id_(id), name_(std::move(name)) {}
    
    bool operator==(const PrivateDataClass& other) const = default;
    
private:
    int id_ = 0;
    std::string name_;

    /* 
       IMPORTANT: The tag below is always used when encoding/decoding automatically.
       It is optional to define unless the class is used with std::variant.
    */
    static_tag<12345> cbor_tag; 
    
    // Method 1: Use member functions for encoding/decoding
    friend cbor::tags::Access;  // Grant access to the library
    
    // You need one or both of these functions, depending on your needs
    // Remember that if this is an object, wrap it in a array or map, as 
    // single items is most likely not what you want. 
    // But if there is only 1 item you don't need any wrapping of course.

    template <typename Encoder>
    constexpr auto encode(Encoder& enc) /* Must be const -> */ const /* <- Must be const */ {
        // Do not encode the tag manually, it is handled by the library
        return enc(wrap_as_array{id_, name_});  // Encode as array with 2 elements
    }
    
    template <typename Decoder>
    constexpr auto decode(Decoder& dec) {
        // Do not decode the tag manually, it is handled by the library
        return dec(wrap_as_array{id_, name_});  // Decode as array with 2 elements
    }
};

int main() {
    // Create an object with private data
    PrivateDataClass obj{123, "Private Data"};
    
    // Encode the object
    std::vector<std::uint8_t> buffer;
    auto                 enc = make_encoder(buffer);
    { [[maybe_unused]] auto _ = enc(obj); }

    // Decode into a new object
    auto             dec = make_decoder(buffer);
    PrivateDataClass decoded_obj;
    { [[maybe_unused]] auto _ = dec(decoded_obj); }
    
    // Objects should be equal
    assert(obj == decoded_obj);
    
    return 0;
}
```

Method 2 is to use an overload of encode or decode as free functions. This approach is useful when you cannot or do not want to modify the original class:

```cpp
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

using namespace cbor::tags;

// A class we can't modify (perhaps from a third-party library)
class ExternalClass {
public:
    ExternalClass() = default;
    ExternalClass(int id, std::string name) : id_(id), name_(std::move(name)) {}
    
    bool operator==(const ExternalClass& other) const = default;
    
    // Getters for accessing private data
    int getId() const { return id_; }
    const std::string& getName() const { return name_; }
    
    // Setters for modifying private data
    void setId(int id) { id_ = id; }
    void setName(const std::string& name) { name_ = name; }
    
private:
    int id_ = 0;
    std::string name_;
};

// Method 2: Define free functions for encoding and decoding
// This is used when you cannot modify the class itself

// Tag function (optional) - defines a tag for this type when used in a variant
// Without the cbor_tag(), it will be encoded as an array item only
constexpr auto cbor_tag(const ExternalClass&) { return static_tag<54321>{}; }

// Encode function - converts the object to CBOR
template <typename Encoder>
constexpr auto encode(Encoder& enc, const ExternalClass& obj) {
    // Access the private data through getters
    return enc(wrap_as_array{obj.getId(), obj.getName()});
}

// Decode function - reconstructs the object from CBOR
// IMPORTANT: Must use "&&" in the overloaded type to match free function signature, and to allow temporary objects */ 
template <typename Decoder>
constexpr auto decode(Decoder& dec, ExternalClass /* --> */ && /* <--*/ obj) {
    // Temporary variables to hold the decoded values
    int id;
    std::string name;
    
    // Decode into temporaries
    auto result = dec(wrap_as_array{id, name});
    
    // If successful, update the object using setters
    if (result) {
        obj.setId(id);
        obj.setName(name);
    }
    
    return result;
}

int main() {
    // Create an object
    ExternalClass obj{456, "External Data"};
    
    // Encode the object
    std::vector<std::uint8_t> buffer;
    auto enc = make_encoder(buffer);
    auto result = enc(obj);
    
    if (!result) {
        std::cerr << "Encoding failed: " << status_message(result.error()) << std::endl;
        return 1;
    }
    
    // Decode into a new object
    auto dec = make_decoder(buffer);
    ExternalClass decoded_obj;
    result = dec(decoded_obj);
    
    if (!result) {
        std::cerr << "Decoding failed: " << status_message(result.error()) << std::endl;
        return 1;
    }
    
    // Objects should be equal
    assert(obj == decoded_obj);
    
    return 0;
}
```

> [!NOTE]
> Choose one customization per direction. For example, a member `encode` can
> pair with a free `decode`. A `transcode` that handles both directions covers
> both choices.
>
> For automatic tagging, choose one source per class. Use a `cbor_tag` data
> member, a free `cbor_tag(const T&)` found by argument-dependent lookup, or
> a specialization of `cbor::tags::cbor_tag<T>()`. Multiple sources cause a
> compile-time error even if their tag numbers agree. With no source, the
> customization writes and reads the complete item, including any explicit tag.
>
> For a reflected record, an external tag function leaves every data member
> in the payload. Together those members must encode one complete CBOR item.
> A stored tag wrapper occupies the first field and precedes the payload.

More examples on alternative methods can be found in wiki, such as how to handle non-default constructible types.

## 🎨 Custom Tag Handling

> [!IMPORTANT]
> The library supports multiple different ways to handle CBOR tags:

### 1. Inline Tags
If the struct is used as a CBOR object, it makes sense to tag it directly in the struct definition:
```cpp
struct InlineTagged {
    static constexpr std::uint64_t cbor_tag = 140;
    std::optional<std::string> data;
};
```

### 2. Literal Tags
Inline tagging can be a bit invasive if not strictly cbor, you don't "own" it or want to modify the struct. In this case, you can use a literal tag, which is a constexpr variable of type static_tag<N>:
```cpp
using namespace cbor::tags::literals;
struct A { std::string a; };
auto &&tagged = make_tag_pair(140_tag, A{"Hello, World!"});
```


### 3. Static Tags
This is the same as inline tags, but the tag value is a static member of the struct static_tag<N>.
It is also the same as defining the literal 140_tag. The primary purpose is so that you can tag a struct without modifying it, by making a pair with the tag and the struct. But you can also inline it:
```cpp
struct StaticTagged {
    static_tag<140> cbor_tag;
    std::optional<std::string> data;
};
```

### 4. Dynamic Tags
Dynamic can be set at runtime, will return error if it does not match tag on the buffer when decoding.
Note that this means the tag byte(s) can not be optimized away in the resulting structure.
```cpp
struct DynamicTagged {
    dynamic_tag<uint64_t> cbor_tag;
    std::optional<std::string> data;
};
```

## 🔄 Automatic Reflection

The C++20 fallback reflects aggregates with up to 24 members by default.
Supported aggregate members can be nested. All reflection backends expose the same API.

`to_tuple(record)` borrows the fields of an lvalue. Keep the record alive while
using the tuple. Assigning through a mutable field updates the record.

For a temporary or `std::move(record)`, the tuple owns the values of ordinary
members and `T&&` members. The C++20 fallback and native reflection preserve
`T&` and `const T&` members as references. Keep their referents alive while
using the tuple. Boost.PFR moves or copies the referents into the tuple,
which can move from an object referenced by a `T&` member.

```cpp
struct A42 {
    static_tag<42> cbor_tag;
    std::string    name;
};

const auto  a42   = A42{{/*42*/}, "John Doe"};
const auto &tuple = to_tuple(a42);

std::vector<uint8_t> buffer;
auto                 enc = make_encoder(buffer);
std::apply([&enc](const auto &...args) { (enc.encode(args), ...); }, tuple);
//...

```
> [!IMPORTANT]
> The encoder and decoder call operators apply the tuple for you and stop at the first error.

To reflect up to 32 members with the C++20 fallback, configure and build with a custom range.

```sh
cmake -S . -B build -DCBOR_TAGS_BUILD_TOOLS=ON -DCBOR_TAGS_REFLECTION_RANGES=1:32
cmake --build build
```

CMake generates the header in the build directory. Link to `cbor::tags` to use the selected range.
With `CBOR_TAGS_INSTALL=ON`, the installed package uses the same range.
The source headers retain the default `1:24` range.

Use an explicit encoder and decoder for records containing bit-fields.
The C++20 fallback and native reflection reject bit-fields. Boost.PFR cannot
reliably detect them and may return references to temporary copies.

With native C++26 reflection, `to_tuple` treats a fixed-size C array as one
field. For example, an `int values[3]` member yields an `int (&)[3]` for a
mutable lvalue and an owning `std::array<int, 3>` for a temporary. Each
additional dimension becomes a nested `std::array` in the owning tuple.

The C++20 fallback does **not support fixed-size C array members**.
Prefer `std::array` when you control the type.

```cpp
struct Record {
    std::array<int, 3> values;
    int id;
};
```

To keep the C array layout with the C++20 fallback, provide explicit encode
and decode methods that expose the elements through a span. The same approach
works for raw pointers when you know the element count.

```cpp
namespace ct = cbor::tags;

struct Record {
    int values[3];
    int id;

    template <typename Encoder> auto encode(Encoder &enc) const {
        return enc(ct::wrap_as_array{std::span{values}, id});
    }
    template <typename Decoder> auto decode(Decoder &dec) {
        auto elements = std::span{values};
        return dec(ct::wrap_as_array{elements, id});
    }
};
```

The regression examples are in [`test/test_reflection_array_members.cpp`](test/test_reflection_array_members.cpp).

Native C++26 reflection is explicit and opt-in for now. When consuming code is compiled with `__cpp_impl_reflection >= 202506L`, `to_tuple(...)` uses `std::meta` to enumerate aggregate members directly. GCC currently requires `-std=gnu++26 -freflection`. Configure this project with `-DCBOR_TAGS_USE_STD_REFLECTION=ON` to build and run the tests with native reflection enabled.

Named-map reflection can also be enabled in C++20 with Boost.PFR field names. Configure with `-DCBOR_TAGS_USE_BOOST_PFR_NAMES=ON`, or define `CBOR_TAGS_USE_BOOST_PFR_NAMES=1` before including cbor_tags headers. This requires Boost.PFR with `<boost/pfr/core_name.hpp>` and `BOOST_PFR_CORE_NAME_ENABLED` (Boost 1.84 or newer). 

> [!NOTE]
> Installed **cbor_tags** export the compile definition and Boost dependency only when they were built with the Boost.PFR names option enabled.

CDDL maps enums to their underlying `bool`, `uint` or `int` type. To emit [named enum choices](doc/cddl_handling.md#enum-names), use native C++26 reflection or enable magic_enum in C++20.

For C++20, configure with `-DCBOR_TAGS_USE_MAGIC_ENUM_NAMES=ON`, or define `CBOR_TAGS_USE_MAGIC_ENUM_NAMES=1` before including `cbor_tags/extensions/cbor_visualization.h`. The CMake option requires a `magic_enum` package config that exports `magic_enum::magic_enum`. Installed packages export the compile definition and dependency only when built with this option.

## 🏷️ Annotating CBOR Buffers

Use `buffer_annotate` to see the bytes of each CBOR item and
`buffer_diagnostic` to see its value in diagnostic notation. Both functions
append to an output buffer.

In this example, tag 24 wraps a byte string containing the encoded array
`[1, 2]`. The program prints a plain hex view, then the diagnostic notation
for the tagged item and its payload separately. The outer brackets on each
diagnostic line enclose the sequence of top-level items.

```cpp
#include <cbor_tags/extensions/cbor_visualization.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <span>
#include <string>

namespace ct = cbor::tags;

int main() {
    constexpr std::array<std::uint8_t, 6> data{0xd8, 0x18, 0x43, 0x82, 0x01, 0x02};

    std::string output;
    ct::buffer_annotate(data, output, {.mode = ct::AnnotationMode::no_annotation});

    const ct::DiagnosticOptions compact{.row_options = {.format_by_rows = false}};
    ct::buffer_diagnostic(data, output, compact);
    output += '\n';

    // In this example the last three bytes are the byte string's payload.
    ct::buffer_diagnostic(std::span{data}.last<3>(), output, compact);
    std::cout << output << '\n';
}
```

```text
d8 18
   43
      820102
[24(h'820102')]
[[1, 2]]
```

By default, `buffer_annotate` uses smart mode to add a column describing
each value. This example starts the comments at column 13 for a small
indefinite-length map.

```cpp
#include <cbor_tags/extensions/cbor_visualization.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <string>

int main() {
    constexpr std::array<std::uint8_t, 12> data{
        0xbf, 0x63, 0x46, 0x75, 0x6e, 0xf5, 0x63, 0x41, 0x6d, 0x74, 0x21, 0xff
    };

    std::string annotation;
    cbor::tags::buffer_annotate(data, annotation, {.annotation_column = 13});
    std::cout << annotation;
}
```

```text
bf           # map(*)
   63        #   text(3)
      46756e #     "Fun"
   f5        #   true, simple(21)
   63        #   text(3)
      416d74 #     "Amt"
   21        #   negative(-2)
   ff        #   break
```

In smart mode, headers are padded to `annotation_column`. Text and byte string
payload bytes wrap before that column so the annotation stays aligned. Malformed
CBOR, excessive nesting, configured input/output size limits, and layouts too
narrow to show data without truncation throw `std::runtime_error`. Set
`.mode = AnnotationMode::no_annotation` to request the plain hex view.
Invalid UTF-8 text payloads render as `non-utf8(N)`, where `N` is byte length.

The same visualization helpers are available from the optional CLI tool. Build
it with `-DCBOR_TAGS_BUILD_CLI=ON`:

```bash
cmake -B build -G Ninja -DCBOR_TAGS_BUILD_CLI=ON
cmake --build build --target cborctl
```

The CLI requires explicit input encoding, accepts data as an argument or on
stdin, and supports both standard and URL-safe base64:

```bash
# Smart annotation from hex
cborctl annotate --input hex --annotation-column 13 bf6346756ef563416d7421ff

# Diagnostic notation from base64 on stdin
printf 'Ymhp\n' | cborctl diagnostic --input base64

# URL-safe base64 that starts with '-' needs -- to end option parsing
cborctl annotate --input base64 -- -n-AAAA

# Hex input may contain whitespace and # comments
cborctl annotate --input hex 'bf 63 46756e # "Fun"
f5 63 416d74 21 ff'

# Mark invalid text-string UTF-8 in diagnostic output
cborctl diagnostic --input hex --no-format-by-rows --check-tstr-utf8 62c328
```

The last command prints `non-utf8(2)` and exits with status 0. The diagnostic
option marks invalid text without rejecting it. Use `validate_item` or strict
`walk_item` when invalid UTF-8 must fail validation.

## 🤝 CDDL Schema Generation
Generate a CDDL schema with `cddl::schema_to<T>`, for example for struct `A`:
```cpp
namespace ct = cbor::tags;
namespace cddl = ct::cddl;

struct B {
    static constexpr std::uint64_t cbor_tag = 140;
    std::vector<std::byte>         a;
    std::map<int, std::string>     b;
};

struct C {
    ct::static_tag<141> cbor_tag;
    int              a;
    std::string      b;
    std::optional<B> c;
};
struct A {
        uint32_t                       a1;
        ct::negative                   aminus;
        int                            a;
        double                         b;
        float                          c;
        bool                           d;
        std::string                    e;
        std::vector<std::byte>         f;
        std::map<int, std::string>     g;
        std::variant<int, std::string> h;
        std::optional<int>             i;
        B                              j;
        C                              k;
};

fmt::memory_buffer buffer;
cddl::schema_to<A>(buffer, {.row_options = {.format_by_rows = false}});
fmt::print("Concise Data Definition: \n{}\n", fmt::to_string(buffer));
```

Should output:
```
A = [uint, nint, int, float64, float32, bool, tstr, bstr, {* int => tstr}, int / tstr, int / null, B, C]
C = #6.141([int, tstr, B / null])
B = #6.140([bstr, {* int => tstr}])
```
Structs can also be encoded as maps where each key is the C++ field name.
For example, a `Person` struct can be encoded as:

```text
{"age": 42, "name": "Ada", "employer": "Coretura"}
```

See [named maps](doc/cxx26_named_maps.md) for serialization,
deserialization, CDDL, and exact output examples.

Standards coverage is tracked in [`doc/cddl_standard_coverage.md`](doc/cddl_standard_coverage.md).

### Smart Pointer Codecs
Smart pointer support is opt-in through `cbor_tags/codec/unique_ptr.h` and
`cbor_tags/codec/shared_ptr.h`.
`codec::unique_ptr` writes a `std::unique_ptr<T>` as plain `null` or `T`.
`codec::shared_ptr` preserves shared identity: repeated pointers decode to the
same object.

```cpp
#include "cbor_tags/cbor_decoder.h"
#include "cbor_tags/cbor_encoder.h"
#include "cbor_tags/codec/unique_ptr.h"
#include "cbor_tags/codec/shared_ptr.h"

#include <cstddef>
#include <memory>
#include <vector>

using namespace cbor::tags;
using namespace cbor::tags::smart_ptr;

std::vector<std::byte> buffer;

auto value = std::make_shared<int>(42);
std::vector<std::shared_ptr<int>> sent{value, value};

auto enc = make_encoder<codec::shared_ptr>(buffer);
if (!enc(sent)) return 1;

std::vector<std::shared_ptr<int>> received;
auto dec = make_decoder<codec::shared_ptr>(buffer);
if (!dec(received)) return 1;

// received[0].get() == received[1].get(): both point to the same int.
```

The first pointer uses tag 28 and later references use tag 29. The table belongs
to the encoder or decoder and persists across calls until
`reset_shared_ptr_scope()` is called. Applications may instead provide a
user-owned table through `set_shared_ptr_scope()`.

See [Smart Pointer Codecs](doc/smart_pointers.md) for exact CBOR, compatible
user-defined pointer types, scopes, CDDL, failure state, and variant rules.
See [Codec Extensions](doc/codec_extensions.md) for the general opt-in extension
pattern.


## ✅ Requirements

| Mode | Configuration | Third-party consumer dependencies |
|---|---|---|
| C++20 (default) | No additional options | fmt 11.0.2+, nameof 0.10.4+ |
| C++20 encode/decode core | `CBOR_TAGS_CORE_ONLY=ON` | None |
| C++23 | `CBOR_TAGS_USE_STD_EXPECTED=ON` | fmt 11.0.2+, nameof 0.10.4+ |
| C++26 STL-only | `CBOR_TAGS_STL_ONLY=ON` | None |

The built-in expected header also works independently of the codec. See
[Expected](doc/expected.md) for its C++23 API, examples, and backend selection.

The C++26 STL-only mode uses `std::expected`, `std::format`, and `std::meta`.
It currently requires GCC 16 with `-std=gnu++26 -freflection`; the CMake option
enables the required standard-library backends automatically.

Optional C++20 name support adds dependencies only when enabled:

- Named-map field names use Boost.PFR 1.84+ with
  `CBOR_TAGS_USE_BOOST_PFR_NAMES=ON`.
- Named CDDL enum values use magic_enum 0.9.7+ with
  `CBOR_TAGS_USE_MAGIC_ENUM_NAMES=ON`.

The library is tested with GCC 12-16, LLVM/Clang 17-22, Visual Studio Clang-CL,
MSVC-latest, AppleClang 16/26, and QCC 12.2 for QNX SDP 8.
CMake 3.23+ is required for raw `cmake -S/-B` builds, 3.25+ for tests,
benchmarks, or installed packages, and 3.31+ for the checked-in presets.
QNX SDP 8 cross-compilation is documented in the [QNX guide](doc/qnx.md).

## 📦 Installation

The full `cbor::tags` target includes diagnostic output and CDDL generation.
For C++20 encoding and decoding without fmt or nameof, set
`CBOR_TAGS_CORE_ONLY=ON` and link to `cbor::core`.

To build the [quick start](#-quick-start) with FetchContent, put the source
tree containing this README in a `cbor_tags/` subdirectory of your application.
Save the following `CMakeLists.txt` alongside the application's `main.cpp`.
CMake checks for installed packages before downloading missing dependencies.
Set `CBOR_TAGS_OFFLINE=ON` at configure time to require installed dependencies.

```cmake
cmake_minimum_required(VERSION 3.25)
project(cbor_message LANGUAGES CXX)

include(FetchContent)
FetchContent_Declare(cbor_tags SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/cbor_tags")
FetchContent_MakeAvailable(cbor_tags)

add_executable(cbor_message main.cpp)
target_compile_features(cbor_message PRIVATE cxx_std_20)
target_link_libraries(cbor_message PRIVATE cbor::tags)
```

### Release Artifacts

The `cbor_tags-X.Y.Z.tar.gz` and `cbor_tags-X.Y.Z.zip` archives contain the
source tree for the tagged commit. A signed manifest binds the archives,
their SHA-256 and SHA-512 checksums, and the SPDX SBOM to that commit.
See [Releases](doc/releases.md) for the trusted key fingerprint and verification
instructions.

To build directly from source, extract either archive into your project
directory and replace `X.Y.Z` with the release version in your `CMakeLists.txt`.

```cmake
add_subdirectory(cbor_tags-X.Y.Z EXCLUDE_FROM_ALL)

add_executable(my_target main.cpp)
target_link_libraries(my_target PRIVATE cbor::tags)
```

### Install a CMake Package

To use `find_package(cbor_tags REQUIRED)`, install the library first. Installation
requires CMake 3.25 or newer and, for the default C++20 build, the CMake
packages for fmt and nameof. To install offline, run these commands from the
root of the checkout or extracted source archive. Set `CMAKE_PREFIX_PATH`
to the dependency installation prefix if it is outside CMake's search paths.

```bash
cmake -S . -B build -DCBOR_TAGS_INSTALL=ON -DCBOR_TAGS_OFFLINE=ON
cmake --build build
cmake --install build --prefix "$HOME/.local"
```

For a core-only installation, add `-DCBOR_TAGS_CORE_ONLY=ON` to the configure
command. The core includes the C++20 expected backend and built-in aggregate
reflection. Optional debug logging with `CBOR_TAGS_DEBUG=ON` requires fmt in
C++20. Generating a custom reflection header needs fmt only at build time.

Use the installation prefix when [configuring your application](#-cmake-integration).
Omit `--prefix` to install to CMake's default location.

Offline mode supports the full library, CLI, reflection generator and installed
optional backends. Missing packages fail at configure time. Tests, benchmarks
and the clang-tidy target fetch development dependencies and require online mode.
Release packaging with `CBOR_TAGS_ENABLE_CPACK` or `CBOR_TAGS_ENABLE_SBOM`
also needs the installed `target_install_package` 7.1.0 package when offline.

For C++23 applications using `std::expected`, select that backend at configure time.

```bash
cmake -B build \
  -DCMAKE_CXX_STANDARD=23 \
  -DCMAKE_CXX_STANDARD_REQUIRED=ON \
  -DCBOR_TAGS_INSTALL=ON \
  -DCBOR_TAGS_USE_STD_EXPECTED=ON
```

For the full API without third-party dependencies, use the C++26 STL-only preset.

```bash
cmake --preset=release-cxx26-stl-only
cmake --build --preset=release-cxx26-stl-only
cmake --install build/release-cxx26-stl-only
```

This mode requires a compiler with C++26 static reflection support. The current
CI path uses GCC on Fedora with `-std=gnu++26 -freflection`.

### Package managers

Conan and vcpkg provide options for the full library.

```bash
conan install . -o cbor-tags/*:std_expected=True -s compiler.cppstd=23
conan install . -o cbor-tags/*:stl_only=True -s compiler.cppstd=26
conan install . -o cbor-tags/*:boost_pfr_names=True
conan install . -o cbor-tags/*:magic_enum_names=True
conan install . -o cbor-tags/*:cwt_openssl=True
vcpkg install --x-no-default-features --x-feature=stl-only
vcpkg install --x-feature=boost-pfr-names
vcpkg install --x-feature=magic-enum-names
vcpkg install --x-feature=cwt-openssl
```

When using vcpkg to install optional dependencies, configure `cbor_tags`
with the matching CMake option.

## 💡 CMake Integration

Both full and core-only [CMake installations](#install-a-cmake-package)
provide a `core` component for encoding, decoding and codecs. Requesting this
component loads only the dependencies of enabled core features such as
Boost.PFR.

```cmake
find_package(cbor_tags CONFIG REQUIRED COMPONENTS core)

add_executable(my_target main.cpp)
target_link_libraries(my_target PRIVATE cbor::core)
```

For diagnostic output, CDDL generation or the CWT targets, request the
`tags` component. A full installation also provides it when you omit the
component list.

```cmake
find_package(cbor_tags CONFIG REQUIRED COMPONENTS tags)

add_executable(my_target main.cpp)
target_link_libraries(my_target PRIVATE cbor::tags)
```

If your application can use either target, request
`find_package(cbor_tags CONFIG REQUIRED COMPONENTS core OPTIONAL_COMPONENTS tags)`.
This imports `cbor::core` when only the core dependencies are available.
Check `cbor_tags_tags_FOUND` before linking to `cbor::tags`.

Point `CMAKE_PREFIX_PATH` at the installation prefix containing the package
config. The extracted source tree alone has no `cbor_tagsConfig.cmake`.

```bash
cmake -S . -B build -DCMAKE_PREFIX_PATH="$HOME/.local"
cmake --build build
```

For bounded object fields, PMR allocation containment, and their CDDL, see
[resource-limited decoding](doc/decoder_resource_limits.md#bounded-objects-pmr-and-cddl).

## Project Status

The core encoder/decoder, tags, variants, CDDL generation, size bounds, and
opt-in extension codecs are supported and covered by CI.

Range wrappers, borrowed and encoded views, lazy tag scanning, and segmented output
remain experimental; their current contracts are documented in
[Experimental Range And Segment APIs](doc/experimental_ranges.md). Planned work
is tracked in [GitHub issues](https://github.com/jkammerland/cbor_tags/issues)
instead of a static README checklist.

## CWT and COSE extensions

See the [CWT and COSE guide](doc/experimental_cwt.md) for experimental token and
signature APIs, supported standards, and examples.

## 📚 Documentation

Additional docs:

- [CBOR Conformance](doc/conformance.md)
- [Schema-bound tagged byte strings (`codec::custom_1`)](doc/custom_codec_1.md)
- [Encoder And Decoder Options](doc/options.md)
- [Codec Extensions](doc/codec_extensions.md)
- [CWT and COSE owning and borrowed models](doc/cwt.md)
- [Standard and Boost container interoperability](doc/container_interoperability.md)
- [RFC 8746 Typed Arrays](doc/rfc8746_typed_arrays.md)
- [Smart Pointer Codecs](doc/smart_pointers.md)
- [C++26 indirect and polymorphic value codecs](doc/cxx26_value_wrappers.md)
- [Status errors](doc/status_errors.md)
- [Decoder contract](doc/decoder_resource_limits.md#decoder-contract)
- [Resource-limited decoding: PMR, `bounded_size`, and CDDL](doc/decoder_resource_limits.md#bounded-objects-pmr-and-cddl)
- [Experimental Range And Segment APIs](doc/experimental_ranges.md)
- [QNX 8 cross-compilation](doc/qnx.md)
- [Releases](doc/releases.md)
- [Testing](doc/testing.md)

There are many types of cbor objects defined, the major types are:

| Major Type | Meaning                 | Content               |
|------------|-------------------------|-----------------------|
| 0          | unsigned integer N      | -                     |
| 1          | negative integer -1-N   | -                     |
| 2          | byte string N bytes     | -                     |
| 3          | text string N bytes     | UTF-8 text            |
| 4          | array N data items      | elements              |
| 5          | map 2N data items       | key/value pairs       |
| 6          | tag of number N         | 1 data item           |
| 7          | simple/float            | -                     |

The library name cbor_tags refers to the focus on handling tagged types(6) in a user friendly way. 

"A tagged data item ("tag") whose tag number, an integer in the range 0..2^64-1 inclusive, is the argument and whose enclosed data item (tag content) is the single encoded data item that follows the head. See [RFC8949#tags](https://www.rfc-editor.org/rfc/rfc8949.html#tags)"

**This means that if you want to make an object for public use, you can define the exact serialization of that object and tag it.**

### IANA Tag Registry
Please see the public online database of [tags](https://www.iana.org/assignments/cbor-tags/cbor-tags.xhtml), where the tags are grouped as follows:

| Tag Range                   | How to Register         |
|-----------------------------|-------------------------|
| 0-23                        | Standards Action        |
| 24-32767                    | Specification Required  |
| 32768-18446744073709551615  | First Come First Served |


- Supports encoding and decoding of various CBOR data types according to [RFC8949](https://datatracker.ietf.org/doc/html/rfc8949) 
- CDDL [RFC8610](https://datatracker.ietf.org/doc/html/rfc8610) support for defining custom data structures

Additional focused examples and design notes live under [`doc/`](doc/), including codec extensions, typed arrays, smart pointers, CDDL handling, and named maps.

## Testing Performance and Benchmarks

Tests can be built after configuring with `-DCBOR_TAGS_BUILD_TESTS=ON`, which will create a target called `tests`. This is what the CI currently runs for all supported compilers/platforms.

To run clang-tidy on the headers included by
[`tools/cbor_tags_tidy.cpp`](tools/cbor_tags_tidy.cpp), use CMake 3.25 or newer
in an online development build.

```bash
cmake -S . -B build/tidy -G Ninja -DCBOR_TAGS_TIDY_TARGET=ON
cmake --build build/tidy --target tidy-cbor_tags_tidy
```

To include test sources, add `-DCBOR_TAGS_BUILD_TESTS=ON` and
`-DCBOR_TAGS_TIDY_TESTS=ON` at configure time. Run
`cmake --build build/tidy --target tidy` to check both targets.

Opt-in interoperability tests are available for CBOR behavior across other
stacks. The `nlohmann/json` and Glaze tests cover cross-stack CBOR reads and
known mismatch cases such as CBOR tags, duplicate keys, and typed arrays. The
Rust `cbor-diag` test validates CBOR bytes generated by `cbor_tags` through
`parse_hex`, `parse_bytes`, diagnostic notation round-tripping, and malformed
edge cases.

```bash
cmake --workflow --preset=debug-interop
```

Or configure the options directly:

```bash
cmake -S . -B build/interop-tests -G Ninja \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCBOR_TAGS_BUILD_TESTS=ON \
  -DCBOR_TAGS_BUILD_INTEROP_TESTS=ON \
  -DCBOR_TAGS_INTEROP_NLOHMANN=ON \
  -DCBOR_TAGS_INTEROP_GLAZE=ON \
  -DCBOR_TAGS_INTEROP_CBOR_DIAG=ON
cmake --build build/interop-tests --parallel
ctest --test-dir build/interop-tests --output-on-failure
```

The benchmarks can be run by configuring with `-DCBOR_TAGS_BUILD_BENCHMARKS=ON`.
This creates targets for the encoder, decoder, ranges, RFC 8746 typed arrays,
and the `codec::custom_1` comparison suite.

```bash
cmake -S . -B build-bench -G Ninja -DCMAKE_BUILD_TYPE=Release -DCBOR_TAGS_BUILD_BENCHMARKS=ON
cmake --build build-bench --target bench_encoder
cmake --build build-bench --target bench_decoder
cmake --build build-bench --target bench_ranges
cmake --build build-bench --target bench_typed_arrays
cmake --build build-bench --target bench_custom_codec_1
./build-bench/benchmarks/custom_codec_1/bench_custom_codec_1
```

`bench_custom_codec_1` compares the extension against the default CBOR codec for
fixed tagged aggregate and numeric-vector payloads. It also includes RFC 8746
typed-array rows for the same homogeneous numeric vectors, including borrowed
segment encode and borrowed-view decode paths.

Use release builds for timing numbers and run benchmark executables directly
when collecting results. The regular CI test path still builds and runs the
unit test target.

### Linux fuzz testing

See the [FuzzTest suite](fuzz/README.md) for ASan campaigns and source coverage.

### Test Logging

Unit tests rely on doctest's `INFO` context for diagnostics, so log lines now surface only when an assertion fails. Set the environment variable `CBOR_TAGS_TEST_LOGS=1` to force the helper logs to emit immediately via `MESSAGE`, for example:

```bash
CBOR_TAGS_TEST_LOGS=1 ./build/test/tests --reporter=console
```

Leave the variable unset (default) to keep passing runs quiet while still capturing context on failures.

## Resumable codecs

Bind caller-owned storage once, append input or provide output capacity while
the codec is suspended, then call `resume()` without arguments. See
[resumable encoding and decoding](doc/resumable.md) for the storage contract,
coroutine consumers, generators, validation, and custom sources and output
buffers. The [standalone ring example](examples/46_resumable_ring.cpp)
demonstrates encoding and decoding with bounded storage, wraparound and
committed-prefix reclamation, and passes a byte string larger than the ring
through a sink.

## 📄 License

This project is licensed under the MIT License - see the [LICENSE](LICENSE) file for details.

---
