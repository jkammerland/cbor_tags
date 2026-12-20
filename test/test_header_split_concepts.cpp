#include "cbor_tags/cbor_concepts.h"

#include <array>
#include <optional>
#include <span>
#include <variant>

namespace {

using namespace cbor::tags;
using namespace cbor::tags::literals;

static_assert(CborFixedOutputBuffer<std::array<std::byte, 2>>);
static_assert(CborInputBuffer<std::span<const std::byte>>);
static_assert(!CborOutputBuffer<std::span<const std::byte>>);

static_assert(IsBoundedSizeWrapper<bounded_size<int, 1, 4>>);
static_assert(IsDynamicBoundedSizeWrapper<dynamic_bounded_size<int>>);
static_assert(std::same_as<decltype(123_tag), static_tag<123>>);
static_assert(std::same_as<decltype(0xAf_hex_tag), static_tag<175>>);

static_assert(std::same_as<decltype(2'000_tag), static_tag<2000>>);
static_assert(std::same_as<decltype(0xAB'CD_hex_tag), static_tag<43981>>);
static_assert(std::same_as<decltype(0xFFFF'FFFF'FFFF'FFFF_hex_tag), static_tag<UINT64_MAX>>);
static_assert(std::same_as<decltype(18'446'744'073'709'551'615_tag), static_tag<UINT64_MAX>>);

// Variant checks expand all alternatives, including nested optionals.
using mixed_integers = std::variant<float, std::optional<int>, unsigned>;
static_assert(IsCborMajor<mixed_integers>);
static_assert(IsVariantWithSignedInteger<mixed_integers>);
static_assert(IsVariantWithUnsignedInteger<mixed_integers>);
static_assert(!IsStrictVariant<mixed_integers>);

static_assert(IsVariantWithOnlySignedInteger<std::variant<float, std::optional<int>>>);
static_assert(IsVariantWithOnlyUnsignedInteger<std::variant<float, unsigned>>);
static_assert(IsVariantWithoutIntegers<std::variant<float, double>>);
static_assert(!variant_contains_integer<int>::value);
static_assert(!variant_contains_unsigned_or_negative<unsigned>::value);
static_assert(!IsCborMajor<std::variant<int, void *>>);

} // namespace
