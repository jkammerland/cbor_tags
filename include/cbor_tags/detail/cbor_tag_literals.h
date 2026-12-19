#pragma once

#include <cstdint>
#include <limits>
#include <string_view>

namespace cbor::tags::detail {

consteval unsigned tag_digit(char c) {
    if (c >= '0' && c <= '9')
        return static_cast<unsigned>(c - '0');
    if (c >= 'a' && c <= 'f')
        return static_cast<unsigned>(c - 'a') + 10U;
    if (c >= 'A' && c <= 'F')
        return static_cast<unsigned>(c - 'A') + 10U;
    throw "Invalid CBOR tag digit";
}

template <unsigned Base, char... Chars> consteval std::uint64_t parse_tag_literal() {
    constexpr char   spelling[]{Chars...};
    std::string_view digits{spelling, sizeof(spelling)};
    if (Base == 16 && (digits.starts_with("0x") || digits.starts_with("0X"))) {
        digits.remove_prefix(2);
    }

    // Numeric literal templates receive the separators as part of the spelling.
    std::uint64_t result{};
    for (char c : digits) {
        if (c == '\'')
            continue;

        const auto digit = tag_digit(c);
        if (digit >= Base || result > (std::numeric_limits<std::uint64_t>::max() - digit) / Base)
            throw "CBOR tag literal is invalid or exceeds uint64_t";

        result = result * Base + digit;
    }
    return result;
}

} // namespace cbor::tags::detail
