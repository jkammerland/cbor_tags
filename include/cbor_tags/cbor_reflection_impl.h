#pragma once

#include "cbor_tags/cbor_concepts.h"
#include "cbor_tags/cbor_detail.h"
#include "cbor_tags/cbor_reflection_count.h"
#include "cbor_tags/detail/cbor_reflection_tuple.h"

#include <tuple>
#include <type_traits>
#include <utility>

#if !CBOR_TAGS_HAS_STD_REFLECTION && !CBOR_TAGS_HAS_BOOST_PFR_NAMES

namespace cbor::tags::detail {
constexpr size_t MAX_REFLECTION_MEMBERS = 24;

// A const volatile lvalue reference cannot bind to a bit-field's temporary copy.
template <typename... Fields> void addressable_fields(const volatile Fields &...);

template <bool CheckNoexcept, typename T> constexpr auto aggregate_fields(T &&object) {
    using type = std::decay_t<T>;
    using probe = std::conditional_t<std::is_trivially_copy_constructible_v<type>, any_ref, any>;
    static_assert(IsAggregate<type>, "Type must be an aggregate");

    if constexpr (IsTuple<type>) {
        return; // unreachable due to IsAggregate
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22, p23, p24] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22, p23, p24); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15), decltype(p16), decltype(p17), decltype(p18), decltype(p19), decltype(p20), decltype(p21), decltype(p22), decltype(p23), decltype(p24)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22, p23, p24);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22, p23] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22, p23); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15), decltype(p16), decltype(p17), decltype(p18), decltype(p19), decltype(p20), decltype(p21), decltype(p22), decltype(p23)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22, p23);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15), decltype(p16), decltype(p17), decltype(p18), decltype(p19), decltype(p20), decltype(p21), decltype(p22)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21, p22);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15), decltype(p16), decltype(p17), decltype(p18), decltype(p19), decltype(p20), decltype(p21)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20, p21);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15), decltype(p16), decltype(p17), decltype(p18), decltype(p19), decltype(p20)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19, p20);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15), decltype(p16), decltype(p17), decltype(p18), decltype(p19)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18, p19);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15), decltype(p16), decltype(p17), decltype(p18)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17, p18);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15), decltype(p16), decltype(p17)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16, p17);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15), decltype(p16)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15, p16);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14), decltype(p15)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13), decltype(p14)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12), decltype(p13)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11), decltype(p12)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10), decltype(p11)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9, p10] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9), decltype(p10)>(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8, p9] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8, p9); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8), decltype(p9)>(p1, p2, p3, p4, p5, p6, p7, p8, p9);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7, p8] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7, p8); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7), decltype(p8)>(p1, p2, p3, p4, p5, p6, p7, p8);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6, p7] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6, p7); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6), decltype(p7)>(p1, p2, p3, p4, p5, p6, p7);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5, p6] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5, p6); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5), decltype(p6)>(p1, p2, p3, p4, p5, p6);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4, p5] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4, p5); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4), decltype(p5)>(p1, p2, p3, p4, p5);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe, probe>) {
        auto &[p1, p2, p3, p4] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3, p4); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3), decltype(p4)>(p1, p2, p3, p4);
    } else if constexpr (IsBracesContructible<type, probe, probe, probe>) {
        auto &[p1, p2, p3] = object;
        static_assert(requires { detail::addressable_fields(p1, p2, p3); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2), decltype(p3)>(p1, p2, p3);
    } else if constexpr (IsBracesContructible<type, probe, probe>) {
        auto &[p1, p2] = object;
        static_assert(requires { detail::addressable_fields(p1, p2); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1), decltype(p2)>(p1, p2);
    } else if constexpr (IsBracesContructible<type, probe>) {
        auto &[p1] = object;
        static_assert(requires { detail::addressable_fields(p1); }, "Automatic reflection does not support bit-fields");
        return detail::forward_fields<CheckNoexcept, T, decltype(p1)>(p1);
    } else {
        static_assert(std::is_empty_v<type>,
                      "Could not reflect this non-empty aggregate with the generated C++20 fallback. "
                      "Its member count may be outside CBOR_TAGS_REFLECTION_RANGES, or its members may require "
                      "incompatible value and reference probes. Use a matching generated range, native reflection, "
                      "or a custom encoder/decoder.");
        return detail::forward_fields<CheckNoexcept, T>();
    }
}

template <typename T>
    requires IsAggregate<T> || IsTuple<T>
constexpr auto aggregate_binding_count = []() consteval {
    using type = std::remove_cvref_t<T>;
    if constexpr (IsTuple<type>) {
        return std::tuple_size_v<type>;
    } else {
        return std::tuple_size_v<decltype(to_tuple(std::declval<type &>()))>;
    }
}();
} // namespace cbor::tags::detail

#endif
