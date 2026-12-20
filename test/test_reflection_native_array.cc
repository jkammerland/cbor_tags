#include <array>
#include <cbor_tags/cbor_reflection.h>
#include <concepts>
#include <string>
#include <tuple>
#include <utility>

struct packet {
    int values[2];
};

struct matrix_packet {
    int values[1][2];
};

struct move_only {
    int moves = 0;

    constexpr move_only() = default;
    constexpr move_only(move_only &&source) noexcept : moves(source.moves + 1) {}
};

struct mixed_packet {
    move_only values[2];
    int (&alias)[2];
};

constexpr bool check_mixed_packet() {
    int  aliased[]{1, 2};
    auto fields = cbor::tags::to_tuple(mixed_packet{{}, aliased});
    static_assert(std::same_as<decltype(fields), std::tuple<std::array<move_only, 2>, int (&)[2]>>);

    const auto &values = std::get<0>(fields);
    return values[0].moves == 1 && values[1].moves == 1 && &std::get<1>(fields) == &aliased;
}

struct text_packet {
    std::string values[2];
};

int main() {
    // The source is gone before we inspect the owned field.
    constexpr auto owned = cbor::tags::to_tuple(packet{{1, 2}});
    static_assert(std::get<0>(owned)[0] == 1 && std::get<0>(owned)[1] == 2);

    // Keep every extent when copying from a const rvalue.
    constexpr matrix_packet matrix{{{3, 4}}};
    constexpr auto          copied = cbor::tags::to_tuple(std::move(matrix));
    static_assert(std::same_as<decltype(copied), const std::tuple<std::array<std::array<int, 2>, 1>>>);
    static_assert(std::get<0>(copied)[0][0] == 3 && std::get<0>(copied)[0][1] == 4);

    static_assert(check_mixed_packet());
    static_assert(noexcept(cbor::tags::to_tuple(std::declval<text_packet &>())));
    static_assert(noexcept(cbor::tags::to_tuple(std::declval<text_packet &&>())));
    static_assert(!noexcept(cbor::tags::to_tuple(std::declval<const text_packet &&>())));

    packet source{{1, 2}};
    auto   borrowed          = cbor::tags::to_tuple(source);
    std::get<0>(borrowed)[1] = 3;
    return source.values[1] == 3 ? 0 : 1;
}
