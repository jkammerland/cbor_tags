#pragma once

#include <utility>

namespace cbor::tags::detail {

struct encoded_element_complete {
    constexpr void operator()() const noexcept {}
};

struct encode_elements_available {
    constexpr bool operator()() const noexcept { return true; }
};

// The ordinary encoder throws when an element does not fit. A resumable writer
// returns false instead, and the loop stops on that element.
template <typename Encoder>
concept ReportsShortWrite = requires { typename Encoder::reports_short_write; };

template <typename Encoder, typename T> constexpr bool encode_element(Encoder &encoder, T &&item) {
    if constexpr (ReportsShortWrite<Encoder>)
        return encoder.encode(std::forward<T>(item));
    else {
        encoder.encode(std::forward<T>(item));
        return true;
    }
}

// The ordinary loop has no progress bookkeeping. Resumable callers can retain
// the completed prefix without changing codec dispatch or element binding.
// Returns false after a short write.
template <typename Encoder, typename Iterator, typename Sentinel, typename Completed = encoded_element_complete,
          typename Available = encode_elements_available>
constexpr bool encode_array_elements(Encoder &encoder, Iterator &current, const Sentinel &last, Completed completed = {},
                                     Available available = {}) {
    for (; current != last && available(); ++current) {
        const auto &item = *current;
        if (!encode_element(encoder, item))
            return false;
        completed();
    }

    return true;
}

// Commit keys and mapped values separately so a suspended pair never replays
// its already published key. Ordinary callers use the no-op callback.
template <typename Encoder, typename Iterator, typename Sentinel, typename Completed = encoded_element_complete,
          typename Available = encode_elements_available>
constexpr bool encode_map_elements(Encoder &encoder, Iterator &current, const Sentinel &last, bool &key_complete, Completed completed = {},
                                   Available available = {}) {
    for (; current != last && available(); ++current) {
        const auto &entry = *current;
        if (!key_complete) {
            if (!encode_element(encoder, pair_first(entry)))
                return false;
            key_complete = true;
            completed();
        }
        if (!encode_element(encoder, pair_second(entry)))
            return false;
        key_complete = false;
        completed();
    }

    return true;
}

} // namespace cbor::tags::detail
