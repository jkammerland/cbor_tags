#pragma once

#include "cbor_tags/cbor_reflection.h"
#include "cbor_tags/detail/cbor_item_shape.h"
#include "cbor_tags/detail/cbor_variant_traits.h"
#include "cbor_tags/extensions/cddl_traits.h"

#include <concepts>
#include <cstddef>
#include <memory>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

namespace cbor::tags::detail {

template <typename T>
concept SmartPointerElement = !std::is_void_v<T> && !std::is_array_v<T> && !std::is_const_v<T>;

// The standard permits some shared_ptr array observer declarations to differ
// between implementations. Reject standard array owners by type instead of
// inferring scalar ownership from those observers.
template <typename Pointer> struct is_unsupported_standard_array_smart_pointer : std::false_type {};

template <typename T> struct is_unsupported_standard_array_smart_pointer<std::shared_ptr<T[]>> : std::true_type {};

template <typename T, std::size_t Size> struct is_unsupported_standard_array_smart_pointer<std::shared_ptr<T[Size]>> : std::true_type {};

template <typename T, typename Deleter>
struct is_unsupported_standard_array_smart_pointer<std::unique_ptr<T[], Deleter>> : std::true_type {};

template <typename Pointer>
concept UnsupportedStandardArraySmartPointer = is_unsupported_standard_array_smart_pointer<std::remove_cvref_t<Pointer>>::value;

template <typename Pointer>
concept SmartPointerCore =
    requires { typename std::remove_cvref_t<Pointer>::element_type; } &&
    SmartPointerElement<typename std::remove_cvref_t<Pointer>::element_type> && (!UnsupportedStandardArraySmartPointer<Pointer>) &&
    requires(std::remove_cvref_t<Pointer> &pointer, const std::remove_cvref_t<Pointer> &const_pointer,
             typename std::remove_cvref_t<Pointer>::element_type *raw) {
        { const_pointer.get() } -> std::same_as<typename std::remove_cvref_t<Pointer>::element_type *>;
        { *const_pointer } -> std::same_as<typename std::remove_cvref_t<Pointer>::element_type &>;
        { static_cast<bool>(const_pointer) } -> std::same_as<bool>;
        { pointer.reset() } -> std::same_as<void>;
        { pointer.reset(raw) } -> std::same_as<void>;
    };

template <typename Pointer>
concept HasSmartPointerCopyOperations = requires(std::remove_cvref_t<Pointer> &destination, const std::remove_cvref_t<Pointer> &source) {
    { std::remove_cvref_t<Pointer>{source} } -> std::same_as<std::remove_cvref_t<Pointer>>;
    { destination = source } -> std::same_as<std::remove_cvref_t<Pointer> &>;
};

template <typename Pointer>
concept HasSmartPointerMoveOperations = requires(std::remove_cvref_t<Pointer> &destination, std::remove_cvref_t<Pointer> &&source) {
    { std::remove_cvref_t<Pointer>{std::move(source)} } -> std::same_as<std::remove_cvref_t<Pointer>>;
    { destination = std::move(source) } -> std::same_as<std::remove_cvref_t<Pointer> &>;
};

template <typename Pointer>
concept HasSmartPointerCopyConstruction = requires(const std::remove_cvref_t<Pointer> &source) {
    { std::remove_cvref_t<Pointer>{source} } -> std::same_as<std::remove_cvref_t<Pointer>>;
};

template <typename Pointer>
concept IsSharedPointer = SmartPointerCore<Pointer> && HasSmartPointerCopyOperations<Pointer>;

template <typename Pointer>
concept IsUniquePointer =
    SmartPointerCore<Pointer> && HasSmartPointerMoveOperations<Pointer> && (!HasSmartPointerCopyConstruction<Pointer>);

template <typename Pointer>
concept IsSmartPointer = IsUniquePointer<Pointer> || IsSharedPointer<Pointer>;

template <typename Pointer> using smart_pointer_element_t = typename std::remove_cvref_t<Pointer>::element_type;

template <typename T> constexpr decltype(auto) pointer_group_members(T &value) {
    if constexpr (IsAggregate<T>) {
        return to_tuple(value);
    } else {
        return (value);
    }
}

template <typename T> using pointer_tuple_t = std::remove_cvref_t<decltype(pointer_group_members(std::declval<T &>()))>;

// Only an ordinary untagged group with one member passes its member's null
// state through. A selected codec owns the shape of the whole group.
template <typename T, typename Self = void>
concept TransparentPointerGroup =
    (IsAggregate<T> || IsUntaggedTuple<T>) && !IsTag<T> &&
    (std::is_void_v<Self> || !codec_payload_has_item_customization<Self, T, payload_decode_context::header>()) &&
    std::tuple_size_v<pointer_tuple_t<T>> == 1U;

template <typename T> using pointer_group_member_t = std::tuple_element_t<0, pointer_tuple_t<T>>;

// CDDL has no active transcoder. Use the application's declared wire type
// when checking the same null ambiguity in a generated schema.
template <typename T, typename Self, typename = void> struct pointer_wire_type : std::type_identity<T> {};
template <typename T>
struct pointer_wire_type<T, void, std::void_t<cddl::wire_type_t<T>>> : std::type_identity<std::remove_cvref_t<cddl::wire_type_t<T>>> {};
template <typename T, typename Self> using pointer_wire_type_t = typename pointer_wire_type<std::remove_cvref_t<T>, Self>::type;

template <typename T, typename Self = void> consteval bool has_known_null_wire_impl() {
    using type = pointer_wire_type_t<T, Self>;
    if constexpr (std::same_as<type, std::nullptr_t> || std::same_as<type, simple> || IsSmartPointer<type> || IsOptional<type>) {
        return true;
    } else if constexpr (IsVariant<type>) {
        return with_variant_alternatives<type>([]<typename... Ts>() { return (has_known_null_wire_impl<Ts, Self>() || ...); });
    } else if constexpr (TransparentPointerGroup<type, Self> && !BoundEncoderOverride<Self, T>) {
        using member = std::remove_cvref_t<pointer_group_member_t<type>>;
        return has_known_null_wire_impl<member, Self>();
    } else {
        return false;
    }
}

template <typename T> struct has_known_null_wire : std::bool_constant<has_known_null_wire_impl<T>()> {};

template <typename T, typename Self = void> inline constexpr bool has_known_null_wire_v = has_known_null_wire_impl<T, Self>();

template <typename T> inline constexpr bool is_supported_smart_pointer_v = IsSmartPointer<T>;

} // namespace cbor::tags::detail
