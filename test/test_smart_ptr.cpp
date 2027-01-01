#include "smart_ptr_scope_ref_test.h"
#include "test_util.h"

#include <array>
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/codec/shared_ptr.h>
#include <cbor_tags/codec/unique_ptr.h>
#include <cbor_tags/extensions/cbor_visualization.h>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace cbor::tags;
using namespace cbor::tags::smart_ptr;

namespace smart_ptr_test {

class encode_table {
  private:
    struct entry {
        shared_ptr_encode_key  key{};
        shared_ptr_entry_state state{shared_ptr_entry_state::encoding};
    };

  public:
    explicit encode_table(std::size_t limit = std::numeric_limits<std::size_t>::max()) : limit_(limit) {}

    void reserve(std::size_t count) { entries_.reserve(count); }
    void reset() { entries_.clear(); }

    [[nodiscard]] expected<shared_ptr_observation, status_code> observe(const shared_ptr_encode_key &key) {
        for (std::size_t index = 0; index < entries_.size(); ++index) {
            auto &entry = entries_[index];
            if (entry.key != key) {
                continue;
            }
            if (entry.state != shared_ptr_entry_state::complete) {
                return cbor::tags::unexpected<status_code>{status_code::error};
            }
            return shared_ptr_observation{.kind = shared_ptr_observation_kind::reference, .index = index};
        }

        if (entries_.size() >= limit_) {
            return cbor::tags::unexpected<status_code>{status_code::size_limit_exceeded};
        }

        const auto index = entries_.size();
        entries_.push_back(entry{.key = key, .state = shared_ptr_entry_state::encoding});
        return shared_ptr_observation{.kind = shared_ptr_observation_kind::first, .index = index};
    }

    [[nodiscard]] expected<void, status_code> observe_untracked() {
        if (entries_.size() >= limit_) {
            return cbor::tags::unexpected<status_code>{status_code::size_limit_exceeded};
        }
        entries_.push_back({});
        return {};
    }

    void mark_complete(std::size_t index) { entries_.at(index).state = shared_ptr_entry_state::complete; }

  private:
    std::vector<entry> entries_{};
    std::size_t        limit_{};
};

class decode_table {
  public:
    explicit decode_table(std::size_t limit = std::numeric_limits<std::size_t>::max()) : limit_(limit) {}

    void reserve(std::size_t count) { entries_.reserve(count); }
    void reset() { entries_.clear(); }

    [[nodiscard]] expected<std::size_t, status_code> insert(const shared_ptr_decode_entry &entry) {
        if (entries_.size() >= limit_) {
            return cbor::tags::unexpected<status_code>{status_code::size_limit_exceeded};
        }
        const auto index = entries_.size();
        entries_.push_back(entry);
        return index;
    }

    [[nodiscard]] expected<void, status_code> insert_untracked() {
        if (entries_.size() >= limit_) {
            return cbor::tags::unexpected<status_code>{status_code::size_limit_exceeded};
        }
        entries_.push_back({});
        return {};
    }

    [[nodiscard]] expected<shared_ptr_decode_entry, status_code> resolve(std::size_t index) {
        if (index >= entries_.size()) {
            return cbor::tags::unexpected<status_code>{status_code::error};
        }
        return entries_[index];
    }

    void mark_complete(std::size_t index) { entries_.at(index).state = shared_ptr_entry_state::complete; }

  private:
    std::vector<shared_ptr_decode_entry> entries_{};
    std::size_t                          limit_{};
};

static_assert(SharedPtrEncodeScope<encode_table>);
static_assert(SharedPtrDecodeScope<decode_table>);

struct partial_record {
    std::uint64_t first{};
    std::string   second;
};

struct single_field_record {
    std::uint64_t value{};
};

#if CBOR_TAGS_HAS_NAMED_REFLECTION
// Boost.PFR needs external linkage to look up field names on MSVC.
struct optional_pointer_record {
    std::optional<std::tuple<std::unique_ptr<int>>> item;
};
#endif

struct mutable_nullable_member {
    std::optional<int> item;
};

template <typename Self> struct wrap_nullable : codec::encoder_base<Self> {
    using codec::encoder_base<Self>::encode;

    void encode(mutable_nullable_member &value) { static_cast<Self &>(*this).encode(wrap_as_array{value.item}); }

  private:
    friend Self;
    wrap_nullable() = default;
};

template <typename Self> struct plain_wrap_nullable {
    void        encode(const mutable_nullable_member &value) { static_cast<Self &>(*this).encode(wrap_as_array{value.item}); }
    status_code decode(mutable_nullable_member &value) { return static_cast<Self &>(*this).decode(wrap_as_array{value.item}); }

  private:
    friend Self;
    plain_wrap_nullable() = default;
};

struct custom_nullable_member {
    std::optional<int> item;
};

template <typename Encoder> auto encode(Encoder &enc, const custom_nullable_member &value) { return enc(wrap_as_array{value.item}); }
template <typename Decoder> auto decode(Decoder &dec, custom_nullable_member &&value) { return dec(wrap_as_array{value.item}); }

struct tagged_record {
    static_tag<42> cbor_tag;
    std::uint64_t  value{};
};

struct ordinary_shareable {
    static_tag<28> cbor_tag;
    std::uint64_t  value{};
};

template <typename Self> struct count_raw_observations : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;
    unsigned seen{};

    template <typename Iterator> void observe_encoded_cbor_item(Iterator, Iterator) { ++seen; }

    status_code observe_decoded_cbor_tag(std::uint64_t) {
        ++seen;
        return status_code::success;
    }

  private:
    friend Self;
    count_raw_observations() = default;
};

template <typename Self> struct application_graph : codec::shared_ptr<Self> {
  private:
    friend Self;
    application_graph() = default;
};

template <typename Self> struct audit_graph : codec::shared_ptr<Self> {
    status_code observe_decoded_cbor_tag(std::uint64_t tag) {
        if (tag == 100)
            return status_code::unsupported_operation;

        return codec::shared_ptr<Self>::observe_decoded_cbor_tag(tag);
    }

  private:
    friend Self;
    audit_graph() = default;
};

template <typename Self> struct record_tags : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;
    std::vector<std::uint64_t> tags;

    // A reference-taking observer must not change the next observer's input.
    void observe_encoded_cbor_tag(std::uint64_t &tag) {
        tags.push_back(tag);
        tag = 0;
    }

    status_code observe_decoded_cbor_tag(std::uint64_t &tag) {
        observe_encoded_cbor_tag(tag);
        return status_code::success;
    }

  private:
    friend Self;
    record_tags() = default;
};

struct shared_envelope {
    ordinary_shareable value;
};

struct nested_envelope {
    bool                           tuple_header;
    std::shared_ptr<std::uint64_t> pointer;
};

template <typename Self> struct read_shared_value : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;
    unsigned calls{};

    status_code decode(shared_envelope &out) {
        auto &dec                = static_cast<Self &>(*this);
        const auto [major, info] = dec.read_initial_byte();
        if (major != major_type::Tag)
            return status_code::no_match_for_tag_on_buffer;

        std::uint64_t tag{};
        const auto    status = dec.decode_tag_argument(info, tag);
        if (status != status_code::success)
            return status;

        return dec.decode_after_tag(out.value, tag, info);
    }

    status_code decode(nested_envelope &out) {
        auto      &dec   = static_cast<Self &>(*this);
        const auto start = dec.byte_offset();
        as_tag_any tag;
        if (out.tuple_header) {
            auto       fields = std::tie(tag);
            const auto status = dec.decode(fields);
            if (status != status_code::success)
                return status;
        } else {
            const auto result = dec(tag);
            if (!result)
                return result.error();
        }

        // This fixture accepts the two-byte encoding of tag 28.
        if (tag.tag != 28 || dec.byte_offset() - start != 2)
            return status_code::no_match_for_tag;
        return dec.decode_after_tag(out.pointer, tag.tag, std::byte{24});
    }

    status_code decode(ordinary_shareable &out) {
        ++calls;
        std::shared_ptr<std::uint64_t> pointer;
        const auto                     status = static_cast<Self &>(*this).decode(pointer);
        if (status != status_code::success)
            return status;
        if (!pointer)
            return status_code::error;

        out.value = *pointer;
        return status_code::success;
    }

  private:
    friend Self;
    read_shared_value() = default;
};

template <std::size_t Tag> using tagged_uint = std::tuple<static_tag<Tag>, std::uint64_t>;

template <std::size_t PointerTag, std::size_t... Tags> consteval bool disjoint_pointer_tag(std::index_sequence<Tags...>) {
    using choice = std::variant<tagged_uint<Tags>..., std::unique_ptr<tagged_uint<PointerTag>>>;
    return smart_ptr::detail::pointer_variant_is_unambiguous<choice>();
}

// Check 32 alternatives at the default constexpr depth, including a collision in the final pair.
static_assert(disjoint_pointer_tag<31>(std::make_index_sequence<31>{}));
static_assert(!disjoint_pointer_tag<30>(std::make_index_sequence<31>{}));

// A nested pointer competes for both its pointee's tag and exact null, but simple is a fallback.
using nested_pointer = std::variant<bool, std::unique_ptr<tagged_record>>;
static_assert(smart_ptr::detail::pointer_variant_is_unambiguous<std::variant<nested_pointer, simple>>());
static_assert(!smart_ptr::detail::pointer_variant_is_unambiguous<std::variant<nested_pointer, as_tag_any>>());
static_assert(!smart_ptr::detail::pointer_variant_is_unambiguous<std::variant<nested_pointer, std::tuple<std::nullptr_t>>>());

// Each variant checks its own alternatives. An inner collision is local to that choice.
using nested_tag_collision = std::variant<std::unique_ptr<tagged_record>, tagged_uint<42>>;
static_assert(!smart_ptr::detail::pointer_variant_is_unambiguous<nested_tag_collision>());
static_assert(smart_ptr::detail::pointer_variant_is_unambiguous<std::variant<nested_tag_collision, bool>>());

template <typename Pointer, std::size_t Tag> consteval bool check_shared_tag_in_both_orders(bool disjoint) {
    using group = std::tuple<tagged_uint<Tag>>;
    return smart_ptr::detail::pointer_variant_is_unambiguous<std::variant<Pointer, group>>() == disjoint &&
           smart_ptr::detail::pointer_variant_is_unambiguous<std::variant<group, Pointer>>() == disjoint;
}

// One-member groups preserve the shared pointer's tags 28 and 29 as well as the competing payload's tag.
using shared_uint = std::shared_ptr<std::uint64_t>;
static_assert(check_shared_tag_in_both_orders<shared_uint, 28>(false));
static_assert(check_shared_tag_in_both_orders<shared_uint, 29>(false));
static_assert(check_shared_tag_in_both_orders<shared_uint, 30>(true));
static_assert(check_shared_tag_in_both_orders<std::tuple<shared_uint>, 28>(false));
static_assert(check_shared_tag_in_both_orders<std::tuple<shared_uint>, 29>(false));
static_assert(check_shared_tag_in_both_orders<std::tuple<shared_uint>, 30>(true));

struct extension_shareable {
    explicit extension_shareable(std::uint64_t initial_value = 0U) : value(initial_value) {}

    std::uint64_t value{};
};

template <typename Self> struct extension_shareable_codec : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    void encode(const extension_shareable &value) {
        auto &enc = static_cast<Self &>(*this);
        enc.encode(static_tag<28>{});
        enc.encode(value.value);
    }

    [[nodiscard]] status_code decode(extension_shareable &value, major_type major, std::byte additional_info) {
        auto &dec = static_cast<Self &>(*this);
        return cbor::tags::detail::decode_tagged_payload(dec, 28U, major, additional_info, [&] { return dec.decode(value.value); });
    }

  private:
    friend Self;
    extension_shareable_codec() = default;
};

struct custom_record {
    std::uint64_t value{};
};

template <typename Self> struct custom_record_codec : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

    void encode(const custom_record &value) {
        auto &enc = static_cast<Self &>(*this);
        enc.encode(static_tag<100>{});
        enc.encode(value.value);
    }

    [[nodiscard]] status_code decode(custom_record &value, major_type major, std::byte additional_info) {
        if (major != major_type::Tag) {
            return status_code::no_match_for_tag_on_buffer;
        }

        auto         &dec = static_cast<Self &>(*this);
        std::uint64_t tag{};
        const auto    status = cbor::tags::detail::decode_tag_argument(dec, additional_info, tag);
        if (status != status_code::success) {
            return status;
        }
        if (tag != 100U) {
            return status_code::no_match_for_tag;
        }
        return dec.decode(value.value);
    }

  private:
    friend Self;
    custom_record_codec() = default;
};

using smart_ptr_only_decoder = decltype(make_decoder<codec::unique_ptr>(std::declval<std::vector<std::byte> &>()));
using composed_custom_record_decoder =
    decltype(make_decoder<codec::unique_ptr, custom_record_codec>(std::declval<std::vector<std::byte> &>()));

static_assert(!cbor::tags::smart_ptr::detail::extension_decodes_with_major_v<custom_record, smart_ptr_only_decoder>);
static_assert(cbor::tags::smart_ptr::detail::extension_decodes_with_major_v<custom_record, composed_custom_record_decoder>);

struct node {
    std::uint64_t         value{};
    std::shared_ptr<node> next;
};

template <typename T> class shared_handle {
  public:
    using element_type = T;

    shared_handle() = default;
    explicit shared_handle(std::shared_ptr<T> pointer) : pointer_(std::move(pointer)) {}

    [[nodiscard]] T *get() const noexcept { return pointer_.get(); }
    [[nodiscard]] T &operator*() const noexcept { return *pointer_; }
    explicit         operator bool() const noexcept { return static_cast<bool>(pointer_); }

    void reset() noexcept { pointer_.reset(); }
    void reset(T *raw) { pointer_.reset(raw); }

  private:
    std::shared_ptr<T> pointer_;
};

template <typename T> class unique_handle {
  public:
    using element_type = T;

    unique_handle()                                     = default;
    unique_handle(unique_handle &&) noexcept            = default;
    unique_handle &operator=(unique_handle &&) noexcept = default;
    unique_handle(const unique_handle &)                = delete;
    unique_handle &operator=(const unique_handle &)     = delete;

    [[nodiscard]] T *get() const noexcept { return pointer_.get(); }
    [[nodiscard]] T &operator*() const noexcept { return *pointer_; }
    explicit         operator bool() const noexcept { return static_cast<bool>(pointer_); }

    void reset() noexcept { pointer_.reset(); }
    void reset(T *raw) { pointer_.reset(raw); }

  private:
    std::unique_ptr<T> pointer_;
};

template <typename T> class indexable_shared_handle : public shared_handle<T> {
  public:
    using shared_handle<T>::shared_handle;

    [[nodiscard]] T &operator[](std::size_t) const noexcept { return **this; }
};

struct counting_deleter {
    std::size_t *calls{};

    void operator()(std::uint64_t *value) const noexcept {
        ++*calls;
        delete value;
    }
};

namespace adl_probe {

struct value {};

void match_standard_array_smart_pointer(const std::shared_ptr<value> *);

} // namespace adl_probe

static_assert(IsSharedPointer<shared_handle<std::uint64_t>>);
static_assert(IsSharedPointer<indexable_shared_handle<std::uint64_t>>);
static_assert(IsSharedPointer<std::shared_ptr<std::uint64_t>>);
static_assert(!IsSharedPointer<std::shared_ptr<std::uint64_t[]>>);
static_assert(!IsSharedPointer<std::shared_ptr<std::uint64_t[4]>>);
static_assert(!IsSharedPointer<const std::shared_ptr<std::uint64_t[]> &>);
static_assert(IsSharedPointer<std::shared_ptr<adl_probe::value>>);
static_assert(IsUniquePointer<std::unique_ptr<std::uint64_t>>);
static_assert(IsUniquePointer<unique_handle<std::uint64_t>>);
static_assert(IsUniquePointer<std::unique_ptr<std::uint64_t, counting_deleter>>);
static_assert(!IsUniquePointer<std::unique_ptr<std::uint64_t[]>>);
static_assert(!IsUniquePointer<std::unique_ptr<std::uint64_t[], counting_deleter>>);
static_assert(!IsUniquePointer<const std::unique_ptr<std::uint64_t[]> &>);
static_assert(IsSmartPointer<shared_handle<std::uint64_t>>);
static_assert(IsSmartPointer<unique_handle<std::uint64_t>>);

namespace rtti_polymorphism {

inline constexpr std::uint64_t dog_tag = 60010U;
inline constexpr std::uint64_t cat_tag = 60011U;

struct animal {
    virtual ~animal() = default;
};

struct dog final : animal {
    std::uint64_t age{};
    std::string   name;
};

struct cat final : animal {
    std::string   name;
    std::uint64_t lives{};
};

struct unknown final : animal {};

template <typename Encoder> typename Encoder::expected_type encode(Encoder &enc, const std::shared_ptr<animal> &value) {
    if (!value) {
        return enc(nullptr);
    }
    if (const auto *dog_value = dynamic_cast<const dog *>(value.get())) {
        return enc(static_tag<dog_tag>{}, wrap_as_array{dog_value->age, dog_value->name});
    }
    if (const auto *cat_value = dynamic_cast<const cat *>(value.get())) {
        return enc(static_tag<cat_tag>{}, wrap_as_array{cat_value->name, cat_value->lives});
    }
    return typename Encoder::expected_type{cbor::tags::unexpected<status_code>{status_code::error}};
}

template <typename Decoder> typename Decoder::expected_type decode(Decoder &dec, std::shared_ptr<animal> &&value) {
    value.reset();

    std::optional<as_tag_any> tag;
    auto                      result = dec(tag);
    if (!result || !tag) {
        return result;
    }

    switch (tag->tag) {
    case dog_tag: {
        auto dog_value = std::make_shared<dog>();
        value          = dog_value;
        return dec(wrap_as_array{dog_value->age, dog_value->name});
    }
    case cat_tag: {
        auto cat_value = std::make_shared<cat>();
        value          = cat_value;
        return dec(wrap_as_array{cat_value->name, cat_value->lives});
    }
    default: return typename Decoder::expected_type{cbor::tags::unexpected<status_code>{status_code::no_match_for_tag}};
    }
}

} // namespace rtti_polymorphism

namespace no_rtti_polymorphism {

inline constexpr std::uint64_t dog_tag = 60020U;
inline constexpr std::uint64_t cat_tag = 60021U;

enum class animal_kind : std::uint8_t { dog, cat, unknown };

struct animal {
    virtual ~animal() = default;

    [[nodiscard]] virtual animal_kind kind() const noexcept = 0;
};

struct dog final : animal {
    std::uint64_t age{};
    std::string   name;

    [[nodiscard]] animal_kind kind() const noexcept final { return animal_kind::dog; }
};

struct cat final : animal {
    std::string   name;
    std::uint64_t lives{};

    [[nodiscard]] animal_kind kind() const noexcept final { return animal_kind::cat; }
};

struct unknown final : animal {
    [[nodiscard]] animal_kind kind() const noexcept final { return animal_kind::unknown; }
};

template <typename Encoder> typename Encoder::expected_type encode(Encoder &enc, const std::shared_ptr<animal> &value) {
    if (!value) {
        return enc(nullptr);
    }

    switch (value->kind()) {
    case animal_kind::dog: {
        const auto &dog_value = static_cast<const dog &>(*value);
        return enc(static_tag<dog_tag>{}, wrap_as_array{dog_value.age, dog_value.name});
    }
    case animal_kind::cat: {
        const auto &cat_value = static_cast<const cat &>(*value);
        return enc(static_tag<cat_tag>{}, wrap_as_array{cat_value.name, cat_value.lives});
    }
    case animal_kind::unknown: return typename Encoder::expected_type{cbor::tags::unexpected<status_code>{status_code::error}};
    }
    return typename Encoder::expected_type{cbor::tags::unexpected<status_code>{status_code::error}};
}

template <typename Decoder> typename Decoder::expected_type decode(Decoder &dec, std::shared_ptr<animal> &&value) {
    value.reset();

    std::optional<as_tag_any> tag;
    auto                      result = dec(tag);
    if (!result || !tag) {
        return result;
    }

    switch (tag->tag) {
    case dog_tag: {
        auto dog_value = std::make_shared<dog>();
        value          = dog_value;
        return dec(wrap_as_array{dog_value->age, dog_value->name});
    }
    case cat_tag: {
        auto cat_value = std::make_shared<cat>();
        value          = cat_value;
        return dec(wrap_as_array{cat_value->name, cat_value->lives});
    }
    default: return typename Decoder::expected_type{cbor::tags::unexpected<status_code>{status_code::no_match_for_tag}};
    }
}

} // namespace no_rtti_polymorphism

namespace virtual_encoder_polymorphism {

using buffer_type  = std::vector<std::byte>;
using encoder_type = decltype(make_encoder(std::declval<buffer_type &>()));
using result_type  = typename encoder_type::expected_type;

inline constexpr std::uint64_t dog_tag = 60030U;
inline constexpr std::uint64_t cat_tag = 60031U;

struct cbor_encodable {
    virtual ~cbor_encodable() = default;

    virtual result_type encode(encoder_type &) const = 0;
};

struct animal : cbor_encodable {
    ~animal() override = default;
};

struct dog final : animal {
    std::uint64_t age{};
    std::string   name;

    result_type encode(encoder_type &enc) const final { return enc(static_tag<dog_tag>{}, wrap_as_array{age, name}); }
};

struct cat final : animal {
    std::string   name;
    std::uint64_t lives{};

    result_type encode(encoder_type &enc) const final { return enc(static_tag<cat_tag>{}, wrap_as_array{name, lives}); }
};

inline result_type encode(encoder_type &enc, const std::shared_ptr<animal> &value) { return value ? enc(*value) : enc(nullptr); }

template <typename Decoder> typename Decoder::expected_type decode(Decoder &dec, std::shared_ptr<animal> &&value) {
    value.reset();

    std::optional<as_tag_any> tag;
    auto                      result = dec(tag);
    if (!result || !tag) {
        return result;
    }

    switch (tag->tag) {
    case dog_tag: {
        auto dog_value = std::make_shared<dog>();
        value          = dog_value;
        return dec(wrap_as_array{dog_value->age, dog_value->name});
    }
    case cat_tag: {
        auto cat_value = std::make_shared<cat>();
        value          = cat_value;
        return dec(wrap_as_array{cat_value->name, cat_value->lives});
    }
    default: return typename Decoder::expected_type{cbor::tags::unexpected<status_code>{status_code::no_match_for_tag}};
    }
}

} // namespace virtual_encoder_polymorphism

template <typename T> std::vector<std::byte> encode_unique(const std::unique_ptr<T> &value) {
    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::unique_ptr>(bytes);
    REQUIRE(enc(value));
    return bytes;
}

} // namespace smart_ptr_test

template <> struct cbor::tags::cddl::wire_type<smart_ptr_test::custom_nullable_member> {
    using type = std::array<std::optional<int>, 1>;
};

TEST_CASE("application shared pointer overload selects derived types with RTTI") {
    using namespace smart_ptr_test::rtti_polymorphism;

    {
        auto dog_value               = std::make_shared<dog>();
        dog_value->age               = 7U;
        dog_value->name              = "Rex";
        std::shared_ptr<animal> sent = dog_value;

        std::vector<std::byte> bytes;
        auto                   enc = make_encoder(bytes);
        REQUIRE(enc(sent));

        std::shared_ptr<animal> decoded;
        auto                    dec = make_decoder(bytes);
        REQUIRE(dec(decoded));

        const auto decoded_dog = std::dynamic_pointer_cast<dog>(decoded);
        REQUIRE(decoded_dog);
        CHECK_EQ(decoded_dog->age, 7U);
        CHECK_EQ(decoded_dog->name, "Rex");
    }

    {
        auto cat_value               = std::make_shared<cat>();
        cat_value->name              = "Mog";
        cat_value->lives             = 9U;
        std::shared_ptr<animal> sent = cat_value;

        std::vector<std::byte> bytes;
        auto                   enc = make_encoder(bytes);
        REQUIRE(enc(sent));

        std::shared_ptr<animal> decoded;
        auto                    dec = make_decoder(bytes);
        REQUIRE(dec(decoded));

        const auto decoded_cat = std::dynamic_pointer_cast<cat>(decoded);
        REQUIRE(decoded_cat);
        CHECK_EQ(decoded_cat->name, "Mog");
        CHECK_EQ(decoded_cat->lives, 9U);
    }

    {
        const std::shared_ptr<animal> sent;
        std::vector<std::byte>        bytes;
        auto                          enc = make_encoder(bytes);
        REQUIRE(enc(sent));
        CHECK_EQ(to_hex(bytes), "f6");

        auto decoded = std::shared_ptr<animal>{std::make_shared<dog>()};
        auto dec     = make_decoder(bytes);
        REQUIRE(dec(decoded));
        CHECK_FALSE(decoded);
    }
}

TEST_CASE("application shared pointer overload selects derived types without RTTI") {
    using namespace smart_ptr_test::no_rtti_polymorphism;

    {
        auto dog_value               = std::make_shared<dog>();
        dog_value->age               = 8U;
        dog_value->name              = "Pip";
        std::shared_ptr<animal> sent = dog_value;

        std::vector<std::byte> bytes;
        auto                   enc = make_encoder(bytes);
        REQUIRE(enc(sent));

        std::shared_ptr<animal> decoded;
        auto                    dec = make_decoder(bytes);
        REQUIRE(dec(decoded));
        REQUIRE(decoded);
        REQUIRE_EQ(decoded->kind(), animal_kind::dog);

        const auto decoded_dog = std::static_pointer_cast<dog>(decoded);
        CHECK_EQ(decoded_dog->age, 8U);
        CHECK_EQ(decoded_dog->name, "Pip");
    }

    {
        auto cat_value               = std::make_shared<cat>();
        cat_value->name              = "Nox";
        cat_value->lives             = 6U;
        std::shared_ptr<animal> sent = cat_value;

        std::vector<std::byte> bytes;
        auto                   enc = make_encoder(bytes);
        REQUIRE(enc(sent));

        std::shared_ptr<animal> decoded;
        auto                    dec = make_decoder(bytes);
        REQUIRE(dec(decoded));
        REQUIRE(decoded);
        REQUIRE_EQ(decoded->kind(), animal_kind::cat);

        const auto decoded_cat = std::static_pointer_cast<cat>(decoded);
        CHECK_EQ(decoded_cat->name, "Nox");
        CHECK_EQ(decoded_cat->lives, 6U);
    }

    {
        const std::shared_ptr<animal> sent;
        std::vector<std::byte>        bytes;
        auto                          enc = make_encoder(bytes);
        REQUIRE(enc(sent));

        auto decoded = std::shared_ptr<animal>{std::make_shared<cat>()};
        auto dec     = make_decoder(bytes);
        REQUIRE(dec(decoded));
        CHECK_FALSE(decoded);
    }
}

TEST_CASE("fixed virtual encoder interface roundtrips derived pointers") {
    using namespace smart_ptr_test::virtual_encoder_polymorphism;

    {
        auto dog_value               = std::make_shared<dog>();
        dog_value->age               = 4U;
        dog_value->name              = "Fido";
        std::shared_ptr<animal> sent = dog_value;

        buffer_type  bytes;
        encoder_type enc{bytes};
        REQUIRE(enc(sent));

        std::shared_ptr<animal> received;
        auto                    dec = make_decoder(bytes);
        REQUIRE(dec(received));
        REQUIRE(received);

        const auto received_dog = std::static_pointer_cast<dog>(received);
        CHECK_EQ(received_dog->age, 4U);
        CHECK_EQ(received_dog->name, "Fido");
    }

    {
        auto cat_value               = std::make_shared<cat>();
        cat_value->name              = "Luna";
        cat_value->lives             = 8U;
        std::shared_ptr<animal> sent = cat_value;

        buffer_type  bytes;
        encoder_type enc{bytes};
        REQUIRE(enc(sent));

        std::shared_ptr<animal> received;
        auto                    dec = make_decoder(bytes);
        REQUIRE(dec(received));
        REQUIRE(received);

        const auto received_cat = std::static_pointer_cast<cat>(received);
        CHECK_EQ(received_cat->name, "Luna");
        CHECK_EQ(received_cat->lives, 8U);
    }

    {
        const std::shared_ptr<animal> sent;
        buffer_type                   bytes;
        encoder_type                  enc{bytes};
        REQUIRE(enc(sent));

        auto received = std::shared_ptr<animal>{std::make_shared<dog>()};
        auto dec      = make_decoder(bytes);
        REQUIRE(dec(received));
        CHECK_FALSE(received);
    }
}

TEST_CASE("application shared pointer overload rejects unknown subtypes and tags") {
    using namespace smart_ptr_test::rtti_polymorphism;

    {
        const std::shared_ptr<animal> sent = std::make_shared<unknown>();
        std::vector<std::byte>        bytes;
        auto                          enc    = make_encoder(bytes);
        const auto                    result = enc(sent);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::error);
        CHECK(bytes.empty());
    }

    {
        std::vector<std::byte> bytes;
        auto                   enc = make_encoder(bytes);
        REQUIRE(enc(static_tag<60012>{}, wrap_as_array{1U}));

        auto       decoded = std::shared_ptr<animal>{std::make_shared<dog>()};
        auto       dec     = make_decoder(bytes);
        const auto result  = dec(decoded);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::no_match_for_tag);
        CHECK_FALSE(decoded);
    }
}

TEST_CASE("application shared pointer decode keeps terminal partial derived state") {
    using namespace smart_ptr_test::rtti_polymorphism;

    auto dog_value                     = std::make_shared<dog>();
    dog_value->age                     = 7U;
    dog_value->name                    = "Rex";
    const std::shared_ptr<animal> sent = dog_value;

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder(bytes);
    REQUIRE(enc(sent));
    REQUIRE(bytes.size() > 1U);
    bytes.pop_back();

    std::shared_ptr<animal> decoded;
    auto                    dec    = make_decoder(bytes);
    const auto              result = dec(decoded);
    REQUIRE_FALSE(result);
    CHECK_EQ(result.error(), status_code::incomplete);

    const auto decoded_dog = std::dynamic_pointer_cast<dog>(decoded);
    REQUIRE(decoded_dog);
    CHECK_EQ(decoded_dog->age, 7U);
}

TEST_CASE("application shared pointer overloads encode aliases as independent values") {
    using namespace smart_ptr_test::rtti_polymorphism;

    auto dog_value                     = std::make_shared<dog>();
    dog_value->age                     = 5U;
    dog_value->name                    = "Ada";
    const std::shared_ptr<animal> sent = dog_value;

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder(bytes);
    REQUIRE(enc(sent, sent));

    std::shared_ptr<animal> first;
    std::shared_ptr<animal> second;
    auto                    dec = make_decoder(bytes);
    REQUIRE(dec(first, second));
    REQUIRE(first);
    REQUIRE(second);
    CHECK(first != second);
    const auto first_dog  = std::dynamic_pointer_cast<dog>(first);
    const auto second_dog = std::dynamic_pointer_cast<dog>(second);
    REQUIRE(first_dog);
    REQUIRE(second_dog);
    CHECK_EQ(first_dog->name, "Ada");
    CHECK_EQ(second_dog->name, "Ada");
}

TEST_CASE("unique_ptr codec uses native null or the pointee value") {
    const std::unique_ptr<std::uint64_t> empty;
    CHECK_EQ(to_hex(smart_ptr_test::encode_unique(empty)), "f6");

    const auto value = std::make_unique<std::uint64_t>(42U);
    const auto bytes = smart_ptr_test::encode_unique(value);
    CHECK_EQ(to_hex(bytes), "182a");

    std::unique_ptr<std::uint64_t> decoded;
    auto                           dec = make_decoder<codec::unique_ptr>(bytes);
    REQUIRE(dec(decoded));
    REQUIRE(decoded);
    CHECK_EQ(*decoded, 42U);
}

TEST_CASE("unique_ptr wire interoperates with optional values") {
    const auto value = std::make_unique<std::uint64_t>(7U);
    const auto bytes = smart_ptr_test::encode_unique(value);

    std::optional<std::uint64_t> optional;
    auto                         optional_dec = make_decoder(bytes);
    REQUIRE(optional_dec(optional));
    REQUIRE_EQ(optional, 7U);

    std::vector<std::byte> optional_bytes;
    auto                   optional_enc = make_encoder(optional_bytes);
    REQUIRE(optional_enc(std::optional<std::uint64_t>{9U}));

    std::unique_ptr<std::uint64_t> pointer;
    auto                           pointer_dec = make_decoder<codec::unique_ptr>(optional_bytes);
    REQUIRE(pointer_dec(pointer));
    REQUIRE(pointer);
    CHECK_EQ(*pointer, 9U);
}

TEST_CASE("unique pointers distinguish tagged and array-wrapped null members from empty pointers") {
    struct tagged {
        static_tag<42>     cbor_tag;
        std::optional<int> item;
    };
    struct pair {
        std::optional<int> item;
        int                count{};
    };
    const auto first  = std::make_unique<tagged>();
    const auto second = std::make_unique<pair>(pair{.item = std::nullopt, .count = 7});

    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::unique_ptr>(bytes)(first, second));

    std::unique_ptr<tagged> received_first;
    std::unique_ptr<pair>   received_second;
    REQUIRE(make_decoder<codec::unique_ptr>(bytes)(received_first, received_second));
    REQUIRE(received_first);
    CHECK_FALSE(received_first->item);
    REQUIRE(received_second);
    CHECK_FALSE(received_second->item);
    CHECK(received_second->count == 7);
}

TEST_CASE("a const unique pointer can select a mutable pointee encoder") {
    const auto             sent = std::make_unique<smart_ptr_test::mutable_nullable_member>();
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::unique_ptr, smart_ptr_test::wrap_nullable>(bytes)(sent));

    std::array<std::optional<int>, 1> received{42};
    REQUIRE(make_decoder(bytes)(received));
    CHECK_FALSE(received.front());
}

TEST_CASE("a plain mixin can distinguish a null member from a null pointer") {
    const auto             sent = std::make_unique<smart_ptr_test::mutable_nullable_member>();
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::unique_ptr, smart_ptr_test::plain_wrap_nullable>(bytes)(sent));

    std::array<std::optional<int>, 1> array{42};
    REQUIRE(make_decoder(bytes)(array));
    CHECK_FALSE(array.front());

    std::unique_ptr<smart_ptr_test::mutable_nullable_member> received;
    REQUIRE(make_decoder<codec::unique_ptr, smart_ptr_test::plain_wrap_nullable>(bytes)(received));
    REQUIRE(received);
    CHECK_FALSE(received->item);
}

TEST_CASE("unique pointer null checks respect a customized aggregate wire type") {
    using record     = smart_ptr_test::custom_nullable_member;
    const auto sent  = std::make_unique<record>();
    const auto bytes = smart_ptr_test::encode_unique(sent);

    std::unique_ptr<record> received;
    REQUIRE(make_decoder<codec::unique_ptr>(bytes)(received));
    REQUIRE(received);
    CHECK_FALSE(received->item);

    std::string schema;
    std::string expected_schema;
    cddl::schema_to<std::unique_ptr<record>>(schema);
    cddl::schema_to<std::unique_ptr<std::array<std::optional<int>, 1>>>(expected_schema);
    CHECK(schema == expected_schema);
}

#if CBOR_TAGS_HAS_NAMED_REFLECTION
TEST_CASE("optional named fields distinguish omitted labels from empty pointers inside tuples") {
    using record = smart_ptr_test::optional_pointer_record;

    record sent;
    sent.item.emplace();

    std::vector<std::byte> bytes;
    auto                   encoder = make_encoder<codec::unique_ptr>(bytes);
    REQUIRE(encoder(as_named_map{sent}));
    sent.item.reset();
    REQUIRE(encoder(as_named_map{sent}));

    record received;
    auto   decoder = make_decoder<codec::unique_ptr>(bytes);
    REQUIRE(decoder(as_named_map{received}));
    REQUIRE(received.item);
    CHECK_FALSE(std::get<0>(*received.item));
    REQUIRE(decoder(as_named_map{received}));
    CHECK_FALSE(received.item);
}
#endif

TEST_CASE("unique_ptr codec delegates aggregate pointees to composed codecs") {
    const auto value = std::make_unique<smart_ptr_test::custom_record>(smart_ptr_test::custom_record{42U});

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::unique_ptr, smart_ptr_test::custom_record_codec>(bytes);
    REQUIRE(enc(value));
    CHECK_EQ(to_hex(bytes), "d864182a");

    std::unique_ptr<smart_ptr_test::custom_record> decoded;
    auto                                           dec = make_decoder<codec::unique_ptr, smart_ptr_test::custom_record_codec>(bytes);
    REQUIRE(dec(decoded));
    REQUIRE(decoded);
    CHECK_EQ(decoded->value, 42U);
}

TEST_CASE("unique pointer variant matches an array-wrapped aggregate pointee") {
    using choice = std::variant<std::unique_ptr<smart_ptr_test::partial_record>, std::string>;
    choice sent  = std::make_unique<smart_ptr_test::partial_record>(smart_ptr_test::partial_record{.first = 7U, .second = "Ada"});

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::unique_ptr>(bytes);
    REQUIRE(enc(sent));
    CHECK_EQ(to_hex(bytes), "820763416461");

    choice decoded;
    auto   dec = make_decoder<codec::unique_ptr>(bytes);
    REQUIRE(dec(decoded));
    REQUIRE_EQ(decoded.index(), 0U);
    const auto &pointer = std::get<0>(decoded);
    REQUIRE(pointer);
    CHECK_EQ(pointer->first, 7U);
    CHECK_EQ(pointer->second, "Ada");
}

TEST_CASE("unique pointer variants dispatch a tagged child through one-member groups") {
    struct wrapper {
        smart_ptr_test::tagged_record child;
    };
    using choice      = std::variant<int, std::unique_ptr<wrapper>>;
    const choice sent = std::make_unique<wrapper>(wrapper{{.cbor_tag = {}, .value = 73}});

    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::unique_ptr>(bytes)(sent, 19));

    choice received{0};
    auto   decoder = make_decoder<codec::unique_ptr>(bytes);
    REQUIRE(decoder(received));
    REQUIRE(received.index() == 1U);
    const auto &pointer = std::get<1>(received);
    REQUIRE(pointer);
    CHECK(pointer->child.value == 73);

    int following{};
    REQUIRE(decoder(following));
    CHECK(following == 19);
    CHECK(decoder.tell() == bytes.end());
}

TEST_CASE("unique pointer variants select the matching tag inside nested tuples") {
    using child  = std::tuple<std::tuple<smart_ptr_test::tagged_record>>;
    using choice = std::variant<std::unique_ptr<child>, smart_ptr_test::ordinary_shareable>;

    auto sent                             = std::make_unique<child>();
    std::get<0>(std::get<0>(*sent)).value = 84;
    const smart_ptr_test::ordinary_shareable other{.cbor_tag = {}, .value = 9};
    std::vector<std::byte>                   bytes;
    REQUIRE(make_encoder<codec::unique_ptr>(bytes)(other, sent));

    choice first;
    choice second;
    REQUIRE(make_decoder<codec::unique_ptr>(bytes)(first, second));
    REQUIRE(first.index() == 1U);
    CHECK(std::get<1>(first).value == other.value);
    REQUIRE(second.index() == 0U);
    const auto &pointer = std::get<0>(second);
    REQUIRE(pointer);
    CHECK(std::get<0>(std::get<0>(*pointer)).value == 84);
}

TEST_CASE("unique pointer codec supports nested variants") {
    using nested = std::variant<std::unique_ptr<std::uint64_t>, std::string>;
    using choice = std::variant<nested, bool>;

    choice sent{std::in_place_index<0>, nested{std::in_place_index<0>, std::make_unique<std::uint64_t>(7U)}};

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::unique_ptr>(bytes);
    REQUIRE(enc(sent));
    REQUIRE_EQ(to_hex(bytes), "07");

    choice decoded;
    auto   dec = make_decoder<codec::unique_ptr>(bytes);
    REQUIRE(dec(decoded));
    REQUIRE_EQ(decoded.index(), 0U);
    const auto &decoded_nested = std::get<0>(decoded);
    REQUIRE_EQ(decoded_nested.index(), 0U);
    const auto &pointer = std::get<0>(decoded_nested);
    REQUIRE(pointer);
    CHECK_EQ(*pointer, 7U);
}

TEST_CASE("disjoint nested unique pointer alternatives preserve bool and null") {
    using nested = std::variant<std::unique_ptr<std::uint64_t>, std::string>;
    using choice = std::variant<bool, nested>;

    const choice           flag{true};
    const choice           empty{std::in_place_index<1>};
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::unique_ptr>(bytes)(flag, empty));

    choice decoded_flag{std::in_place_index<1>};
    choice decoded_empty{false};
    REQUIRE(make_decoder<codec::unique_ptr>(bytes)(decoded_flag, decoded_empty));
    REQUIRE(std::holds_alternative<bool>(decoded_flag));
    CHECK(std::get<bool>(decoded_flag));
    REQUIRE(std::holds_alternative<nested>(decoded_empty));
    const auto &inner = std::get<nested>(decoded_empty);
    REQUIRE_EQ(inner.index(), 0U);
    CHECK_FALSE(std::get<0>(inner));

    std::string schema;
    cddl::schema_to<choice>(schema);
    CHECK_EQ(schema, "root = bool / uint / null / tstr");
}

TEST_CASE("unique pointer variant prefers exact simple values over simple catch-all") {
    using choice = std::variant<simple, std::unique_ptr<bool>>;
    choice sent  = std::make_unique<bool>(true);

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::unique_ptr>(bytes);
    REQUIRE(enc(sent));
    CHECK_EQ(to_hex(bytes), "f5");

    choice decoded;
    auto   dec = make_decoder<codec::unique_ptr>(bytes);
    REQUIRE(dec(decoded));
    REQUIRE_EQ(decoded.index(), 1U);
    const auto &pointer = std::get<1>(decoded);
    REQUIRE(pointer);
    CHECK(*pointer);

    const auto null_bytes = to_bytes("f6");
    choice     decoded_null;
    auto       null_dec = make_decoder<codec::unique_ptr>(null_bytes);
    REQUIRE(null_dec(decoded_null));
    REQUIRE_EQ(decoded_null.index(), 1U);
    CHECK_FALSE(std::get<1>(decoded_null));
}

TEST_CASE("unique pointer null takes priority over a wrapped simple catch-all") {
    using choice = std::variant<std::tuple<simple>, std::unique_ptr<bool>>;
    const choice empty{std::unique_ptr<bool>{}};
    const choice other{std::tuple{simple{7}}};

    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::unique_ptr>(bytes)(empty, other));

    choice first;
    choice second;
    REQUIRE(make_decoder<codec::unique_ptr>(bytes)(first, second));
    REQUIRE(first.index() == 1U);
    CHECK_FALSE(std::get<1>(first));
    REQUIRE(second.index() == 0U);
    CHECK(std::get<0>(std::get<0>(second)) == simple{7});
}

TEST_CASE("unique_ptr decode keeps terminal partial pointee state") {
    const auto value = std::make_unique<smart_ptr_test::partial_record>(smart_ptr_test::partial_record{.first = 7U, .second = "Ada"});
    auto       bytes = smart_ptr_test::encode_unique(value);
    REQUIRE(bytes.size() > 1U);
    bytes.pop_back();

    std::unique_ptr<smart_ptr_test::partial_record> decoded;
    auto                                            dec    = make_decoder<codec::unique_ptr>(bytes);
    const auto                                      result = dec(decoded);

    REQUIRE_FALSE(result);
    CHECK_EQ(result.error(), status_code::incomplete);
    REQUIRE(decoded);
    CHECK_EQ(decoded->first, 7U);
}

TEST_CASE("unique pointer concept accepts a stateful custom deleter") {
    const auto bytes = to_bytes("182a");

    std::size_t delete_calls{};
    {
        std::unique_ptr<std::uint64_t, smart_ptr_test::counting_deleter> decoded{new std::uint64_t{1U},
                                                                                 smart_ptr_test::counting_deleter{&delete_calls}};
        auto                                                             dec = make_decoder<codec::unique_ptr>(bytes);
        REQUIRE(dec(decoded));
        REQUIRE(decoded);
        CHECK_EQ(*decoded, 42U);
        CHECK_EQ(delete_calls, 1U);
    }
    CHECK_EQ(delete_calls, 2U);
}

TEST_CASE("unique pointer concept accepts a user-defined pointer type") {
    smart_ptr_test::unique_handle<std::uint64_t> sent;
    sent.reset(new std::uint64_t{42U});

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::unique_ptr>(bytes);
    REQUIRE(enc(sent));
    CHECK_EQ(to_hex(bytes), "182a");

    smart_ptr_test::unique_handle<std::uint64_t> decoded;
    auto                                         dec = make_decoder<codec::unique_ptr>(bytes);
    REQUIRE(dec(decoded));
    REQUIRE(decoded);
    CHECK_EQ(*decoded, 42U);
}

TEST_CASE("smart pointer scope callbacks preserve shared state across translation units") {
    shared_ptr_encode_scope       encode_scope;
    shared_ptr_decode_scope       decode_scope;
    auto                          owner = std::make_shared<int>(42);
    const shared_ptr_encode_key   key{.target = owner.get(), .pointer_type = owner.get()};
    const shared_ptr_decode_entry entry{.pointer = owner, .pointer_type = key.pointer_type, .state = shared_ptr_entry_state::encoding};

    const smart_ptr::detail::encode_scope_ref local_encode{encode_scope};
    const auto                                remote_encode = smart_ptr_scope_ref_test::make_encode_ref(encode_scope);
    const smart_ptr::detail::decode_scope_ref local_decode{decode_scope};
    const auto                                remote_decode = smart_ptr_scope_ref_test::make_decode_ref(decode_scope);

    // Observe mutations through a wrapper instantiated in the other TU.
    for (bool remote_first : {false, true}) {
        const auto &encode       = remote_first ? remote_encode : local_encode;
        const auto &other_encode = remote_first ? local_encode : remote_encode;
        const auto &decode       = remote_first ? remote_decode : local_decode;
        const auto &other_decode = remote_first ? local_decode : remote_decode;

        REQUIRE(encode.observe_untracked());
        const auto first = encode.observe(key);
        REQUIRE(first);
        CHECK_EQ(first->kind, shared_ptr_observation_kind::first);
        CHECK_EQ(first->index, 1U);
        CHECK_FALSE(other_encode.observe(key));
        encode.mark_complete(first->index);
        const auto reference = other_encode.observe(key);
        REQUIRE(reference);
        CHECK_EQ(reference->kind, shared_ptr_observation_kind::reference);
        CHECK_EQ(reference->index, first->index);
        other_encode.reset();
        CHECK_EQ(encode_scope.size(), 0U);

        REQUIRE(decode.insert_untracked());
        const auto index = decode.insert(entry);
        REQUIRE(index);
        CHECK_EQ(*index, 1U);
        const auto pending = other_decode.resolve(*index);
        REQUIRE(pending);
        CHECK(pending->pointer == owner);
        CHECK(pending->pointer_type == key.pointer_type);
        CHECK_EQ(pending->state, shared_ptr_entry_state::encoding);

        // Resolving must neither complete the stored entry nor alter its ownership.
        const auto still_pending = decode.resolve(*index);
        REQUIRE(still_pending);
        CHECK_EQ(still_pending->state, shared_ptr_entry_state::encoding);
        CHECK(still_pending->pointer == owner);
        decode.mark_complete(*index);
        const auto complete = other_decode.resolve(*index);
        REQUIRE(complete);
        CHECK_EQ(complete->state, shared_ptr_entry_state::complete);
        other_decode.reset();
        CHECK_EQ(decode_scope.size(), 0U);
        CHECK_FALSE(decode.resolve(*index));
    }
}

TEST_CASE("shared pointer concept accepts a user-defined pointer type") {
    auto                                         owner = std::make_shared<std::uint64_t>(42U);
    smart_ptr_test::shared_handle<std::uint64_t> first{owner};
    const auto                                   second = first;

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(first, second));
    CHECK_EQ(to_hex(bytes), "d81c182ad81d00");

    smart_ptr_test::shared_handle<std::uint64_t> decoded_first;
    smart_ptr_test::shared_handle<std::uint64_t> decoded_second;
    auto                                         dec = make_decoder<codec::shared_ptr>(bytes);
    REQUIRE(dec(decoded_first, decoded_second));
    REQUIRE(decoded_first);
    REQUIRE(decoded_second);
    CHECK_EQ(*decoded_first, 42U);
    CHECK(decoded_first.get() == decoded_second.get());
}

TEST_CASE("shared pointer pointees may be one-field and tagged aggregates") {
    auto one_field = std::make_shared<smart_ptr_test::single_field_record>(smart_ptr_test::single_field_record{.value = 7U});
    auto tagged    = std::make_shared<smart_ptr_test::tagged_record>(smart_ptr_test::tagged_record{.cbor_tag = {}, .value = 9U});

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(one_field, tagged));
    CHECK_EQ(to_hex(bytes), "d81c07d81cd82a09");

    std::shared_ptr<smart_ptr_test::single_field_record> decoded_one_field;
    std::shared_ptr<smart_ptr_test::tagged_record>       decoded_tagged;
    auto                                                 dec = make_decoder<codec::shared_ptr>(bytes);
    REQUIRE(dec(decoded_one_field, decoded_tagged));
    REQUIRE(decoded_one_field);
    REQUIRE(decoded_tagged);
    CHECK_EQ(decoded_one_field->value, 7U);
    CHECK_EQ(decoded_tagged->value, 9U);
}

TEST_CASE("shared pointer identity includes the exact pointer type") {
    auto                                         owner = std::make_shared<std::uint64_t>(7U);
    smart_ptr_test::shared_handle<std::uint64_t> custom{owner};

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(owner, custom));
    CHECK_EQ(to_hex(bytes), "d81c07d81c07");
}

TEST_CASE("shared references require the same pointer type even with an identical pointee type") {
    const auto             source = std::make_shared<std::uint64_t>(7U);
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::shared_ptr>(bytes)(source, source));

    auto                           decoder = make_decoder<codec::shared_ptr>(bytes);
    std::shared_ptr<std::uint64_t> first;
    REQUIRE(decoder(first));
    REQUIRE(first);
    CHECK_EQ(*first, 7U);

    smart_ptr_test::shared_handle<std::uint64_t> other;
    const auto                                   result = decoder(other);
    REQUIRE_FALSE(result);
    CHECK_EQ(result.error(), status_code::error);
    CHECK_FALSE(other);
}

TEST_CASE("shared pointer copies and moves use the codec reference table") {
    auto pointer = std::make_shared<std::uint64_t>(9U);
    auto copied  = pointer;
    REQUIRE(pointer);

    auto moved = std::move(pointer);
    CHECK_FALSE(pointer);

    shared_ptr_encode_scope encode_scope;
    std::vector<std::byte>  bytes;
    auto                    enc = make_encoder<codec::shared_ptr>(bytes);
    enc.set_shared_ptr_scope(encode_scope);
    REQUIRE(enc(copied, moved));
    CHECK_EQ(to_hex(bytes), "d81c09d81d00");
    CHECK_EQ(encode_scope.size(), 1U);

    shared_ptr_decode_scope        decode_scope;
    std::shared_ptr<std::uint64_t> decoded_first;
    std::shared_ptr<std::uint64_t> decoded_second;
    auto                           dec = make_decoder<codec::shared_ptr>(bytes);
    dec.set_shared_ptr_scope(decode_scope);
    REQUIRE(dec(decoded_first, decoded_second));
    REQUIRE(decoded_first);
    CHECK_EQ(*decoded_first, 9U);
    CHECK(decoded_first == decoded_second);
    CHECK_EQ(decode_scope.size(), 1U);
}

TEST_CASE("shared_ptr codec uses IANA reference tags") {
    const auto                                        value = std::make_shared<std::uint64_t>(42U);
    const std::vector<std::shared_ptr<std::uint64_t>> sent{value, value};

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(sent));
    CHECK_EQ(to_hex(bytes), "82d81c182ad81d00");

    std::vector<std::shared_ptr<std::uint64_t>> decoded;
    auto                                        dec = make_decoder<codec::shared_ptr>(bytes);
    REQUIRE(dec(decoded));
    REQUIRE(decoded.size() == 2U);
    REQUIRE(decoded[0]);
    REQUIRE(decoded[1]);
    CHECK_EQ(*decoded[0], 42U);
    CHECK(decoded[0] == decoded[1]);
}

TEST_CASE("forwarding a raw shareable preserves following shared pointer identities") {
    const auto             first  = std::make_shared<int>(1);
    const auto             second = std::make_shared<int>(2);
    std::vector<std::byte> source;
    REQUIRE(make_encoder<codec::shared_ptr>(source)(first));

    auto                               input = make_decoder(source);
    decltype(input)::encoded_item_view view;
    REQUIRE(input(view));
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::shared_ptr>(bytes)(view, second, second));

    std::shared_ptr<int> x, y, ref;
    REQUIRE(make_decoder<codec::shared_ptr>(bytes)(x, y, ref));
    REQUIRE(x);
    REQUIRE(y);
    CHECK_EQ(*x, 1);
    CHECK_EQ(*y, 2);
    CHECK(ref == y);
    CHECK(ref != x);
}

TEST_CASE("two encoded item observers preserve shared references after a forwarded view") {
    using smart_ptr_test::count_raw_observations;
    const auto             first  = std::make_shared<int>(1);
    const auto             second = std::make_shared<int>(2);
    std::vector<std::byte> source;
    REQUIRE(make_encoder<codec::shared_ptr>(source)(first));

    encoded_item_view view;
    REQUIRE(make_decoder(source)(view));
    std::vector<std::byte> bytes;
    auto                   check = [&](auto enc) {
        REQUIRE(enc(view, second, second));
        CHECK_EQ(enc.seen, 1U);

        std::shared_ptr<int> x, y, ref;
        REQUIRE(make_decoder<codec::shared_ptr>(bytes)(x, y, ref));
        REQUIRE(x);
        REQUIRE(y);
        CHECK_EQ(*x, 1);
        CHECK_EQ(*y, 2);
        CHECK(ref == y);
        CHECK(ref != x);
    };

    SUBCASE("shared pointer codec first") { check(make_encoder<codec::shared_ptr, count_raw_observations>(bytes)); }
    SUBCASE("shared pointer codec last") { check(make_encoder<count_raw_observations, codec::shared_ptr>(bytes)); }
}

TEST_CASE("two tag observers preserve shared references after decoding a view") {
    using smart_ptr_test::count_raw_observations;
    const auto             first  = std::make_shared<int>(1);
    const auto             second = std::make_shared<int>(2);
    const auto             third  = std::make_shared<int>(3);
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::shared_ptr>(bytes)(first, second, third, second));

    auto check = [](auto dec) {
        encoded_item_view view;
        REQUIRE(dec(view));
        CHECK_EQ(dec.seen, 1U);

        // A missing index for the view would silently redirect the reference to the third object.
        std::shared_ptr<int> y, z, ref;
        REQUIRE(dec(y, z, ref));
        REQUIRE(y);
        REQUIRE(z);
        CHECK_EQ(*y, 2);
        CHECK_EQ(*z, 3);
        CHECK(ref == y);
        CHECK(ref != z);
    };

    SUBCASE("shared pointer codec first") { check(make_decoder<codec::shared_ptr, count_raw_observations>(bytes)); }
    SUBCASE("shared pointer codec last") { check(make_decoder<count_raw_observations, codec::shared_ptr>(bytes)); }
}

TEST_CASE("a variant codec rereading a shareable through a typed pointer uses one index") {
    const auto             first  = std::make_shared<std::uint64_t>(1U);
    const auto             second = std::make_shared<std::uint64_t>(2U);
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::shared_ptr>(bytes)(first, second, second));

    shared_ptr_decode_scope table;
    auto                    dec = make_decoder<codec::shared_ptr, smart_ptr_test::read_shared_value>(bytes);
    dec.set_shared_ptr_scope(table);

    std::variant<int, smart_ptr_test::ordinary_shareable> choice;
    std::shared_ptr<std::uint64_t>                        decoded, ref;
    REQUIRE(dec(choice, decoded, ref));
    CHECK_EQ(dec.calls, 1U);
    REQUIRE(choice.index() == 1);
    CHECK_EQ(std::get<1>(choice).value, 1U);
    REQUIRE(decoded);
    CHECK_EQ(*decoded, 2U);
    CHECK(ref == decoded);
    CHECK_EQ(table.size(), 2U);
}

TEST_CASE("a full table reports a shareable registration failure before a payload mismatch") {
    const auto             pointer = std::make_shared<bool>(false);
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::shared_ptr>(bytes)(pointer));

    smart_ptr_test::decode_table table{0};
    auto                         dec = make_decoder<codec::shared_ptr>(bytes);
    dec.set_shared_ptr_scope(table);

    smart_ptr_test::ordinary_shareable value;
    const auto                         result = dec(value);
    REQUIRE_FALSE(result);
    CHECK_EQ(result.error(), status_code::size_limit_exceeded);
}

TEST_CASE("a full table rejects a shareable before its payload is read") {
    const auto             pointer = std::make_shared<std::uint64_t>(300);
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::shared_ptr>(bytes)(pointer));

    auto check = [&](auto &value) {
        smart_ptr_test::decode_table table{0};
        auto                         dec = make_decoder<codec::shared_ptr>(bytes);
        dec.set_shared_ptr_scope(table);

        const auto result = dec(value);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::size_limit_exceeded);

        auto       header = make_decoder(bytes);
        as_tag_any tag;
        REQUIRE(header(tag));
        CHECK(dec.tell() == header.tell());
    };

    for (bool truncated : {false, true}) {
        CAPTURE(truncated);
        if (truncated)
            bytes.pop_back();

        smart_ptr_test::ordinary_shareable typed{.cbor_tag = {}, .value = 9};
        check(typed);
        CHECK_EQ(typed.value, 9);

        std::tuple<static_tag<28>, encoded_item_view> borrowed;
        check(borrowed);
        CHECK_EQ(std::get<1>(borrowed).size(), 0U);
    }
}

TEST_CASE("a derived graph observer can reject a typed tag") {
    const auto             tagged = std::tuple{static_tag<100>{}, 7};
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder(bytes)(tagged));

    std::tuple<static_tag<100>, int> decoded;
    auto                             dec    = make_decoder<smart_ptr_test::audit_graph>(bytes);
    const auto                       result = dec(decoded);
    REQUIRE_FALSE(result);
    CHECK_EQ(result.error(), status_code::unsupported_operation);
}

TEST_CASE("a derived shared pointer codec owns the same registration as its base") {
    const auto             first   = std::make_shared<int>(7);
    const auto             pointer = std::make_shared<int>(42);
    std::vector<std::byte> bytes;
    std::shared_ptr<int>   head, decoded, ref;

    // Cross the codec boundary so matching errors cannot cancel each other.
    SUBCASE("derived encoder") {
        REQUIRE(make_encoder<smart_ptr_test::application_graph>(bytes)(first, pointer, pointer));
        REQUIRE(make_decoder<codec::shared_ptr>(bytes)(head, decoded, ref));
    }

    SUBCASE("derived decoder") {
        REQUIRE(make_encoder<codec::shared_ptr>(bytes)(first, pointer, pointer));
        REQUIRE(make_decoder<smart_ptr_test::application_graph>(bytes)(head, decoded, ref));
    }

    REQUIRE(head);
    CHECK_EQ(*head, 7);
    REQUIRE(decoded);
    CHECK_EQ(*decoded, 42);
    CHECK(ref == decoded);
}

TEST_CASE("a bounded table resolves both references when a codec rereads the first tag") {
    const auto             first  = std::make_shared<std::uint64_t>(1U);
    const auto             second = std::make_shared<std::uint64_t>(2U);
    std::vector<std::byte> bytes;
    REQUIRE(make_encoder<codec::shared_ptr>(bytes)(first, first, second, second));

    smart_ptr_test::decode_table table{2};
    auto dec = make_decoder<codec::shared_ptr, smart_ptr_test::read_shared_value, smart_ptr_test::record_tags>(bytes);
    dec.set_shared_ptr_scope(table);

    SUBCASE("variant dispatch") {
        std::variant<int, smart_ptr_test::ordinary_shareable> choice;
        REQUIRE(dec(choice));
        REQUIRE(choice.index() == 1);
        CHECK_EQ(std::get<1>(choice).value, 1U);
    }

    SUBCASE("explicit tag handoff") {
        smart_ptr_test::shared_envelope envelope;
        REQUIRE(dec(envelope));
        CHECK_EQ(envelope.value.value, 1U);
    }

    SUBCASE("nested header read") {
        smart_ptr_test::nested_envelope envelope{};
        SUBCASE("public call") { envelope.tuple_header = false; }
        SUBCASE("tuple member") { envelope.tuple_header = true; }
        REQUIRE(dec(envelope));
        REQUIRE(envelope.pointer);
        CHECK_EQ(*envelope.pointer, 1U);
    }

    std::shared_ptr<std::uint64_t> first_ref, decoded, second_ref;
    REQUIRE(dec(first_ref, decoded, second_ref));
    REQUIRE(first_ref);
    CHECK_EQ(*first_ref, 1U);
    REQUIRE(decoded);
    CHECK_EQ(*decoded, 2U);
    CHECK(second_ref == decoded);
    CHECK(second_ref != first_ref);
    CHECK(dec.tags == std::vector<std::uint64_t>{28, 29, 28, 29});
}

TEST_CASE("a reference-taking observer cannot change the tags seen by the shared pointer codec") {
    const smart_ptr_test::ordinary_shareable first{.cbor_tag = {}, .value = 1U};
    const auto                               pointer = std::make_shared<std::uint64_t>(2U);
    const std::vector<std::uint64_t>         tags{28, 28, 29};

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<smart_ptr_test::record_tags, codec::shared_ptr>(bytes);
    REQUIRE(enc(first, pointer, pointer));
    CHECK(enc.tags == tags);

    smart_ptr_test::ordinary_shareable decoded_first;
    std::shared_ptr<std::uint64_t>     decoded, ref;
    auto                               dec = make_decoder<smart_ptr_test::record_tags, codec::shared_ptr>(bytes);
    REQUIRE(dec(decoded_first, decoded, ref));
    CHECK(dec.tags == tags);
    CHECK_EQ(decoded_first.value, 1U);
    REQUIRE(decoded);
    CHECK_EQ(*decoded, 2U);
    CHECK(ref == decoded);
}

TEST_CASE("raw map views count nested shareables in both external scopes") {
    const std::map<int, std::shared_ptr<int>> map{{1, std::make_shared<int>(1)}, {2, std::make_shared<int>(2)}};
    std::vector<std::byte>                    bytes;
    REQUIRE(make_encoder<codec::shared_ptr>(bytes)(map));

    const std::list<std::byte>  storage(bytes.begin(), bytes.end());
    const std::ranges::subrange input(storage.cbegin(), storage.cend());
    static_assert(!std::ranges::sized_range<decltype(input)>);
    auto                                decoder = make_decoder<codec::shared_ptr>(input);
    decltype(decoder)::encoded_map_view view;

    SUBCASE("both scopes reserve two indices") {
        shared_ptr_decode_scope decoded;
        decoder.set_shared_ptr_scope(decoded);
        REQUIRE(decoder(view));
        CHECK_EQ(decoded.size(), 2U);
        CHECK(decoder.tell() == input.end());

        std::vector<std::byte>  forwarded;
        auto                    encoder = make_encoder<codec::shared_ptr>(forwarded);
        shared_ptr_encode_scope encoded;
        encoder.set_shared_ptr_scope(encoded);
        REQUIRE(encoder(view));
        CHECK_EQ(encoded.size(), 2U);

        std::map<int, std::shared_ptr<int>> result;
        REQUIRE(make_decoder<codec::shared_ptr>(forwarded)(result));
        REQUIRE(result.at(1));
        REQUIRE(result.at(2));
        CHECK_EQ(*result.at(1), 1);
        CHECK_EQ(*result.at(2), 2);
    }

    SUBCASE("a full decode table stops the scan") {
        smart_ptr_test::decode_table table{1};
        decoder.set_shared_ptr_scope(table);
        const auto result = decoder(view);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::size_limit_exceeded);
    }

    SUBCASE("a full encode table stops forwarding") {
        REQUIRE(decoder(view));
        std::vector<std::byte>       forwarded;
        auto                         encoder = make_encoder<codec::shared_ptr>(forwarded);
        smart_ptr_test::encode_table table{1};
        encoder.set_shared_ptr_scope(table);
        const auto result = encoder(view);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::size_limit_exceeded);
        CHECK(forwarded.empty());
    }
}

TEST_CASE("sharedref indices count ordinary tag 28 items") {
    const auto pointer = std::make_shared<std::uint64_t>(2U);

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(wrap_as_array{smart_ptr_test::ordinary_shareable{.cbor_tag = {}, .value = 1U}, pointer, pointer}));
    REQUIRE_EQ(to_hex(bytes), "83d81c01d81c02d81d01");

    smart_ptr_test::ordinary_shareable first;
    std::shared_ptr<std::uint64_t>     decoded_pointer;
    std::shared_ptr<std::uint64_t>     decoded_reference;
    auto                               dec = make_decoder<codec::shared_ptr>(bytes);
    REQUIRE(dec(wrap_as_array{first, decoded_pointer, decoded_reference}));
    CHECK_EQ(first.value, 1U);
    REQUIRE(decoded_pointer);
    CHECK(decoded_pointer == decoded_reference);
}

TEST_CASE("sharedref indices count tag 28 pointees decoded through unique_ptr codec") {
    const auto first =
        std::make_unique<smart_ptr_test::ordinary_shareable>(smart_ptr_test::ordinary_shareable{.cbor_tag = {}, .value = 1U});
    const auto pointer = std::make_shared<std::uint64_t>(2U);

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::unique_ptr, codec::shared_ptr>(bytes);
    REQUIRE(enc(wrap_as_array{first, pointer, pointer}));
    REQUIRE_EQ(to_hex(bytes), "83d81c01d81c02d81d01");

    std::unique_ptr<smart_ptr_test::ordinary_shareable> decoded_first;
    std::shared_ptr<std::uint64_t>                      decoded_pointer;
    std::shared_ptr<std::uint64_t>                      decoded_reference;
    auto                                                dec = make_decoder<codec::unique_ptr, codec::shared_ptr>(bytes);
    REQUIRE(dec(wrap_as_array{decoded_first, decoded_pointer, decoded_reference}));
    REQUIRE(decoded_first);
    CHECK_EQ(decoded_first->value, 1U);
    REQUIRE(decoded_pointer);
    CHECK(decoded_pointer == decoded_reference);
}

TEST_CASE("sharedref indices count tag 28 values decoded through extension helpers") {
    const auto pointer = std::make_shared<std::uint64_t>(2U);

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr, smart_ptr_test::extension_shareable_codec>(bytes);
    REQUIRE(enc(wrap_as_array{smart_ptr_test::extension_shareable{1U}, pointer, pointer}));
    REQUIRE_EQ(to_hex(bytes), "83d81c01d81c02d81d01");

    smart_ptr_test::extension_shareable decoded_first;
    std::shared_ptr<std::uint64_t>      decoded_pointer;
    std::shared_ptr<std::uint64_t>      decoded_reference;
    auto                                dec = make_decoder<codec::shared_ptr, smart_ptr_test::extension_shareable_codec>(bytes);
    REQUIRE(dec(wrap_as_array{decoded_first, decoded_pointer, decoded_reference}));
    CHECK_EQ(decoded_first.value, 1U);
    REQUIRE(decoded_pointer);
    CHECK(decoded_pointer == decoded_reference);
}

TEST_CASE("shared_ptr null uses native CBOR null") {
    const std::shared_ptr<std::uint64_t> value;

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(value));
    CHECK_EQ(to_hex(bytes), "f6");

    auto decoded = std::make_shared<std::uint64_t>(1U);
    auto dec     = make_decoder<codec::shared_ptr>(bytes);
    REQUIRE(dec(decoded));
    CHECK_FALSE(decoded);
}

TEST_CASE("default shared_ptr scope persists until explicitly reset") {
    auto p = std::make_shared<std::uint64_t>(1U);

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(p));
    *p = 2U;
    REQUIRE(enc(p));
    CHECK_EQ(to_hex(bytes), "d81c01d81d00");

    enc.reset_shared_ptr_scope();
    REQUIRE(enc(p));
    CHECK_EQ(to_hex(bytes), "d81c01d81d00d81c02");

    std::shared_ptr<std::uint64_t> first;
    std::shared_ptr<std::uint64_t> second;
    auto                           dec = make_decoder<codec::shared_ptr>(bytes);
    REQUIRE(dec(first));
    REQUIRE(dec(second));
    REQUIRE(first);
    REQUIRE(second);
    CHECK_EQ(*first, 1U);
    CHECK_EQ(*second, 1U);
    CHECK(first == second);

    dec.reset_shared_ptr_scope();
    REQUIRE(dec(second));
    REQUIRE(second);
    CHECK_EQ(*second, 2U);
    CHECK(first != second);
}

TEST_CASE("external shared_ptr scope resets through the codec") {
    auto value = std::make_shared<std::uint64_t>(1U);

    smart_ptr_test::encode_table encode_table;
    std::vector<std::byte>       bytes;
    auto                         enc = make_encoder<codec::shared_ptr>(bytes);
    enc.set_shared_ptr_scope(encode_table);
    REQUIRE(enc(value));
    enc.reset_shared_ptr_scope();
    *value = 2U;
    REQUIRE(enc(value));
    CHECK_EQ(to_hex(bytes), "d81c01d81c02");

    smart_ptr_test::decode_table   decode_table;
    std::shared_ptr<std::uint64_t> first;
    std::shared_ptr<std::uint64_t> second;
    auto                           dec = make_decoder<codec::shared_ptr>(bytes);
    dec.set_shared_ptr_scope(decode_table);
    REQUIRE(dec(first));
    dec.reset_shared_ptr_scope();
    REQUIRE(dec(second));
    REQUIRE(first);
    REQUIRE(second);
    CHECK_EQ(*first, 1U);
    CHECK_EQ(*second, 2U);
    CHECK(first != second);
}

TEST_CASE("shared_ptr use needs no root wrapper") {
    auto value = std::make_shared<std::uint64_t>(1U);

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(value));
    CHECK_EQ(to_hex(bytes), "d81c01");

    std::shared_ptr<std::uint64_t> decoded;
    auto                           dec = make_decoder<codec::shared_ptr>(bytes);
    REQUIRE(dec(decoded));
    REQUIRE(decoded);
    CHECK_EQ(*decoded, 1U);
}

TEST_CASE("shared_ptr codec rejects cycles without rolling back the destination") {
    auto value   = std::make_shared<smart_ptr_test::node>();
    value->value = 7U;
    value->next  = value;

    std::vector<std::byte> bytes;
    auto                   enc    = make_encoder<codec::shared_ptr>(bytes);
    const auto             result = enc(value);
    value->next.reset();
    REQUIRE_FALSE(result);
    CHECK_EQ(result.error(), status_code::error);
    CHECK_FALSE(bytes.empty());

    const auto                            cycle_bytes = to_bytes("d81c8207d81d00");
    auto                                  dec         = make_decoder<codec::shared_ptr>(cycle_bytes);
    std::shared_ptr<smart_ptr_test::node> decoded;
    const auto                            decode_result = dec(decoded);
    REQUIRE_FALSE(decode_result);
    CHECK_EQ(decode_result.error(), status_code::error);
    REQUIRE(decoded);
    CHECK_EQ(decoded->value, 7U);
    CHECK_FALSE(decoded->next);
}

TEST_CASE("shared_ptr identity uses the exact pointer type and target address") {
    struct pair {
        std::uint64_t first{};
        std::uint64_t second{};
    };

    auto                                              owner  = std::make_shared<pair>(pair{.first = 1U, .second = 2U});
    auto                                              first  = std::shared_ptr<std::uint64_t>{owner, &owner->first};
    auto                                              second = std::shared_ptr<std::uint64_t>{owner, &owner->second};
    const std::vector<std::shared_ptr<std::uint64_t>> values{first, second};

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(values));
    CHECK_EQ(to_hex(bytes), "82d81c01d81c02");
}

TEST_CASE("same typed address collapses even with different control blocks") {
    std::uint64_t                                     raw    = 7U;
    const auto                                        noop   = [](std::uint64_t *) {};
    auto                                              first  = std::shared_ptr<std::uint64_t>{&raw, noop};
    auto                                              second = std::shared_ptr<std::uint64_t>{&raw, noop};
    const std::vector<std::shared_ptr<std::uint64_t>> values{first, second};

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(values));
    CHECK_EQ(to_hex(bytes), "82d81c07d81d00");

    std::vector<std::shared_ptr<std::uint64_t>> decoded;
    auto                                        dec = make_decoder<codec::shared_ptr>(bytes);
    REQUIRE(dec(decoded));
    REQUIRE(decoded.size() == 2U);
    CHECK(decoded[0] == decoded[1]);
}

TEST_CASE("external scopes preserve references across calls") {
    auto value = std::make_shared<std::uint64_t>(1U);

    smart_ptr_test::encode_table encode_table;
    encode_table.reserve(4U);
    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    enc.set_shared_ptr_scope(encode_table);
    REQUIRE(enc(value));
    REQUIRE(enc(value));
    CHECK_EQ(to_hex(bytes), "d81c01d81d00");

    smart_ptr_test::decode_table decode_table;
    decode_table.reserve(4U);
    std::shared_ptr<std::uint64_t> first;
    std::shared_ptr<std::uint64_t> second;
    auto                           dec = make_decoder<codec::shared_ptr>(bytes);
    dec.set_shared_ptr_scope(decode_table);
    REQUIRE(dec(first));
    REQUIRE(dec(second));
    REQUIRE(first);
    REQUIRE(second);
    CHECK(first == second);
    CHECK_EQ(*first, 1U);
}

TEST_CASE("external scopes deliberately retain the first cross-call snapshot") {
    auto value = std::make_shared<std::uint64_t>(1U);

    smart_ptr_test::encode_table table;
    std::vector<std::byte>       bytes;
    auto                         enc = make_encoder<codec::shared_ptr>(bytes);
    enc.set_shared_ptr_scope(table);
    REQUIRE(enc(value));
    *value = 2U;
    REQUIRE(enc(value));
    CHECK_EQ(to_hex(bytes), "d81c01d81d00");

    table.reset();
    REQUIRE(enc(value));
    CHECK_EQ(to_hex(bytes), "d81c01d81d00d81c02");
}

TEST_CASE("external table status failures propagate unchanged") {
    auto value = std::make_shared<std::uint64_t>(1U);

    smart_ptr_test::encode_table table{0U};
    std::vector<std::byte>       bytes;
    auto                         enc = make_encoder<codec::shared_ptr>(bytes);
    enc.set_shared_ptr_scope(table);
    const auto result = enc(value);
    REQUIRE_FALSE(result);
    CHECK_EQ(result.error(), status_code::size_limit_exceeded);
    CHECK(bytes.empty());
}

TEST_CASE("failed external encode calls leave caller-owned table state terminal") {
    auto value   = std::make_shared<smart_ptr_test::node>();
    value->value = 3U;
    value->next  = value;

    smart_ptr_test::encode_table table;
    std::vector<std::byte>       bytes;
    auto                         enc = make_encoder<codec::shared_ptr>(bytes);
    enc.set_shared_ptr_scope(table);
    REQUIRE_FALSE(enc(value));

    const auto retained_failure = enc(value);
    REQUIRE_FALSE(retained_failure);
    CHECK_EQ(retained_failure.error(), status_code::error);

    table.reset();
    value->next.reset();
    REQUIRE(enc(value));
}

TEST_CASE("failed external decode calls leave caller-owned table state terminal") {
    smart_ptr_test::decode_table table;

    const auto incomplete_bytes = to_bytes("d81c8207");
    auto       incomplete_dec   = make_decoder<codec::shared_ptr>(incomplete_bytes);
    incomplete_dec.set_shared_ptr_scope(table);
    std::shared_ptr<smart_ptr_test::partial_record> partial;
    const auto                                      incomplete_result = incomplete_dec(partial);
    REQUIRE_FALSE(incomplete_result);
    CHECK_EQ(incomplete_result.error(), status_code::incomplete);
    REQUIRE(partial);
    CHECK_EQ(partial->first, 7U);

    const auto reference_bytes = to_bytes("d81d00");
    auto       reference_dec   = make_decoder<codec::shared_ptr>(reference_bytes);
    reference_dec.set_shared_ptr_scope(table);
    std::shared_ptr<smart_ptr_test::partial_record> reference;
    const auto                                      reference_result = reference_dec(reference);
    REQUIRE_FALSE(reference_result);
    CHECK_EQ(reference_result.error(), status_code::error);
    CHECK_FALSE(reference);

    table.reset();
    const auto complete_bytes = to_bytes("d81c82076178");
    auto       complete_dec   = make_decoder<codec::shared_ptr>(complete_bytes);
    complete_dec.set_shared_ptr_scope(table);
    REQUIRE(complete_dec(reference));
    REQUIRE(reference);
    CHECK_EQ(reference->first, 7U);
    CHECK_EQ(reference->second, "x");
}

TEST_CASE("external decode tables reject references with a different pointee type") {
    smart_ptr_test::decode_table table;

    const auto first_bytes = to_bytes("d81c01");
    auto       first_dec   = make_decoder<codec::shared_ptr>(first_bytes);
    first_dec.set_shared_ptr_scope(table);
    std::shared_ptr<std::uint64_t> first;
    REQUIRE(first_dec(first));

    const auto reference_bytes = to_bytes("d81d00");
    auto       reference_dec   = make_decoder<codec::shared_ptr>(reference_bytes);
    reference_dec.set_shared_ptr_scope(table);
    std::shared_ptr<std::string> wrong_type;
    const auto                   result = reference_dec(wrong_type);
    REQUIRE_FALSE(result);
    CHECK_EQ(result.error(), status_code::error);
    CHECK_FALSE(wrong_type);
}

TEST_CASE("shared_ptr decoder rejects invalid and incomplete references") {
    SUBCASE("reference is outside the table") {
        const auto                     bytes = to_bytes("d81d00");
        auto                           dec   = make_decoder<codec::shared_ptr>(bytes);
        std::shared_ptr<std::uint64_t> value;
        const auto                     result = dec(value);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::error);
    }

    SUBCASE("wire reference does not narrow to the host table index") {
        const auto                     bytes = to_bytes("d81d1bffffffffffffffff");
        auto                           dec   = make_decoder<codec::shared_ptr>(bytes);
        std::shared_ptr<std::uint64_t> value;
        const auto                     result = dec(value);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::error);
        CHECK_FALSE(value);
    }

    SUBCASE("shareable pointee is incomplete but remains assigned") {
        auto source = std::make_shared<smart_ptr_test::partial_record>(smart_ptr_test::partial_record{.first = 11U, .second = "Ada"});
        std::vector<std::byte> bytes;
        auto                   enc = make_encoder<codec::shared_ptr>(bytes);
        REQUIRE(enc(source));
        bytes.pop_back();

        auto                                            dec = make_decoder<codec::shared_ptr>(bytes);
        std::shared_ptr<smart_ptr_test::partial_record> value;
        const auto                                      result = dec(value);
        REQUIRE_FALSE(result);
        CHECK_EQ(result.error(), status_code::incomplete);
        REQUIRE(value);
        CHECK_EQ(value->first, 11U);
    }
}

TEST_CASE("smart pointer codecs decode unsized non-contiguous input") {
    auto                                        value = std::make_shared<std::uint64_t>(42U);
    std::vector<std::shared_ptr<std::uint64_t>> sent{value, value};

    std::vector<std::byte> bytes;
    auto                   enc = make_encoder<codec::shared_ptr>(bytes);
    REQUIRE(enc(sent));

    const std::list<std::byte> storage(bytes.begin(), bytes.end());
    auto                       input = std::ranges::subrange(storage.begin(), storage.end());
    static_assert(!std::ranges::sized_range<decltype(input)>);
    static_assert(!std::ranges::contiguous_range<decltype(input)>);

    std::vector<std::shared_ptr<std::uint64_t>> decoded;
    auto                                        dec = make_decoder<codec::shared_ptr>(input);
    REQUIRE(dec(decoded));
    REQUIRE(decoded.size() == 2U);
    CHECK(decoded[0] == decoded[1]);
}

TEST_CASE("unambiguous unique_ptr variants dispatch by wire shape once") {
    using variant_type = std::variant<std::unique_ptr<std::uint64_t>, std::string>;

    {
        const auto   pointer = std::make_unique<std::uint64_t>(5U);
        const auto   bytes   = smart_ptr_test::encode_unique(pointer);
        auto         dec     = make_decoder<codec::unique_ptr>(bytes);
        variant_type value;
        REQUIRE(dec(value));
        REQUIRE(std::holds_alternative<std::unique_ptr<std::uint64_t>>(value));
        REQUIRE(std::get<std::unique_ptr<std::uint64_t>>(value));
        CHECK_EQ(*std::get<std::unique_ptr<std::uint64_t>>(value), 5U);
    }

    {
        std::vector<std::byte> bytes;
        auto                   enc = make_encoder(bytes);
        REQUIRE(enc(std::string{"Ada"}));
        auto         dec = make_decoder<codec::unique_ptr>(bytes);
        variant_type value;
        REQUIRE(dec(value));
        CHECK_EQ(std::get<std::string>(value), "Ada");
    }
}

TEST_CASE("CDDL uses native null and shared-reference tags") {
    std::string unique_schema;
    cddl::schema_to<std::unique_ptr<int>>(unique_schema);
    CHECK_EQ(unique_schema, "root = int / null");

    std::string shared_schema;
    cddl::schema_to<std::shared_ptr<int>>(shared_schema);
    CHECK_EQ(shared_schema, "root = null / #6.28(int) / #6.29(uint)");
}
