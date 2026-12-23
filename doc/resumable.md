# Resumable encoding and decoding

The encoder and decoder (`make_encoder`, `make_decoder`) process the requested
items within one call. Running out of input or output space ends that call. Use a resumable
operation to wait for more storage and continue where it stopped. This guide
calls the encoder and decoder that `make_encoder` and `make_decoder` return
*ordinary*, and the ones from `make_resumable_encoder` and
`make_resumable_decoder` *resumable*.

Include `<cbor_tags/cbor_resumable.h>`, bind caller-owned storage once, then add
more input or output space and call argument-free `resume()`. Operation creation
runs eagerly; `resume()` reports `need_input`, `need_output`, or `done`, and
`done()` checks for the last without resuming. A done operation has a result:
`result()` tells success from a terminal error. Calling `result()` earlier
throws `std::logic_error`.

## Decode incoming chunks

```cpp
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cassert>
#include <cstddef>
#include <deque>
#include <span>
#include <string>
#include <vector>

namespace ct = cbor::tags;

int main() {
    // This vector owns the bytes borrowed by both incoming chunks.
    std::vector<std::byte> wire;
    const std::string sent = "ready";
    auto encoder = ct::make_encoder(wire);
    const auto encode_result = encoder(sent);
    assert(encode_result);

    std::deque<std::span<const std::byte>> input;
    auto decoder = ct::make_resumable_decoder(input);
    std::string received;
    auto operation = decoder(received);

    input.push_back(std::span<const std::byte>{wire}.first(2));
    const auto pending = operation.resume();
    assert(pending == ct::resume_state::need_input);

    input.push_back(std::span<const std::byte>{wire}.subspan(2));
    const auto completed = operation.resume();
    assert(completed == ct::resume_state::done);
    const auto result = operation.result();
    assert(result);
    assert(*result == wire.size());
    assert(received == sent);
}
```

Keep the chunks and their owners alive, and append without removing
or changing the retained prefix. The default adapter does not support
`pop_front()` reclamation. For bounded reuse, use an
[input ring](#reuse-fixed-storage-with-rings).

A flat `vector<byte>` or `deque<byte>` can instead receive appended bytes
directly. Typed decoding finishes once the requested values are complete; until
then, running out of input means waiting for more. If the rest of an item will
never come, [cancel](#await-completion-or-cancel) the operation. See the
[record example](../examples/40_resumable.cpp).

### Resume between fields

An ordinary custom decoder that appends two strings can append the first
twice when the second arrives late. A resumable hook keeps the first field
and continues inside the second. For a CBOR array of two strings, define
the hook in the same namespace as the type.

```cpp
struct contact {
    std::string name;
    std::string city;
};

template <class Decoder>
cbor::tags::resumable<cbor::tags::status_code>
resumable_decode(Decoder &decoder, contact &value) {
    co_return co_await decoder(cbor::tags::wrap_as_array{value.name, value.city});
}
```

See [Compose custom codecs](#compose-custom-codecs) for a complete program
and the conditions for retrying an ordinary customization.

## Encode to a growable container

A `vector<byte>` or `deque<byte>` grows through ordinary append. No writable
chunks are needed, and encoding completes immediately when storage can grow.

```cpp
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cassert>
#include <cstddef>
#include <deque>
#include <string>

namespace ct = cbor::tags;

int main() {
    std::deque<std::byte> output;
    auto encoder = ct::make_resumable_encoder(output);
    const std::string sent = "ready";
    auto operation = encoder(sent);
    assert(operation.done());
    assert(operation.result());

    auto decoder = ct::make_decoder(output);
    std::string received;
    const auto decode_result = decoder(received);
    assert(decode_result);
    assert(received == sent);
}
```

Encoding appends after the contents the container had when the encoder or
output buffer was bound to it. Bytes the application adds after that count as
room, and the next write replaces them. Put bytes of your own, such as a frame
header, into the container before binding the encoder.

## Expose bounded output capacity

Fixed storage and writable chunks suspend when capacity runs out. The caller
exposes more constructed bytes in the bound container, then resumes encoding:

```cpp
#include <cbor_tags/cbor_decoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <array>
#include <cassert>
#include <cstddef>
#include <deque>
#include <span>
#include <string>

namespace ct = cbor::tags;

int main() {
    // One owner supplies both writable chunks; unused capacity is never read.
    std::array<std::byte, 64> storage;
    std::deque<std::span<std::byte>> output;
    auto encoder = ct::make_resumable_encoder(output);
    const std::string sent = "ready for transport";
    auto operation = encoder(sent);

    output.push_back(std::span{storage}.first(4));
    const auto pending = operation.resume();
    assert(pending == ct::resume_state::need_output);

    output.push_back(std::span{storage}.subspan(4));
    const auto completed = operation.resume();
    assert(completed == ct::resume_state::done);
    const auto result = operation.result();
    assert(result);

    const auto committed =
        std::span<const std::byte>{storage}.first(operation.committed_bytes());
    auto decoder = ct::make_decoder(committed);
    std::string received;
    const auto decode_result = decoder(received);
    assert(decode_result);
    assert(received == sent);
}
```

Publish only the increase in `committed_bytes()` since the last publication.
The count starts at zero for each operation, even when the buffer already
contains a prefix. If successive counts are 2 and 5, publish two bytes and
then three more. Tentative writes stay private.

If no more room will come, cancel the operation. The default chunks stay
append-only after publication. An [output ring](#reuse-fixed-storage-with-rings)
can reclaim storage after publication.

See the [bounded encoding example](../examples/41_resumable_encoding.cpp) for
a complete program that exposes writable chunks in two steps.

## Reuse fixed storage with rings

[Example 46](../examples/46_resumable_ring.cpp) sends an array and a 1,000-byte
image through two 11-byte rings. The receiver hashes the image as pieces
arrive. Committed bytes can end inside a message. Cancellation preserves
committed progress and leaves resynchronization to the application protocol.

Include `<cbor_tags/cbor_resumable_ring.h>` alongside
`<cbor_tags/cbor_resumable.h>`. Bind an `input_ring<N>` directly to
`make_resumable_decoder` or an `output_ring<N>` to `make_resumable_encoder`.
Each ring stores `N` bytes in place and has a fixed address. Use a positive
`N`. The ring's `size()` counts retained bytes, including tentative output.
Its `writable_size()` counts free bytes across any wrap.

- **Input.** `append(bytes)` copies as much as fits and returns the admitted
  count. Keep the rest for the next refill. For direct I/O, fill
  `writable_span()` and call `commit_written(count)` with the actual number
  received, including zero. The span stops at the physical wrap. Finish that
  write before changing the ring. Resume the decoder after admitting bytes.
- **Output.** `committed_span()` lends the first contiguous run of committed
  output. After a synchronous short write, call `reclaim_prefix(count)` with
  the number accepted. The next span starts at the unsent suffix. Resume the
  encoder after freeing space and drain the final committed bytes even when
  encoding has finished.
- **Outstanding writes.** Keep a separate publication cursor starting at
  `output.begin()`. Queue bytes from `output.committed_span(cursor)` and
  advance the cursor by the count queued. Each span stops at the physical
  wrap or at `committed_position()`. Reclaim only a consecutive prefix whose
  I/O has completed.

On either ring, `reclaim(position)` releases the bytes before `position`.
Choose a position from `begin()` through `committed_position()` inclusive.
Wait for all views, borrows and pending I/O on those bytes to finish first.
With owning destinations, call `input.reclaim(input.committed_position())`
after each drive to preserve just the uncommitted input needed for a retry
and any unread tail.

Positions keep their absolute byte offset across wraps. The optional constructor
argument sets the initial offset, which defaults to zero. Construction and
reclamation throw `std::length_error` if the new starting offset plus `N`
would overflow `std::size_t`. An invalid reclamation boundary, publication
cursor or direct write count throws `std::out_of_range`.

### Choose a capacity

Each ordinary retry must fit in the retained capacity in both directions.
For built-in types allow one CBOR head, at most 9 bytes. String payloads
pass through in pieces. Arrays and maps advance one element or entry at a time.
`codec::typed_array` arrays and ranges need up to 18 bytes for their tag
and byte-string heads together, and take each element whole. A
[decoded view](#borrow-decoded-strings-and-items), typed-array views included,
or a value with a [retry declaration](#retry-declarations) needs its
whole item. Use a resumable hook or a [sink](#stream-decoded-data-to-callbacks)
for larger values.

While committed bytes occupy space, the operation can wait for reclamation.
If the retry still cannot fit with all that space available, the operation
ends with `status_code::capacity_exceeded`.

## Keep owners alive

Declare storage, any explicit source or output buffer, the resumable encoder or
decoder, values, operation, and waiter in that order so reverse destruction
releases borrowers first. An encoder or decoder bound directly to storage owns
its adapter, is immovable, and starts operations only as an lvalue; destroy each
operation before starting another on the same storage, even after completion.
`decltype(decoder)::operation` names the operation type, for example to keep the
current one in a `std::optional`; `reset()` it before starting the next.

Successive operations retain the committed stream position and buffered tail.
A failed or cancelled operation keeps what it committed, which can end inside an
item: the input position can point into a string payload or between array
elements, and the output can end with part of an item. Discard that input or
output instead of starting another operation on it.

Use `make_input_source(storage)` or `make_output_buffer(storage)` when the
source or output buffer must outlive one encoder or decoder, or share its
position between operation kinds. Encoders and decoders borrow them. Validators
and generators require a source.

Default adapters support flat and nested byte ranges, including owning inner
containers and borrowed spans. Input may bind through a const reference to the
storage while a producer appends through a mutable reference. Output requires
writable bytes. Between resumptions, append chunks or grow the last inner range
while preserving earlier contents and order:

- Indexable storage may reallocate; positions are logical indexes. Node-based
  storage must preserve element iterators, including inner iterators when an
  outer container relocates owning ranges.
- Final-range growth needs a sized range or a changed end boundary. Unsized
  ranges must preserve their previously observed end iterator; an unchanged end
  sentinel cannot expose growth without a custom source or output buffer.
- Shrinking, replacing earlier ranges, or removing chunks violates the adapter's
  preconditions. Debug assertions check locally detectable violations; malformed
  CBOR and an already-acquired source or output buffer remain checked errors.

Mutation and codec driving are serialized. Repeated `resume()` without new
input or output space is safe, but the producer should wait for a storage change
to avoid busy-looping. A [bounded ring](#choose-a-capacity) can report a
terminal error if the operation cannot make progress even after reclamation.

Decode into storage other than the input. A text or byte string destination
whose bytes are the decoder's input ends the operation with
`status_code::input_output_aliasing`, as with an ordinary decoder; see
[unchecked input/output aliasing](options.md#unchecked-inputoutput-aliasing).
For input in several pieces the check covers the piece being read. Keeping the
destination apart from the other pieces is up to the caller.

## Allocate operation state and coroutine frames

An operation that has to wait keeps its progress in coroutine frames, which
normally come from the heap. `start_with_resource` takes that memory from a
`std::pmr::memory_resource` instead. This decodes readings from a stream with
8 KiB for the whole operation:

```cpp
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/cbor_resumable_ring.h>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <vector>

struct reading {
    std::uint32_t sensor{};
    double        value{};
};

class reading_stream {
    alignas(std::max_align_t) std::byte memory_[8192];
    std::pmr::monotonic_buffer_resource storage_{memory_, sizeof(memory_), std::pmr::null_memory_resource()};
    std::pmr::unsynchronized_pool_resource pool_{{.max_blocks_per_chunk = 4, .largest_required_pool_block = 1024}, &storage_};

    cbor::tags::input_ring<256>                              input_;
    decltype(cbor::tags::make_resumable_decoder(input_))     decoder_{cbor::tags::make_resumable_decoder(input_)};
    decltype(decoder_)::resource_operation                   operation_;

  public:
    explicit reading_stream(std::vector<reading> &readings) : operation_(decoder_.start_with_resource(pool_, readings)) {}

    cbor::tags::resume_state receive(std::span<const std::byte> packet) {
        while (!packet.empty() && !operation_.done()) {
            packet = packet.subspan(input_.append(packet));
            operation_.resume();
            input_.reclaim(input_.committed_position());
        }
        return operation_.done() ? cbor::tags::resume_state::done : cbor::tags::resume_state::need_input;
    }

    auto result() const { return operation_.result(); }
};
```

The pool matters here. Frames come and go as values complete, and a pool reuses
their memory. A `monotonic_buffer_resource` on its own never does, so a long
message runs out no matter how little is in use at once. That includes complete
messages, since the elements of a container of strings or structs take a frame
each. It is enough for a few numbers:

```cpp
auto read_sequence(std::span<const std::byte> wire, std::uint32_t &sequence) {
    std::byte storage[4096];
    std::pmr::monotonic_buffer_resource arena{storage, sizeof(storage), std::pmr::null_memory_resource()};
    auto decoder = cbor::tags::make_resumable_decoder(wire);
    auto operation = decoder.start_with_resource(arena, sequence);
    if (!operation.done())
        operation.cancel(); // no more input will come
    return operation.result();
}
```

How much memory an operation needs depends on the compiler, the codecs and the
nesting depth, so measure it with the messages you expect. Handle both ways of
running out: `start_with_resource` throws `std::bad_alloc` and releases the
adapter when the operation itself does not fit, and an operation that has
started ends with `status_code::out_of_memory`.

Encoders take the same call. `make_resumable_validator(source, resource, count,
options)` and `make_resumable_generator<T>(source, resource)` take the resource
as an argument. `decltype(decoder)::resource_operation` names the operation type,
which differs from `decltype(decoder)::operation`.

The operation borrows the resource. Keep it alive until the operation is
destroyed, also after a move, completion or cancellation. A generator keeps its
last operation until the next `next()` call. Serialize access to a resource
that other threads use.

A coroutine gets its frame from the resource when it takes the operation's
encoder or decoder as an argument, or when it is a member of an installed codec
template. Other helper coroutines use the heap, also ones that a codec inherits
from a base with more template parameters. Pass the encoder or decoder along:

```cpp
template <typename Decoder>
cbor::tags::resumable<cbor::tags::status_code> read_limits(Decoder &decoder, limits &value) {
    co_return co_await decoder(value.low, value.high);
}
```

The resource covers the operation, not what it decodes into. Containers use
their own allocator and can share the resource through `std::pmr` types.
Descriptors that you add to a list of chunks are yours as well.

On compilers that request aligned coroutine frames, such as Clang with
`-fcoro-aligned-allocation`, over-aligned values may live across a wait. Other
compilers only guarantee the default alignment of `new`.

`start_with_resource` and the resource overloads need `std::pmr`, which libc++
does not offer when targeting systems before macOS 14 or iOS 17.

## Borrow decoded strings and items

A resumable decoder can return views into its input instead of copying. Name
the view types through the decoder, as with an ordinary decoder over
non-contiguous input ([borrowed decode views](experimental_ranges.md#borrowed-decode-views)):

```cpp
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cassert>
#include <cstddef>
#include <iterator>
#include <string>
#include <vector>

namespace ct = cbor::tags;

int main() {
    std::vector<std::byte> wire;
    auto encoder = ct::make_encoder(wire);
    const auto encode_result = encoder(std::string{"station"}, std::vector<int>{1, 2, 3});
    assert(encode_result);

    std::vector<std::byte> input;
    auto decoder = ct::make_resumable_decoder(input);
    decltype(decoder)::tstr_view_t name;
    decltype(decoder)::encoded_array_view values;
    {
        auto operation = decoder(name, values);
        input.insert(input.end(), wire.begin(), wire.end());
        operation.resume();
        assert(operation.result());
    }

    input.reserve(input.capacity() * 2); // The views survive reallocation.
    assert(std::string(name) == "station");
    assert(std::ranges::distance(values.bytes()) == 4); // 83 01 02 03
}
```

The decoder provides `tstr_view_t`, `bstr_view_t`, `encoded_item_view`,
`encoded_array_view`, and `encoded_map_view`. They point into the source, not
the operation, so they outlive the operation, and with the default adapters
they survive reallocation of the bound storage. Keep the source or the
storage-bound decoder alive, and don't reclaim the bytes while a view uses them.

`std::string_view` and `std::span<const std::byte>` can't be decoded resumably.
They need contiguous input and resumable sources are never contiguous, so the
operation fails with `status_code::contiguous_view_on_non_contiguous_data` as
soon as the string header arrives.

The built-in decoder scans an encoded item, array, or map incrementally.
If input runs out, it keeps its position, open containers, and any partial
header or payload. Feeding one byte at a time takes linear scanning work
in the item's size. Larger input chunks reduce the number of calls to
`resume()`.

The scanner calls tag observers as each tag header completes. Once they
accept a tag, waiting for its payload does not repeat the notification.
If an observer returns `status_code::incomplete`, the scanner retries
that tag's observers on the next resume. Any other error stops the scan
without assigning the view or committing its bytes.

The decoder assigns the view and commits its bytes only when the item is
complete. Keep the entire string or encoded item in retained storage until
then and for as long as you use the view. If the item might exceed a bounded
buffer, use a [sink](#stream-decoded-data-to-callbacks) to process strings,
arrays, or maps in pieces.

## Stream decoded data to callbacks

A sink decodes into a callback instead of a destination. String payloads reach
the callback in pieces as input arrives, and arrays and maps reach it one
element or entry at a time, so nothing has to hold the whole value:

| Function | Callback arguments |
| --- | --- |
| `as_bstr_sink(f)` | `std::span<const std::byte>`, one call per piece |
| `as_tstr_sink(f)` | `std::string_view`, one call per piece |
| `as_array_sink<T>(f)` | `T&&`, one call per element |
| `as_map_sink<K, V>(f)` | `K&&, V&&`, one call per entry |

```cpp
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <span>
#include <vector>

namespace ct = cbor::tags;

int main() {
    std::vector<std::byte> wire;
    const std::vector<std::byte> image(5'000, std::byte{0x2a});
    const std::vector<std::uint32_t> readings{3, 5, 8};
    auto encoder = ct::make_encoder(wire);
    const auto encode_result = encoder(image, readings);
    assert(encode_result);

    std::deque<std::span<const std::byte>> input;
    auto decoder = ct::make_resumable_decoder(input);
    std::size_t image_size{};
    std::uint64_t total{};
    auto operation = decoder(
        ct::as_bstr_sink([&](std::span<const std::byte> piece) {
            image_size += piece.size();
            return image_size <= 1'000'000 ? ct::status_code::success : ct::status_code::size_limit_exceeded;
        }),
        ct::as_array_sink<std::uint32_t>([&](std::uint32_t reading) { total += reading; }));

    // Each chunk reaches the image sink before the next one arrives
    for (std::size_t offset = 0; offset < wire.size(); offset += 1'000) {
        input.push_back(std::span<const std::byte>{wire}.subspan(offset, std::min<std::size_t>(1'000, wire.size() - offset)));
        operation.resume();
    }
    assert(operation.result());
    assert(image_size == image.size());
    assert(total == 16);
}
```

The callback returns `void` or `status_code`. Any status other than
`status_code::success` stops the decode with that status. Both decoders map
`std::bad_alloc` and `std::length_error` to `status_code::out_of_memory` and
other exceptions to `status_code::error`. Sinks take no `as_bounded_size`
limits, so check sizes in the callback as above.

A piece is only valid during the call. Where pieces split depends on the
input's storage, so they needn't match the chunks of an indefinite-length
string, and a text piece can end inside a UTF-8 sequence. Empty strings and
chunks make no call.

A piece points into the source when the source lends
[windows](#implement-a-reclaiming-source-or-output-buffer), otherwise into a
copy. Either way it's committed once the callback accepts it, so bounded storage
only has to fit the string's head. The
[ring example](../examples/46_resumable_ring.cpp) passes a byte string many
times larger than its ring this way.

The functions return `bstr_sink<F>`, `tstr_sink<F>`, `array_sink<T, F>`, and
`map_sink<K, V, F>`. A record field can be a sink too, so one field streams
while the others decode as usual. Ordinary decoders accept sinks as well, and
contiguous input passes a definite byte string as a single piece.

## Await completion or cancel

```cpp
#include "resumable_consumer.h" // Example-only owner from examples/.
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cassert>
#include <cstddef>
#include <deque>
#include <span>
#include <vector>

namespace ct = cbor::tags;

template <class Operation>
example::consumer observe_cancellation(Operation &operation, std::size_t &notifications) {
    const auto result = co_await operation;
    ++notifications;
    co_return !result && result.error() == ct::status_code::cancelled;
}

int main() {
    std::vector<std::byte> wire;
    auto encoder = ct::make_encoder(wire);
    const auto encode_result = encoder(7, 1000);
    assert(encode_result);

    std::deque<std::span<const std::byte>> input;
    auto decoder = ct::make_resumable_decoder(input);
    int first{}, second{};
    std::size_t notifications{};
    {
        auto operation = decoder(first, second);
        auto waiter = observe_cancellation(operation, notifications);

        input.push_back(std::span<const std::byte>{wire}.first(wire.size() - 1));
        const auto pending = operation.resume();
        assert(pending == ct::resume_state::need_input);
        assert(first == 7);
        const auto committed = operation.committed_bytes();

        operation.cancel();
        assert(waiter.succeeded()); // The example waiter observed cancellation.
        assert(notifications == 1);
        assert(operation.committed_bytes() == committed);
    } // This input stays discarded after the cancel.
}
```

`co_await operation` observes completion while a producer supplies storage and
calls `resume()`. Only one waiter can be pending per operation. Registering a
second throws `std::logic_error`. Completion and cancellation resume the waiter
inline on the thread driving the operation. Serialize access to the operation
and its storage, including waiter registration and destruction. See the
[coroutine example](../examples/43_resumable_coroutine.cpp) and its
[example-only owner](../examples/resumable_consumer.h).

Cancellation destroys suspended frames and wakes the waiter with
`status_code::cancelled`, preserving committed fields or elements within a
larger item. It discards tentative output without undoing published I/O,
destination changes, or application effects; I/O cancellation is independent.
The source or output buffer stays acquired until operation destruction, and
repeated `cancel()` or `resume()` calls stay terminal. Discard the input or
output afterwards, as after a failure (see [keep owners alive](#keep-owners-alive)).

Declare the waiter last so that destroying it detaches its continuation.
Destroying a pending operation cancels it, so a waiter that outlives it wakes
with `status_code::cancelled`. Moving an operation preserves its waiter.

When `current = std::move(next)` replaces a pending operation, its waiter
receives `status_code::cancelled` from `co_await`. By then `current` owns the
replacement. The waiter may move or destroy it inline. Do not access
`current` afterwards unless its lifetime is assured. Destructive reentrancy
from a running codec is unsupported.

## Read a sequence or validate input

`make_resumable_generator<T>(source)` retains a current value and operation.
Call `next()` before driving, copy `value()` before requesting the next item,
and keep one outstanding request. Each successful request must consume input.
The generator rejects built-in groups that consume zero bytes, such as an
empty untagged record. A custom decoder must read an item on success.

A call to `generator.resume()` returns `done` for the request it just completed.
Its waiter may already have called `next()` inline and be waiting for another
item. The [generator example](../examples/44_resumable_generator.cpp) checks
the consumer to see when the whole sequence has finished.

`make_resumable_validator(source)` checks one item without constructing values;
a numeric second argument selects a fixed item count. The third argument accepts
`validation_options`, whose default depth limit is 64; see the
[validation example](../examples/42_resumable_validation.cpp).

Validation checks CBOR structure and UTF-8, not an application schema.
Indefinite text chunks must each contain complete UTF-8 sequences.

A sequence has no end marker. After the transport ends, requesting another
item still waits for input. Check that none of that item arrived, then cancel
the wait:

```cpp
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cassert>
#include <cstddef>
#include <ranges>
#include <vector>

namespace ct = cbor::tags;

int main() {
    std::vector<std::byte> input;
    auto encoder = ct::make_encoder(input);
    const auto encode_result = encoder(7, 1000);
    assert(encode_result);

    auto source = ct::make_input_source(input);
    auto items = ct::make_resumable_generator<int>(source);

    auto &first = items.next();
    assert(first.done());
    assert(first.result());
    assert(items.value() == 7);

    auto &second = items.next();
    assert(second.done());
    assert(second.result());
    assert(items.value() == 1000);

    // The transport has ended after two complete items.
    auto &next = items.next();
    assert(!next.done());
    const bool clean_end = next.committed_bytes() == 0 &&
                           std::ranges::empty(next.remaining_input());
    assert(clean_end);
    next.cancel();
}
```

If the last item was cut off, `clean_end` is false: the operation has either
committed a prefix or retained bytes that still need decoding. Report truncated
input and discard the unfinished item. One-item validators use the same check.
The [generator example](../examples/44_resumable_generator.cpp) shows a consumer
loop with a producer that delivers more input before ending the sequence.

## Compose custom codecs

```cpp
#include <cbor_tags/cbor_resumable.h>
#include <cassert>
#include <cstddef>
#include <string>
#include <vector>

namespace ct = cbor::tags;

struct message {
    std::string name;
    std::vector<int> values;
};

template <class Decoder>
ct::resumable<ct::status_code> resumable_decode(Decoder &decoder, message &value) {
    co_return co_await decoder(ct::wrap_as_array{value.name, value.values});
}

template <class Encoder>
ct::resumable<ct::status_code> resumable_encode(Encoder &encoder, const message &value) {
    co_return co_await encoder(ct::wrap_as_array{value.name, value.values});
}

int main() {
    std::vector<std::byte> wire;
    auto encoder = ct::make_resumable_encoder(wire);
    const message sent{"station", {1, 24, 1000}};
    auto encoding = encoder(sent);
    assert(encoding.done());
    assert(encoding.result());

    std::vector<std::byte> input;
    auto decoder = ct::make_resumable_decoder(input);
    message received;
    auto decoding = decoder(received);
    input.insert(input.end(), wire.begin(), wire.end());
    const auto completed = decoding.resume();
    assert(completed == ct::resume_state::done);
    assert(decoding.result());
    assert(received.name == sent.name);
    assert(received.values == sent.values);
}
```

Inside a hook, `co_await decoder(fields...)` or `co_await encoder(fields...)`
retains progress in those fields across input or output deliveries. A hook must
wait only through these calls or [`retry(value)`](#delegate-to-a-codec). The
operation does not track any other wait: `resume()` would still report
`need_input` or `need_output`, and cancelling or destroying the operation
destroys the hook under a continuation held elsewhere. Perform unrelated
asynchronous work between calls to `resume()`.

Member, ADL, and mixin `encode`/`decode` customizations need a resumable hook or
an explicit [retry declaration](#retry-declarations). Library codecs follow the
same rule:

| Combination | Contract |
| --- | --- |
| Core values, containers, and reflected records, including `as_named_map` | Structural progress resumes at completed headers, fields, map entries, and elements. |
| Member, ADL, or mixin resumable hooks | The hook retains progress and owns its effects. Hooks take precedence over ordinary customizations. |
| Ordinary customizations | Require a declaration for each applicable customization and direction. |
| `codec::typed_array` | Owning arrays and `as_typed_array(...)` ranges have native hooks in both directions. Typed-array views have a decode retry declaration. Both also work inside `as_bounded_size`. Other wrapper forms require a hook or retry declaration. |
| `codec::shared_ptr` | Rejected by resumable encoders and decoders. Graph scope updates require a state-preserving resumable implementation. Ordinary encoders and decoders support it. |
| [Sinks](#stream-decoded-data-to-callbacks) | String pieces reach the callback as they arrive and are committed once accepted. Elements and entries resume like container children. |

Structural decoding commits completed headers, fields, and elements.
Reservable destinations may allocate from validated lengths before payload
arrival; use `as_bounded_size<0, limit>(values)` or a bounded allocator to impose
application limits, with allocation failure reported as `out_of_memory`.

A value inside another value is handled by a call inside its parent's, so stack
use follows the nesting depth of the data. Each level takes more stack than it
does in an ordinary encoder or decoder. The input chooses that depth where the
destination is a recursive type, and for a validator up to its `max_depth`; see
[Recursive Decode Paths](decoder_resource_limits.md#recursive-decode-paths).

Changing transport chunk boundaries must preserve decoded values. Test custom
codecs at every input/output split relevant to their wire representation.

ADL, member, and codec-mixin hooks return exactly `resumable<status_code>`;
`resumable_transcode` is the symmetric alternative. A hook takes its value as
an lvalue. An encode hook takes it as `const`, and a member encode hook is a
`const` member, so a const value reaches the hook too. Explicit hooks take
precedence over ordinary codecs; see the
[custom hook example](../examples/45_resumable_custom_hook.cpp), which uses ADL
hooks. As members they read:

```cpp
struct message {
    std::uint32_t sequence{};
    std::string   text;

    template <typename Encoder>
    ct::resumable<ct::status_code> resumable_encode(Encoder& encoder) const {
        co_return co_await encoder(ct::wrap_as_array{sequence, text});
    }

    template <typename Decoder>
    ct::resumable<ct::status_code> resumable_decode(Decoder& decoder) {
        co_return co_await decoder(ct::wrap_as_array{sequence, text});
    }
};
```

Install mixins with `make_resumable_encoder<Codec...>` or
`make_resumable_decoder<Codec...>`, and select options with
`make_resumable_*_with_options<Options, Codec...>`. Member/ADL hooks follow the
automatic metadata-tag convention; mixin hooks own their complete wire shape.
Define a free hook for the value it processes or a base class it can bind to
directly. A converting overload can be bypassed in favor of structural encoding.

A mixin's resumable hook takes precedence over the type's member or ADL hook.
This matches the order that `make_encoder` and `make_decoder` use for installed
codecs. To override a type that has its own resumable hook, give the mixin a
matching `resumable_encode` or `resumable_decode` as well as the ordinary
overload. Otherwise the two modes would select different customizations.

Overloads from all installed mixins participate in normal C++ overload
resolution, independently of installation order. A matching `resumable_encode`
or `resumable_decode` takes precedence over `resumable_transcode`. Keep the
overload signatures and constraints consistent with the ordinary codecs so
both modes select the same behavior.

For example, an ordinary `encode(point&)` handles a mutable top-level point.
Use `encode(const point&)` for points in records and ordinary containers.
Explicit array ranges preserve mutable element references. The temporary in
`encoder(point{1, 2})` and generated elements from `std::views::iota` can
select an ordinary rvalue overload. A resumable hook always sees an lvalue.

Reflected records write tag metadata directly and notify tag observers.
The first element of a tagged tuple goes through `encode` like an explicit
tag argument. Records and tuples with multiple payload fields pass an
`as_array` temporary to `encode`. The explicit
`wrap_as_array` adapter writes its own header directly.

Derive a mixin that defines `encode` or `decode` from
`codec::encoder_base<Self>`, `codec::decoder_base<Self>`, or
`codec::base<Self>`, as [codec extensions](codec_extensions.md) describes.
The library rejects a mixin without the base when structural processing
would bypass its ordinary overload, for example on a string, container,
optional, variant, tuple, or reflected record.

The decoder's [entry points](codec_extensions.md#decoder-entry-points)
also determine which decode form runs when a resumable decoder retries a codec.

For example, an explicit `std::nullptr_t` destination can select a codec for
that type. When decoding `std::optional<int>`, the decoder consumes a null
marker directly and clears the optional. It also reads container lengths
and break markers directly. Codecs for header tokens such as `as_array_any`
apply when you request those tokens explicitly.

Each operation builds its own mixin objects, one for hooks and one for the
ordinary codec. A mixin's data members carry nothing from one to the other, or
from one operation to the next.

### Delegate to a codec

Use `retry(value)` when a resumable hook needs the ordinary codec for that same
type. Calling `decoder(value)` inside a hook for `value` would invoke the hook
again. `decoder.retry(value)` bypasses resumable hooks, tries the ordinary
`decode` overloads immediately, and waits and retries if the input is incomplete.

The [retry example](../examples/48_resumable_retry.cpp) decodes a double
through the ordinary codec and then checks that it is finite. If the hook
refuses infinity, the destination still holds it.

`retry(value)` keeps that call's input consumption or output writes tentative
until it succeeds. The complete input or output for a retry must fit retained
storage. A retry restores only the cursor. Changes to the destination, codec
members, allocations, callbacks, and external state persist across attempts.
Customizations therefore require the [retry declaration](#retry-declarations).

When a variant reads a tag, a codec mixin can select its own tag number.
A member or free hook receives the payload after the decoder matches the
declared tag. If a mixin waits for input before committing any bytes, the
decoder keeps its suspended call alive and tries later alternatives against
the same input. Once an alternative commits bytes, it owns the rest of the
item.

On a decoder, `retry(value)` accepts scalar values, tags, views, and declared
customizations that can restart safely. Built-in strings, containers, optionals,
variants, tuples, and records must use `decoder(value)` to retain their progress.

On an encoder, `retry(value)` also accepts composite values. Each attempt starts
at the beginning, so every range the built-in encoder traverses must model
`std::ranges::forward_range`. This includes nested array, map, text, and byte
ranges, even when their size is known.

For a single-pass source such as an input stream, delegate the child range to
`encoder(range)`. It retains the iterator while waiting for output space.
Keep the stream alive until the operation finishes.

```cpp
struct samples {
    std::istream &input;

    template <class Encoder>
    ct::resumable<ct::status_code> resumable_encode(Encoder &encoder) const {
        auto range = ct::as_array_range(std::ranges::istream_view<int>(input));
        co_return co_await encoder(range);
    }
};
```

### Typed arrays

With `codec::typed_array`, owning RFC 8746 arrays and `as_typed_array(...)`
ranges resume in both directions, with or without `as_bounded_size`. Decoding
follows the ordinary
[destination rules](rfc8746_typed_arrays.md#copied-and-borrowed-decode-forms)
and checks bounds and the destination size before it commits the header.
Headers and complete elements commit independently; the definite byte-string
payload may cross transport chunks, as in the
[typed-array example](../examples/47_resumable_typed_array.cpp).

Typed-array views are [decoded views](#borrow-decoded-strings-and-items). Name
them through the decoder:

```cpp
auto decoder = ct::make_resumable_decoder<ct::codec::typed_array>(input);
ct::rfc8746::typed_array_view_for<float, decltype(decoder)> samples;
auto operation = decoder(samples);
```

Use `typed_array_view_be_for` for big-endian views. The library declares their
ordinary decoding [retry-safe](#retry-declarations), with or without
`as_bounded_size`, so a view commits nothing until its whole item has arrived.
A `typed_array_view<T>` stores a span and fails like `std::span<const std::byte>`.
Other wrappers need an applicable hook or retry declaration.

### Retry declarations

`resumable_retry_traits<T, Codec = void>` defaults both `encode` and `decode`
to `false`. Specialize it before instantiating an operation; a flag the
specialization leaves out stays `false`. Omit `Codec` for member or ADL
customizations; for a mixin, write a partial specialization over every
`Transcoder`, as in the second declaration. It is looked up with the ordinary
encoder or decoder that the resumable one makes the retried call on, a type
you cannot spell:

```cpp
// transactional_record's decoder must publish changes only after success.
template <>
struct cbor::tags::resumable_retry_traits<transactional_record> {
    static constexpr bool decode = true;
};

// Authorize only this value/codec pair; other mixins remain undeclared.
template <class Transcoder>
struct cbor::tags::resumable_retry_traits<my_value, my_codec<Transcoder>> {
    static constexpr bool encode = true;
    static constexpr bool decode = true;
};
```

A declaration covers the **complete encode or decode call**, including nested codecs,
allocators, callbacks, codec members, and external effects. An incomplete call
restores its cursor but does not restore any of that state. Publish changes
only on success, or ensure repeating them is harmless under the application's
contract. The library does not prove the declaration. A declaration for a value
does not authorize an installed mixin override; each applicable customization
must declare its direction, including header/tag dispatch inside optionals and
variants. A codec that takes a type through a base class of it, or through a
conversion, needs the declaration for the type that is encoded or decoded.
When two mixins accept the same value through conversions, declare retry
support for the selected overload. For example, if a square derives from a
rectangle and a rectangle derives from a shape, a declaration for the shape
codec cannot authorize the rectangle codec. If the owner of a conversion
cannot be identified, every viable codec must opt in.

Tag observers also need a declaration because they can see a complete tag
before the rest of the item arrives.
Calling `retry(value)` from a hook uses the same declaration checks.

When forwarding an encoded item, array, or map view with `encoder(view)`,
the encoder calls each matching `observe_encoded_cbor_item` once before
writing any bytes. With an observer, the view must support a second traversal
through a `std::ranges::forward_range`. Without one, a single pass suffices.
If a hook uses `encoder.retry(view)`, each attempt can repeat the
notification, so every matching observer needs an encode declaration
for the view type. This also applies to retries of `encoded_item_segments`.

Built-in encoding checks the overloads reached through enums, container
elements, variant alternatives, record fields, and implicit array headers.
For example, a mixin that handles `encode(as_array&&)` needs an encode
declaration for `as_array` when retrying a wrapped pair. An overload of
`encode(static_tag<64>)` also needs an encode declaration for that tag when
writing a typed array of unsigned bytes. If the output ends during the byte
string header, the encoder retries the tag and header together.

An rvalue overload must leave its argument usable for another attempt after
incomplete output.
A declared customization owns its whole call, including any calls it makes
internally.

A retry runs the call again from the start, including the members it
already read. A `decode` that reads straight into a string or container member
adds to it again each time, so read into locals and assign them once the call
succeeds:

```cpp
struct transactional_record {
    int id{};
    std::string name;
    int count{};

    template <typename Decoder> auto decode(Decoder &decoder) {
        int new_id{};
        std::string new_name;
        int new_count{};

        auto result = decoder(new_id, new_name, new_count);
        if (result) {
            id = new_id;
            name = std::move(new_name);
            count = new_count;
        }
        return result;
    }
};
```

Prefer hooks for large values and for stateful codecs. A retry declaration cannot enable
`codec::shared_ptr` in a resumable encoder or decoder.

## Implement a reclaiming source or output buffer

```cpp
#include <cbor_tags/cbor_encoder.h>
#include <cbor_tags/cbor_resumable.h>
#include <cbor_tags/cbor_resumable_source.h>
#include <cassert>
#include <cstddef>
#include <vector>

namespace ct = cbor::tags;

int main() {
    std::vector<std::byte> wire;
    auto encoder = ct::make_encoder(wire);
    const auto encode_result = encoder(1000);
    assert(encode_result);

    std::vector<std::byte> input;
    auto source = ct::make_input_source(input);
    static_assert(ct::ResumableInputSource<decltype(source)>);
    auto decoder = ct::make_resumable_decoder(source);
    int received{};
    auto operation = decoder(received);

    input.insert(input.end(), wire.begin(), wire.end());
    const auto completed = operation.resume();
    assert(completed == ct::resume_state::done);
    assert(operation.result());
    assert(received == 1000);
}
```

An explicit source binds the same way whether it comes from `make_input_source`
or an application implementation of `ResumableInputSource`. For bounded reuse,
the [ring adapters](#reuse-fixed-storage-with-rings) provide an
`input_ring<N>` satisfying `ResumableInputSource` and an `output_ring<N>`
satisfying `ResumableOutputBuffer`.

`<cbor_tags/cbor_resumable_source.h>` defines both concepts. Implement their
public members directly; declaring `position_type` selects this contract:

- Positions are copyable and expose a monotonic `offset()` of exactly
  `std::size_t`; positions at and after commitment survive permitted mutations.
  Byte counts, sized-range sizes, and any `size_type` also use `std::size_t`.
- Input supplies logical byte traversal with its const iterator as
  `position_type`, `commit(position)`, and `remaining(position)`. Output is a
  forward range over the bytes it holds and supplies `value_type = std::byte`,
  `size_type`, `position()`, `commit()`, `restore(position)`,
  `remaining_output()`, and `write(bytes)`; a short write means temporary
  exhaustion.
- Both expose nonthrowing `committed_position()` and `release()`; output
  `restore(position)` is also nonthrowing. `acquire()` enforces one operation,
  and `refresh()` runs before driving.
- A sized input source reports its retained size and supplies
  `remaining_size(position)` with the exact count of bytes left. A nonzero
  absolute offset is not an index into that retained size; unsized input needs
  no total extent. The decoder asks for this size to wait for the rest of a
  header or a borrowed string. Without it, some of those waits throw and catch
  an exception internally, which allocates.

Custom sources expose noncontiguous logical traversal even over contiguous
allocations. Sources and output buffers can also lend windows, contiguous
runs of their storage that the codec copies in bulk and
[sinks](#stream-decoded-data-to-callbacks) read in place:

- Input: `borrow_window(position) const` returns
  `std::optional<std::span<const std::byte>>` with the available bytes from
  `position` to the end of a run, and `consume_window(position, count) const`
  advances `position` past `count` of them.
- Output: `borrow_window()` returns `std::optional<std::span<std::byte>>` with
  writable storage at `position()`, and `consume_window(count)` marks `count`
  of those bytes written.

Return `std::nullopt` where there is no window. Windows end before the
codec suspends. [Decoded views](#borrow-decoded-strings-and-items) instead hold
source positions and keep reading through the source after their operation
ends.

Reclaim bytes strictly before commitment only after every decoded view,
external borrow, or pending I/O using them has ended. Output publication tracks
newly committed ranges independently of reclamation.

[Choose a capacity](#choose-a-capacity) that fits each ordinary retry. Both
ring adapters implement `bool at_capacity() const noexcept` to detect retries
that cannot fit. A custom source or output buffer can supply the same report.
The operation checks it on suspension. Return true when the bytes available
to read or the room available to write from the committed position already span
the full capacity. The operation then fails with `status_code::capacity_exceeded`.
