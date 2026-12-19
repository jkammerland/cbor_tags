#include <cbor_tags/cbor_resumable.h>
#include <cstdint>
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

#if defined(CBOR_RETRY_STATIC_ENCODE)
    static void encode(const rectangle &) {}
#else
    void encode(const rectangle &value) { static_cast<Self &>(*this).encode(value.side); }
#endif

#if defined(CBOR_RETRY_RVALUE_INFO)
    // The core passes a named additional-information byte, never a temporary.
    using info_type = std::byte &&;
#else
    using info_type = std::byte;
#endif
    status_code decode(rectangle &value, major_type major, info_type info) {
        return static_cast<Self &>(*this).decode(value.side, major, info);
    }
};

namespace cbor::tags {

#if defined(CBOR_RETRY_WEAK_ENCODE) || defined(CBOR_RETRY_CORE_CONVERSION) || defined(CBOR_RETRY_WEAK_DECODE)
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

#if defined(CBOR_RETRY_WEAK_ENCODE) || defined(CBOR_RETRY_CORE_CONVERSION)
    auto encoder   = make_resumable_encoder<wide, narrow>(bytes);
    auto operation = encoder(source);
    return operation.done() ? 0 : 1;
#elif defined(CBOR_RETRY_WEAK_DECODE) || defined(CBOR_RETRY_STATIC_DIRECT) || defined(CBOR_RETRY_RVALUE_INFO)
    square value{0};
    auto   decoder   = make_resumable_decoder<narrow, wide>(bytes);
    auto   operation = decoder(value);
    return operation.done() ? 0 : 1;
#else
    for (std::size_t split = 0; split <= bytes.size(); ++split) {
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
