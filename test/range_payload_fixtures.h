#pragma once

#include <cbor_tags/cbor.h>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <type_traits>

namespace range_payload {

// Only one projection produces a complete item.
template <bool Const> struct project_integer {
    template <typename Int> constexpr auto operator()(Int &value) const {
        if constexpr (std::is_const_v<Int> == Const)
            return static_cast<unsigned>(value);
        else
            return cbor::tags::static_tag<7>{};
    }
};

// The encoder must materialize the value before it can suspend.
template <typename Value> struct marker_iterator {
    using value_type      = Value;
    using difference_type = std::ptrdiff_t;

    struct proxy {
        const Value &value;

        explicit proxy(const Value &item) : value(item) {}
        operator Value() const { return value; }
    };

    const Value *current{};

    proxy            operator*() const { return proxy{*current}; }
    marker_iterator &operator++() {
        ++current;
        return *this;
    }
    void operator++(int) { ++*this; }
    bool operator==(const marker_iterator &) const = default;
};

template <typename Value> auto one_proxy(Value &item) {
    using iterator = marker_iterator<Value>;
    static_assert(std::input_iterator<iterator>);
    return std::ranges::subrange{iterator{&item}, iterator{&item + 1}, std::size_t{1}};
}

} // namespace range_payload
