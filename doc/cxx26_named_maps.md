# Named Maps

Named maps use the member names of a struct as CBOR text keys.
Choose one reflection backend.

```bash
# C++26 static reflection
cmake -B build -DCBOR_TAGS_USE_STD_REFLECTION=ON

# C++20 with Boost.PFR 1.84 or newer and field names enabled
cmake -B build -DCBOR_TAGS_USE_BOOST_PFR_NAMES=ON
```

<details>
<summary>Headers and namespaces for the examples</summary>

```cpp
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/unique_ptr.h>
#include <cbor_tags/extensions/cbor_visualization.h>
#include <fmt/format.h>

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using namespace cbor::tags;
using namespace std::string_view_literals;
```

</details>

## Basic Example

```cpp
struct Person {
    int age;
    std::string name;
    std::string employer;
};

Person person{
    .age = 42,
    .name = "Ada",
    .employer = "AcmeCo",
};

std::vector<std::byte> output;
auto enc = make_encoder(output);

// Encodes as:
//
// {
//   "age": 42,
//   "name": "Ada",
//   "employer": "AcmeCo"
// }
if (!enc(as_named_map{person})) return 1;
```

Encoded bytes

```text
a363616765182a646e616d656341646168656d706c6f7965726641636d65436f
```

Generate the CDDL schema for the same record.

```cpp
fmt::memory_buffer schema;

cddl::schema_to<as_named_map<Person>>(
    schema,
    {
        .row_options = {.format_by_rows = false},
        .root_name = "person",
    });

fmt::print("{}\n", fmt::to_string(schema));
```

```cddl
person = {age: int, name: tstr, employer: tstr}
```

## Decode Behavior

The sender can put the keys in any order. Each key must be a definite-length
text string. The decoder rejects duplicate keys and missing required fields.
Unknown keys require an extension field.

```cpp
// The sender puts the name first. Person declares age first.
std::vector<std::byte> input;
auto sender = make_encoder(input);
if (!sender(as_map{3}, "name"sv, "Ada"sv, "employer"sv, "AcmeCo"sv, "age"sv, 42)) return 1;

Person decoded{};
auto dec = make_decoder(input);
if (!dec(as_named_map{decoded})) return 1;
assert(decoded.age == 42 && decoded.name == "Ada" && decoded.employer == "AcmeCo");
```

### Missing key

When you reuse a destination, an omitted key clears the previous optional value.

```cpp
struct Contact {
    std::optional<std::string> nickname;
};

// The next contact has no nickname. Its map is empty.
Contact next{};
std::vector<std::byte> missing;
auto writeContact = make_encoder(missing);
if (!writeContact(as_named_map{next})) return 1;

Contact contact{.nickname = "ace"};
auto readContact = make_decoder(missing);
if (!readContact(as_named_map{contact})) return 1;
assert(!contact.nickname.has_value());
```

### Explicit null

If the key is present, the decoder reads the contained type. A nickname
stored as a string requires text.

```cpp
// {"nickname": null}
std::vector<std::byte> update;
auto writeUpdate = make_encoder(update);
if (!writeUpdate(as_map{1}, "nickname"sv, nullptr)) return 1;

auto readText = make_decoder(update);
const auto result = readText(as_named_map{contact});
assert(!result && result.error() == status_code::no_match_for_tstr_on_buffer);
```

An address book update might use a missing key to leave the nickname alone
and an explicit null to remove it. Decode the same bytes with the
[unique pointer codec](smart_pointers.md#unique-ownership) to distinguish the two.

```cpp
struct ContactUpdate {
    std::optional<std::unique_ptr<std::string>> nickname;
};

ContactUpdate change{};
auto readUpdate = make_decoder<codec::unique_ptr>(update);
if (!readUpdate(as_named_map{change})) return 1;

// The sender explicitly cleared the nickname.
assert(change.nickname.has_value());
assert(*change.nickname == nullptr);

// The sender requested no change.
auto other = make_decoder<codec::unique_ptr>(missing);
if (!other(as_named_map{change})) return 1;
assert(!change.nickname.has_value());
```

## Optional Fields, Groups, And Extension Keys

```cpp
struct NameComponents {
    // Empty optionals are omitted from the encoded map.
    std::optional<std::string> firstName{};
    std::optional<std::string> familyName{};
};

using NameComponentsGroup = as_named_group<NameComponents>;
using StringExtensions = as_named_extension<std::map<std::string, std::string>>;

struct PersonalData {
    std::optional<std::string> displayName{};

    // Flatten firstName and familyName into the enclosing map.
    NameComponentsGroup NameComponents;
    std::optional<std::uint32_t> age{};

    // Keep extra keys such as "nickname" when forwarding this record.
    StringExtensions extensions;
};

PersonalData data{
    .NameComponents = NameComponentsGroup{
        NameComponents{
            .firstName = std::string{"Ada"},
        },
    },
    .age = 42,
    .extensions = StringExtensions{
        {
            {"nickname", "ace"},
        },
    },
};

std::vector<std::byte> output;
auto enc = make_encoder(output);

// Encodes as one flat map:
//
// {
//   "firstName": "Ada",
//   "age": 42,
//   "nickname": "ace"
// }
if (!enc(as_named_map{data})) return 1;
```

Encoded bytes

```text
a36966697273744e616d656341646163616765182a686e69636b6e616d6563616365
```

### Reading extension keys

The decoder clears the extension map before collecting unknown keys.
The first name belongs to the group, so only the nickname goes into the map.

```cpp
PersonalData received{};
received.extensions.value_["team"] = "compiler";

auto dec = make_decoder(output);
if (!dec(as_named_map{received})) return 1;

assert(received.NameComponents.value_.firstName == "Ada");
assert(!received.displayName.has_value());
assert(received.extensions.value_.size() == 1);
assert(received.extensions.value_.at("nickname") == "ace");
```

Use owning keys for resumable decoding or non-contiguous input.
Borrowed keys require a contiguous buffer that stays alive and unchanged.

```cpp
using OwnedKeys = as_named_extension<std::map<std::string, std::string>>;
using BorrowedKeys = as_named_extension<std::map<std::string_view, std::string>>;
```

### Duplicate keys

The compiler checks that the flattened map has unique field names and at
most one extension field. A nested named map has its own set of keys.

An extension cannot reuse a field name, even when the field is omitted.

```cpp
// The group reserves familyName even though Ada has no family name on file.
data.extensions.value_["familyName"] = "Lovelace";

std::vector<std::byte> rejected;
auto writer = make_encoder(rejected);
const auto result = writer(as_named_map{data});
assert(!result);
```

Ordinary and resumable encoders and decoders reject duplicate extension
keys according to the map's key comparison, even for a multimap.

### Group schema

```cpp
fmt::memory_buffer schema;

cddl::schema_to<as_named_map<PersonalData>>(
    schema,
    {
        .row_options = {.format_by_rows = false},
        .root_name = "PersonalData",
    });

fmt::print("{}\n", fmt::to_string(schema));
```

```cddl
PersonalData = {? displayName: tstr, NameComponents, ? age: uint, * tstr => tstr}
NameComponents = (? firstName: tstr, ? familyName: tstr)
```

## Larger Example

```cpp
struct AccountOwner {
    // Empty fields are omitted.
    std::optional<std::string> givenName;
    std::optional<std::string> familyName;
};

struct AccountLocation {
    // Required fields must be present when decoding.
    std::string office;
    std::string country;

    // Optional fields are omitted when empty.
    std::optional<std::string> timezone{};
};

using OwnerGroup = as_named_group<AccountOwner>;
using LocationGroup = as_named_group<AccountLocation>;
using Metadata = as_named_extension<std::map<std::string, std::string>>;

struct AccountProfile {
    std::string accountId;

    // Both groups are flattened into the same map as accountId.
    OwnerGroup owner;
    LocationGroup location;

    std::vector<std::string> roles;
    std::map<std::string, std::uint32_t> counters;
    std::optional<bool> active;

    // Extra text keys are decoded here as string values.
    Metadata metadata;
};

AccountProfile profile{
    .accountId = "acct-7",
    .owner = OwnerGroup{
        AccountOwner{
            .givenName = std::string{"Ada"},
            .familyName = std::string{"Lovelace"},
        },
    },
    .location = LocationGroup{
        AccountLocation{
            .office = "London",
            .country = "GB",
        },
    },
    .roles = {"admin", "writer"},
    .counters = {{"logins", 42}, {"projects", 3}},
    .active = true,
    .metadata = Metadata{
        {
            {"nickname", "ace"},
            {"team", "compiler"},
        },
    },
};

std::vector<std::byte> output;
auto enc = make_encoder(output);

// Encodes as one flat map:
//
// {
//   "accountId": "acct-7",
//   "givenName": "Ada",
//   "familyName": "Lovelace",
//   "office": "London",
//   "country": "GB",
//   "roles": ["admin", "writer"],
//   "counters": {"logins": 42, "projects": 3},
//   "active": true,
//   "nickname": "ace",
//   "team": "compiler"
// }
if (!enc(as_named_map{profile})) return 1;
```

The office and country are required. The sender can omit the time zone.

```cpp
AccountProfile received{};
auto dec = make_decoder(output);
if (!dec(as_named_map{received})) return 1;

const auto &location = received.location.value_;
assert(location.office == "London");
assert(location.country == "GB");
assert(!location.timezone.has_value());
```

### Account schema

```cpp
fmt::memory_buffer schema;

cddl::schema_to<as_named_map<AccountProfile>>(
    schema,
    {
        .row_options = {.format_by_rows = false},
        .root_name = "AccountProfile",
    });

fmt::print("{}\n", fmt::to_string(schema));
```

```cddl
AccountProfile = {accountId: tstr, owner, location, roles: [* tstr], counters: {* tstr => uint}, ? active: bool, * tstr => tstr}
location = (office: tstr, country: tstr, ? timezone: tstr)
owner = (? givenName: tstr, ? familyName: tstr)
```
