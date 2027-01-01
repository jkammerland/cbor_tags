#include <algorithm>
#include <array>
#include <cbor_tags/cbor_detail.h>
#include <cbor_tags/detail/cbor_decode_elements.h>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <doctest/doctest.h>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

TEST_SUITE("detail/appender") {
    TEST_CASE("map insertion forwards a move-only key and value separately") {
        using entry    = std::pair<std::unique_ptr<int>, std::unique_ptr<int>>;
        using map_type = std::map<entry::first_type, entry::second_type>;
        static_assert(cbor::tags::detail::AssignableInsertOrAssignMap<map_type, entry>);

        map_type                               items;
        cbor::tags::detail::appender<map_type> append;
        append(items, entry{std::make_unique<int>(7), std::make_unique<int>(42)});

        REQUIRE_EQ(items.size(), 1U);
        const auto &[key, value] = *items.begin();
        REQUIRE(key);
        REQUIRE(value);
        CHECK_EQ(*key, 7);
        CHECK_EQ(*value, 42);
    }

    TEST_CASE("fixed buffers accept elements with deleted move assignment") {
        // Construct the by-value argument in place. MSVC tries to copy a braced temporary.
        struct element {
            element(int n = 0) : value(n) {}

            int      value{};
            element &operator=(const element &) = default;
            element &operator=(element &&)      = delete;
        };
        struct mutable_source {
            mutable_source(int n = 0) : value(n) {}

            int             value{};
            mutable_source &operator=(mutable_source &)  = default;
            mutable_source &operator=(mutable_source &&) = delete;
        };

        const auto check = []<typename T>() {
            std::array<T, 1>                              items{};
            cbor::tags::detail::appender<decltype(items)> append;
            append(items, 42);
            CHECK_EQ(items.front().value, 42);
        };
        check.template operator()<element>();
        check.template operator()<mutable_source>();
    }

    TEST_CASE("resuming a map value requires a pending key") {
        using namespace cbor::tags;
        struct value_decoder {
            int         calls{};
            status_code decode(int &) {
                ++calls;
                return status_code::success;
            }
        } decoder;

        using map_type = std::map<int, int>;
        map_type                                          items;
        detail::appender<map_type>                        append;
        std::optional<detail::decoded_map_pair<map_type>> entry;
        bool                                              key_complete = true;
        bool                                              ended{};
        std::uint64_t                                     count{};

        const auto result = detail::decode_map_elements<false>(decoder, items, append, entry, key_complete, count, ended, 0, 1);
        CHECK(result == status_code::error);
        CHECK_EQ(decoder.calls, 0);
        CHECK(items.empty());
        CHECK_EQ(count, 0U);
    }

    TEST_CASE_TEMPLATE("dynamic byte append accepts empty views and preserves existing bytes", Buffer, std::vector<std::byte>,
                       std::deque<std::byte>, std::list<std::byte>) {
        Buffer buffer;
        SUBCASE("empty output") {}
        SUBCASE("existing output") { buffer = {std::byte{1}, std::byte{2}}; }

        const auto                           original = buffer;
        cbor::tags::detail::appender<Buffer> append;
        append(buffer, std::span<const std::byte>{});
        append(buffer, std::string_view{});
        CHECK(buffer == original);

        const std::array payload{std::byte{3}, std::byte{4}};
        append(buffer, std::span<const std::byte>{payload.data(), 0});
        // Exercise an empty view backed by nonempty, non-null storage.
        append(buffer, std::string_view{"abc"}.substr(0, 0));
        CHECK(buffer == original);

        append(buffer, std::span<const std::byte>{payload});
        append(buffer, std::string_view{"xy"});
        auto expected = original;
        expected.push_back(std::byte{3});
        expected.push_back(std::byte{4});
        expected.push_back(std::byte{'x'});
        expected.push_back(std::byte{'y'});
        CHECK(buffer == expected);

        append(buffer, std::span<const std::byte>{});
        append(buffer, std::string_view{});
        CHECK(buffer == expected);
    }
}
