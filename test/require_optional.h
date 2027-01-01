#pragma once

#include <doctest/doctest.h>
#include <optional>
#include <source_location>
#include <utility>

// Bind the result before CHECK so doctest does not catch a fatal assertion inside a nonfatal one.
template <typename Optional> auto &require_optional(Optional &value, std::source_location caller = std::source_location::current()) {
    if (value.has_value())
        return *value;

    DOCTEST_ADD_FAIL_AT(caller.file_name(), static_cast<int>(caller.line()), "expected an engaged optional");
    throw std::bad_optional_access{};
}

// Move out of temporary optionals to avoid dangling references.
template <typename T> T require_optional(std::optional<T> &&value, std::source_location caller = std::source_location::current()) {
    return std::move(require_optional(value, caller));
}

// A const temporary cannot be moved from, but must still return an owned value.
template <typename T> T require_optional(const std::optional<T> &&value, std::source_location caller = std::source_location::current()) {
    return require_optional(value, caller);
}
