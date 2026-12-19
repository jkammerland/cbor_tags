#pragma once

namespace resumable_test {

template <typename Storage>
concept HasStoredValues = requires(const Storage &storage) { storage.values(); };

// Keep references to owned storage while returning temporary views by value.
template <typename Storage> constexpr decltype(auto) stored_values(const Storage &storage) {
    if constexpr (HasStoredValues<Storage>)
        return storage.values();
    else
        return storage;
}

} // namespace resumable_test
