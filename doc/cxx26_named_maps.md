# Named Maps

Named maps encode a struct as a CBOR map using reflected C++ member names as
text-string keys. This requires named reflection, either C++26 static reflection
or the C++20 Boost.PFR field-name backend.

Enable one of the named-reflection backends:

```bash
cmake -B build -DCBOR_TAGS_USE_STD_REFLECTION=ON
cmake -B build -DCBOR_TAGS_USE_BOOST_PFR_NAMES=ON
```

The Boost.PFR backend requires Boost 1.84 or newer, `<boost/pfr/core_name.hpp>`,
and `BOOST_PFR_CORE_NAME_ENABLED`.

All examples below assume:

```cpp
using namespace cbor::tags;
```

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

The encoded CBOR bytes are:

```text
a363616765182a646e616d656341646168656d706c6f7965726641636d65436f
```

Generate CDDL for the same shape:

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

Output:

```cddl
person = {age: int, name: tstr, employer: tstr}
```

## Decode Behavior

```cpp
// input contains {"name": "Ada", "employer": "AcmeCo", "age": 42}
Person decoded{};
auto dec = make_decoder(input);
if (!dec(as_named_map{decoded})) return 1;
```

Use definite text-string keys in any order. Chunked keys are outside the
named-map contract. Decoding rejects missing required keys and duplicate
keys. Unknown keys require an extension field.

For a fixed `std::optional<T>` field, a missing key leaves the optional
disengaged, even if it held a value before decoding. A present key decodes
as `T`. For example, `std::optional<std::string>` rejects CBOR `null`.
With [`codec::unique_ptr`](smart_pointers.md#unique-ownership),
`std::optional<std::unique_ptr<int>>` accepts `null` and holds an empty pointer.

## Optional Fields, Groups, And Extension Keys

```cpp
struct NameComponents {
    // Empty optionals are omitted from the encoded map.
    std::optional<std::string> firstName;
    std::optional<std::string> familyName;
};

using NameComponentsGroup = as_named_group<NameComponents>;
using StringExtensions = as_named_extension<std::map<std::string, std::string>>;

struct PersonalData {
    std::optional<std::string> displayName;

    // Flatten firstName and familyName into the enclosing map.
    NameComponentsGroup NameComponents;
    std::optional<std::uint32_t> age;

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

The encoded CBOR bytes are:

```text
a36966697273744e616d656341646163616765182a686e69636b6e616d6563616365
```

Generate CDDL:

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

Output:

```cddl
PersonalData = {? displayName: tstr, NameComponents, ? age: uint, * tstr => tstr}
NameComponents = (? firstName: tstr, ? familyName: tstr)
```

`as_named_group` flattens `firstName` and `familyName` into the enclosing
map. The compiler requires unique fixed names and at most one
`as_named_extension` after flattening. Each nested `as_named_map` has its
own scope.

The decoder clears the extension map before reading entries. Here it stores
`"ace"` under `data.extensions.value_["nickname"]`. Use owning keys such as
`std::string` for non-contiguous or resumable input. Borrowed keys such as
`std::string_view` require contiguous input that stays alive and unchanged.

Extension keys must be unique under the extension map's key comparison, even
with a `std::multimap`. They must also differ from every fixed name, including
omitted optionals and flattened fields. Both ordinary and resumable encoders
and decoders reject duplicates.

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
    std::optional<std::string> timezone;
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

Generate CDDL:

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

Output:

```cddl
AccountProfile = {accountId: tstr, owner, location, roles: [* tstr], counters: {* tstr => uint}, ? active: bool, * tstr => tstr}
location = (office: tstr, country: tstr, ? timezone: tstr)
owner = (? givenName: tstr, ? familyName: tstr)
```

`office` and `country` are required. The optional `timezone` may be absent.
