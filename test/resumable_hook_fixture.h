#pragma once

#include <cbor_tags/cbor_resumable.h>
#include <cstdint>
#include <string>
#include <type_traits>

namespace resumable_test {
using namespace cbor::tags;

struct explicitly_resumable_record {
    std::uint32_t number{};
    std::string   text;
    int           ordinary_calls{};
    int           resumable_calls{};
    mutable int   ordinary_encode_calls{};
    mutable int   resumable_encode_calls{};

    template <typename Encoder> auto encode(Encoder &enc) const {
        ++ordinary_encode_calls;
        return enc(wrap_as_array{number, text});
    }
    template <typename Decoder> auto decode(Decoder &dec) {
        ++ordinary_calls;
        return dec(wrap_as_array{number, text});
    }
};

template <typename Context> resumable<status_code> resumable_decode(Context &context, explicitly_resumable_record &value) {
    ++value.resumable_calls;
    co_return co_await context(wrap_as_array{value.number, value.text});
}

template <typename Context> resumable<status_code> resumable_encode(Context &context, const explicitly_resumable_record &value) {
    ++value.resumable_encode_calls;
    co_return co_await context(wrap_as_array{value.number, value.text});
}

struct explicitly_transcoded_record {
    std::uint32_t number{};
    std::string   text;
    mutable int   ordinary_calls{};
    mutable int   resumable_calls{};

    template <typename Context> auto transcode(Context &context) {
        ++ordinary_calls;
        return context(wrap_as_array{number, text});
    }

    template <typename Context> auto transcode(Context &context) const {
        ++ordinary_calls;
        return context(wrap_as_array{number, text});
    }
};

template <typename Context, typename Value>
    requires std::same_as<std::remove_cvref_t<Value>, explicitly_transcoded_record>
resumable<status_code> resumable_transcode(Context &context, Value &value) {
    ++value.resumable_calls;
    co_return co_await context(wrap_as_array{value.number, value.text});
}

} // namespace resumable_test
