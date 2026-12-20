#include <cbor_tags/cbor_resumable.h>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

using namespace cbor::tags;

struct shape {
    explicit shape(unsigned length) : side(length) {}
    unsigned side;
};

struct rectangle : shape {
    using shape::shape;
};

struct square : rectangle {
    using rectangle::rectangle;
#if defined(CBOR_RETRY_CORE_CONVERSION)
    operator bool() const { return side != 0; }
#endif
};

// The two conversions are viable, but the nearer base must win in both directions.
template <typename Self> struct wide : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

#if defined(CBOR_RETRY_STATIC_DIRECT)
    static status_code decode(square &) { return status_code::incomplete; }
#endif

    void        encode(const shape &) { static_cast<Self &>(*this).encode(0U); }
    status_code decode(shape &, major_type, std::byte) { return status_code::error; }
};

template <typename Self> struct narrow : codec::base<Self> {
    using codec::base<Self>::decode;
    using codec::base<Self>::encode;

#if defined(CBOR_RETRY_STATIC_ENCODE) || defined(CBOR_RETRY_STATIC_WINNER_ENCODE)
    static void encode(const rectangle &) {}
#elif defined(CBOR_RETRY_WEAK_TEMPORARY)
    // Only the const lvalue would select the declared wide codec.
    void encode(rectangle &&value) { static_cast<Self &>(*this).encode(value.side); }
#else
    void encode(const rectangle &value) { static_cast<Self &>(*this).encode(value.side); }
#endif

#if defined(CBOR_RETRY_RVALUE_INFO)
    // The core passes a named additional-information byte, never a temporary.
    using info_type = std::byte &&;
#else
    using info_type = std::byte;
#endif
#if defined(CBOR_RETRY_STATIC_WINNER_DECODE)
    static status_code decode(rectangle &, major_type, info_type) { return status_code::incomplete; }
#else
    status_code decode(rectangle &value, major_type major, info_type info) {
        return static_cast<Self &>(*this).decode(value.side, major, info);
    }
#endif
};

// A direct call passes a const header. An optional has already read its
// child's header and passes local copies, selecting the mutable overload.
template <typename Self> struct header_choice : codec::decoder_base<Self> {
    using codec::decoder_base<Self>::decode;

    status_code decode(unsigned &value, major_type &major, std::byte &info) {
        std::uint64_t number{};
        const auto    status = static_cast<Self &>(*this).decode(number, major, info);
        if (status == status_code::success)
            value = static_cast<unsigned>(number);
        return status;
    }

    status_code decode(unsigned &, const major_type &, const std::byte &) { return status_code::error; }
};

namespace cbor::tags {

template <typename Self> struct resumable_retry_traits<unsigned, header_choice<Self>> {
    static constexpr bool decode = true;
};

#if defined(CBOR_RETRY_WEAK_ENCODE) || defined(CBOR_RETRY_CORE_CONVERSION) || defined(CBOR_RETRY_WEAK_DECODE) ||                           \
    defined(CBOR_RETRY_WEAK_TEMPORARY)
template <typename Self> struct resumable_retry_traits<square, wide<Self>> {
    static constexpr bool encode = true;
    static constexpr bool decode = true;
};
#else
template <typename Self> struct resumable_retry_traits<square, narrow<Self>> {
    static constexpr bool encode = true;
    static constexpr bool decode = true;
};
#endif

} // namespace cbor::tags

int main() {
    const square           source{1000};
    std::vector<std::byte> bytes;
    if (!make_encoder(bytes)(source.side))
        return 1;

#if defined(CBOR_RETRY_WEAK_TEMPORARY)
    auto encoder   = make_resumable_encoder<wide, narrow>(bytes);
    auto operation = encoder(square{1000});
    return operation.done() ? 0 : 1;
#elif defined(CBOR_RETRY_WEAK_ENCODE) || defined(CBOR_RETRY_CORE_CONVERSION) || defined(CBOR_RETRY_STATIC_WINNER_ENCODE)
    auto encoder   = make_resumable_encoder<wide, narrow>(bytes);
    auto operation = encoder(source);
    return operation.done() ? 0 : 1;
#elif defined(CBOR_RETRY_WEAK_DECODE) || defined(CBOR_RETRY_STATIC_DIRECT) || defined(CBOR_RETRY_RVALUE_INFO) ||                           \
    defined(CBOR_RETRY_STATIC_WINNER_DECODE)
    square value{0};
    auto   decoder   = make_resumable_decoder<narrow, wide>(bytes);
    auto   operation = decoder(value);
    return operation.done() ? 0 : 1;
#else
    std::optional<unsigned> expected_value;
    if (!make_decoder<header_choice>(bytes)(expected_value) || expected_value != source.side)
        return 6;

    for (std::size_t split = 0; split <= bytes.size(); ++split) {
        std::vector<std::byte>  prefix(bytes.begin(), bytes.begin() + split);
        std::optional<unsigned> received;
        auto                    factory   = make_resumable_decoder<header_choice>(prefix);
        auto                    operation = factory(received);
        if (split != bytes.size()) {
            if (operation.done())
                return 7;
            prefix.insert(prefix.end(), bytes.begin() + split, bytes.end());
            operation.resume();
        }
        if (!operation.done() || !operation.result() || received != expected_value)
            return 8;

        std::vector<std::byte>            output(bytes.size());
        std::vector<std::span<std::byte>> parts{std::span{output}.first(split)};
        auto                              encoder = make_resumable_encoder<wide, narrow>(parts);
        auto                              writing = encoder(source);
        if (split != bytes.size()) {
            if (writing.done())
                return 2;
            parts.push_back(std::span{output}.subspan(split));
            writing.resume();
        }
        if (!writing.done() || !writing.result() || output != bytes)
            return 3;

        square                                  destination{0};
        std::vector<std::span<const std::byte>> input{std::span{bytes}.first(split)};
        auto                                    decoder = make_resumable_decoder<narrow, wide>(input);
        auto                                    reading = decoder(destination);
        if (split != bytes.size()) {
            if (reading.done())
                return 4;
            input.push_back(std::span{bytes}.subspan(split));
            reading.resume();
        }
        if (!reading.done() || !reading.result() || destination.side != source.side)
            return 5;
    }
#endif
}
