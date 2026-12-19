#include "cbor_tags/cbor_resumable.h"
#include "cbor_tags/cbor_resumable_ring.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <span>
#include <stdexcept>
#include <vector>

namespace ct = cbor::tags;

// FNV-1a lets the receiver check the image without storing it.
constexpr std::uint32_t fnv1a_basis = 2'166'136'261U;
std::uint32_t fnv1a(std::uint32_t hash, std::span<const std::byte> bytes) {
    for (const auto byte : bytes) {
        hash = (hash ^ std::to_integer<std::uint32_t>(byte)) * 16'777'619U;
    }
    return hash;
}

// Simulate a synchronous transport that accepts at most five bytes at a time.
// Committed output can end inside a message. After cancellation the protocol
// must discard or resynchronize the stream before another message can start.
template <std::size_t Capacity>
std::size_t transfer(ct::output_ring<Capacity> &output, ct::input_ring<Capacity> &input) {
    std::size_t count{};
    {
        const auto send = output.committed_span();
        const auto receive = input.writable_span();
        count = std::min({send.size(), receive.size(), std::size_t{5}});
        std::copy_n(send.begin(), count, receive.begin());
    }

    if (count == 0)
        throw std::runtime_error("neither ring can make progress");

    // Both spans end before the rings change. With asynchronous I/O wait for
    // completion and use the actual transferred count here.
    input.commit_written(count);
    output.reclaim_prefix(count);
    return count;
}

/**
readings = [* uint]
image = bstr
*/
int main() try {
    constexpr std::size_t initial_offset = 100;
    constexpr std::size_t capacity = 11;
    ct::output_ring<capacity> output(initial_offset);
    ct::input_ring<capacity> input(initial_offset);
    auto encoder = ct::make_resumable_encoder(output);
    auto decoder = ct::make_resumable_decoder(input);

    // Every ordinary retry must fit in the ring. Here each integer fits, even
    // though the complete array and image are much larger than either ring.
    const std::vector<std::uint32_t> sent{0, 1, 23, 24, 255, 256, 65'535, 65'536, 1'000'000, 23, 24,
        255, 256, 65'535, 65'536, 1'000'000, 255, 256, 65'535, 65'536, 1'000'000};
    std::vector<std::byte> image(1'000);
    for (std::size_t index = 0; index < image.size(); ++index) {
        image[index] = static_cast<std::byte>(index * 7);
    }

    // Each piece points into the input ring and is valid only during the call.
    std::vector<std::uint32_t> received;
    std::uint32_t image_hash = fnv1a_basis;
    std::size_t image_pieces{};
    auto encoding = encoder(sent, image);
    auto decoding = decoder(received, ct::as_bstr_sink([&](std::span<const std::byte> piece) {
        assert(piece.size() <= capacity);
        image_hash = fnv1a(image_hash, piece);
        ++image_pieces;
    }));

    // Resume only after admitting bytes or making room. The input retains any
    // partial integer, and the output retains any unsent committed suffix.
    std::size_t transferred{};
    while (!decoding.done()) {
        transferred += transfer(output, input);

        decoding.resume();
        input.reclaim(input.committed_position());
        if (!encoding.done())
            encoding.resume();
    }

    assert(encoding.done());
    assert(encoding.result() && *encoding.result() == transferred);
    assert(decoding.result() && *decoding.result() == transferred);
    assert(output.committed_position().offset() == initial_offset + transferred);
    assert(input.committed_position().offset() == initial_offset + transferred);
    assert(output.size() == 0 && input.size() == 0);
    assert(received == sent);
    assert(image_hash == fnv1a(fnv1a_basis, image));
    assert(image_pieces > 1);

    // Unlike a sink, a decoded view needs its whole item at once. A full ring
    // with no possible progress ends the operation with capacity_exceeded.
    ct::output_ring<capacity> view_output;
    auto sending = ct::make_resumable_encoder(view_output);
    ct::input_ring<capacity> view_input;
    auto view_decoder = ct::make_resumable_decoder(view_input);
    decltype(view_decoder)::bstr_view_t image_view;
    auto viewing = view_decoder(image_view);
    auto send_image = sending(image);
    while (!viewing.done()) {
        transfer(view_output, view_input);
        viewing.resume();
        send_image.resume();
    }
    assert(!viewing.result());
    assert(viewing.result().error() == ct::status_code::capacity_exceeded);
    send_image.cancel();

    std::cout << "encoded and decoded " << transferred << " bytes through " << capacity
              << "-byte rings\n";
    return 0;
} catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
}
